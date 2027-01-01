// Public live controls. This layout is independent of the panel's private ParCtl ABI.
#ifndef PAR_LIVE_H
#define PAR_LIVE_H
#include "par_ctl.h"

#define LIVE_MAGIC 0x564c5855u  // UXLV
#define LIVE_VERSION 1u
enum { LIVE_OK, LIVE_INVALID, LIVE_LOCKED, LIVE_UNAVAILABLE };

typedef struct ParLive {
    volatile LONG sequence;   // odd during publication, even when stable
    unsigned magic, version, bytes, pid, session_hi, session_lo;
    unsigned game, hook, processor, locked;
    int mode;
    unsigned highest_mode, threads, limit, frames, parallel_calls;
    unsigned ack, result;
    volatile LONG request;    // only input. token:16 | mode + 1:8 | threads:8 (0 = keep)
} ParLive;
C_ASSERT(sizeof(ParLive) == 80);
C_ASSERT(offsetof(ParLive, request) == 76);

void par_live_tick(ParCtl* c);
#endif
