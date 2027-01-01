// Synchronous x86 batch executor. One zero-initialized pool per scratch type.
// Callbacks cannot fail or retain a pointer beyond the join. Keep runtime
// constructors, task planning and dependency barriers in the adapter.
#pragma once
#include <windows.h>
#include <intrin.h>
#include <malloc.h>
#include <xmmintrin.h>
#include <stdint.h>
#include <limits.h>

#define BATCH_MAX_HELPERS 31
#ifndef BATCH_ALLOC
#define BATCH_ALLOC _aligned_malloc
#define BATCH_EVENT() CreateEventA(NULL, FALSE, FALSE, NULL)
#define BATCH_THREAD CreateThread
#define BATCH_SIGNAL SetEvent
#define BATCH_WAIT WaitForMultipleObjects
#endif

// Discardable scratch, not a resizable container. No pointer into it may
// survive growth. Each allocation has an explicit per-owner byte ceiling.
typedef struct BatchBuffer { void* data; size_t bytes; } BatchBuffer;
static int batch_reserve(BatchBuffer* b, size_t count, size_t stride, size_t limit)
{
    if (!stride || count > limit / stride) return 0;
    size_t bytes = count * stride;
    if (bytes <= b->bytes) return 1;
    void* data = BATCH_ALLOC(bytes, 64);
    if (!data) return 0;
    _aligned_free(b->data);
    b->data = data;
    b->bytes = bytes;
    return 1;
}

typedef struct BatchFP { unsigned short cw; unsigned csr; } BatchFP;
static BatchFP batch_fp_get(void)
{
    unsigned short cw;
    __asm { fnstcw cw }
    BatchFP fp = {cw, _mm_getcsr()};
    return fp;
}
static void batch_fp_set(BatchFP fp)
{
    unsigned short cw = fp.cw;
    __asm { fldcw cw }
    _mm_setcsr(fp.csr);
}

typedef struct Batch Batch;
typedef void (*BatchRun)(Batch*, unsigned slot, void* scratch, int first);
struct Batch {
    BatchRun run;
    void* context;
    unsigned count;
    volatile LONG next;
    BatchFP fp;
    LONGLONG start;
};
static __forceinline unsigned batch_claim(Batch* b)
{
    return (unsigned)_InterlockedIncrement(&b->next) - 1;
}

typedef struct BatchWorker {
    HANDLE thread, go, done;
    Batch* job;
    void* scratch;
    unsigned slot;
    volatile LONG pending, stop;
    LONGLONG latency;
} BatchWorker;
typedef struct BatchPool {
    BatchWorker w[BATCH_MAX_HELPERS];
    volatile LONG busy;
    unsigned size;
    size_t scratch_bytes;
} BatchPool;
typedef struct BatchStats {
    unsigned woke, signal_failures, wait_failures;
    LONGLONG wait, latency;
} BatchStats;

static DWORD WINAPI batch_worker(void* arg)
{
    BatchWorker* w = (BatchWorker*)arg;
    int first = 1;
    for (;;) {
        if (WaitForSingleObject(w->go, INFINITE) != WAIT_OBJECT_0) {
            Sleep(1);
            continue;
        }
        if (w->stop) return 0;
        Batch* b = w->job;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        w->latency = now.QuadPart - b->start;
        BatchFP saved = batch_fp_get();
        batch_fp_set(b->fp);
        b->run(b, w->slot, w->scratch, first);
        batch_fp_set(saved);
        first = 0;
        // Last access to this job. Even if notification fails, the caller
        // can prove completion without releasing a live stack frame.
        _InterlockedExchange(&w->pending, 0);
        BATCH_SIGNAL(w->done);
    }
}

static int batch_acquire(BatchPool* p) { return !_InterlockedCompareExchange(&p->busy, 1, 0); }
static void batch_release(BatchPool* p) { _InterlockedExchange(&p->busy, 0); }

static void batch_dispose_worker(BatchWorker* w)
{
    if (w->thread) CloseHandle(w->thread);
    if (w->go) CloseHandle(w->go);
    if (w->done) CloseHandle(w->done);
    _aligned_free(w->scratch);
    ZeroMemory(w, sizeof *w);
}

// No worker is signalled during preparation. A failed growth leaves the
// existing, fully initialized prefix available for the next call.
static int batch_prepare(BatchPool* p, unsigned helpers, size_t stack, size_t scratch)
{
    if (!p->busy || helpers > BATCH_MAX_HELPERS || (p->size && scratch != p->scratch_bytes)) return 0;
    p->scratch_bytes = scratch;
    while (p->size < helpers) {
        BatchWorker* w = &p->w[p->size];
        w->slot = p->size + 1;
        if (scratch) w->scratch = BATCH_ALLOC(scratch, 64);
        w->go = BATCH_EVENT();
        w->done = BATCH_EVENT();
        if (w->go && w->done && (!scratch || w->scratch))
            w->thread = BATCH_THREAD(NULL, stack, batch_worker, w, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!w->thread) { batch_dispose_worker(w); return 0; }
        ++p->size;
    }
    return 1;
}

// Returns zero only before a callback could have run. Once dispatch starts,
// the caller drains the same index as every successfully signalled helper.
static int batch_execute(BatchPool* p, unsigned helpers, unsigned count, BatchRun run, void* context, BatchStats* stats)
{
    Batch b;
    HANDLE done[BATCH_MAX_HELPERS];
    LARGE_INTEGER start, join, end;
    ZeroMemory(stats, sizeof *stats);
    if (!p->busy || helpers > p->size || !run || count > LONG_MAX - BATCH_MAX_HELPERS - 1) return 0;
    if (!count) return 1;
    if (helpers >= count) helpers = count - 1;
    b.run = run; b.context = context; b.count = count; b.next = 0;
    b.fp = batch_fp_get();
    QueryPerformanceCounter(&start);
    b.start = start.QuadPart;
    for (unsigned i = 0; i < helpers; ++i) {
        BatchWorker* w = &p->w[i];
        w->job = &b;
        _InterlockedExchange(&w->pending, 1);
        if (!BATCH_SIGNAL(w->go)) {
            _InterlockedExchange(&w->pending, 0);
            ++stats->signal_failures;
            break;
        }
        done[stats->woke++] = w->done;
    }
    run(&b, 0, NULL, 0);
    batch_fp_set(b.fp);
    QueryPerformanceCounter(&join);
    if (stats->woke && BATCH_WAIT(stats->woke, done, TRUE, 250) != WAIT_OBJECT_0)
        ++stats->wait_failures;
    for (unsigned i = 0; i < stats->woke; ++i) {
        BatchWorker* w = &p->w[i];
        // A delayed event from a previous failed wait is also harmless.
        while (_InterlockedCompareExchange(&w->pending, 0, 0)) Sleep(1);
        if (w->latency > stats->latency) stats->latency = w->latency;
        w->job = NULL;
    }
    QueryPerformanceCounter(&end);
    stats->wait = end.QuadPart - join.QuadPart;
    return 1;
}

// For quiescent owners with plain scratch only. Never join under loader lock.
// The production module and its runtime-owned contexts are process-pinned.
static int batch_shutdown(BatchPool* p)
{
    if (!batch_acquire(p)) return 0;
    while (p->size) {
        BatchWorker* w = &p->w[p->size - 1];
        _InterlockedExchange(&w->stop, 1);
        if (!SetEvent(w->go) || WaitForSingleObject(w->thread, INFINITE) != WAIT_OBJECT_0) {
            batch_release(p);
            return 0;
        }
        batch_dispose_worker(w);
        --p->size;
    }
    batch_release(p);
    return 1;
}
