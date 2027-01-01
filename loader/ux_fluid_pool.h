// UnhobbleX own fluid: a fixed number of threads. The caller counts as one.
// A level build uses the whole pool. The stepper can lend part of it to another
// fluid without creating threads or nesting dispatches on the same queue.
#pragma once
#include <cstdint>
#include <vector>
#include <algorithm>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <functional>

namespace ux_fluid {

class WorkerGroup {
    friend class Pool;
    using Loop=std::function<void(uint32_t,uint32_t)>;
    std::mutex& mutex_;
    uint64_t& serial_;
    std::condition_variable cv_,done_;
    unsigned threads_=1,busy_=0;
    uint64_t generation_=0;
    const Loop* fn_=nullptr;
    uint32_t count_=0,grain_=1;
    std::atomic<uint32_t> next_{0};

    WorkerGroup(std::mutex& m,uint64_t& serial) : mutex_(m),serial_(serial) {}
    void start(uint32_t count,uint32_t grain,const Loop& fn) {
        {
            std::lock_guard<std::mutex> l(mutex_);
            fn_=&fn; count_=count; grain_=grain; next_=0; busy_=threads_-1;
            generation_=++serial_;
        }
        cv_.notify_all();
    }
    void work() {
        for (uint32_t b; (b=next_.fetch_add(grain_))<count_;) (*fn_)(b,std::min(count_,b+grain_));
    }
    void finish() {
        std::unique_lock<std::mutex> l(mutex_);
        done_.wait(l,[this] { return busy_==0; });
        fn_=nullptr;
    }
public:
    unsigned threads() const { return threads_; }
    void run(uint32_t count,uint32_t grain,const Loop& fn) {
        if (threads_==1 || count<=grain) { if (count) fn(0,count); return; }
        start(count,grain,fn); work(); finish();
    }
};

class Pool {
    std::mutex mutex_;
    uint64_t serial_=0;
    WorkerGroup main_{mutex_,serial_},other_{mutex_,serial_},leader_{mutex_,serial_};
    std::vector<std::thread> workers_;
    unsigned second_=0;
    bool quit_=false;

    void wake_all() { main_.cv_.notify_all(); other_.cv_.notify_all(); leader_.cv_.notify_all(); }
    // Only the owner repartitions, between joined flights. Worker 1 runs the second
    // group's caller, workers 2..second help it. Everyone else helps the main caller.
    void partition(unsigned second) {
        if (second==second_) return;
        {
            std::lock_guard<std::mutex> l(mutex_);
            second_=second; main_.threads_=threads()-second; other_.threads_=second;
        }
        wake_all(); // sleepers on the old queues must check their assignment
    }
    void loop(unsigned id) {
        std::unique_lock<std::mutex> l(mutex_);
        uint64_t seen=0;
        while (!quit_) {
            WorkerGroup& g=id>second_?main_:id==1?leader_:other_;
            // A worker can wake after a reassignment and the start of the next
            // dispatch. Generations are unique across all queues in this pool.
            if (!g.busy_ || seen==g.generation_) { g.cv_.wait(l); continue; }
            seen=g.generation_;
            l.unlock(); g.work(); l.lock();
            if (--g.busy_==0) g.done_.notify_one();
        }
    }
public:
    explicit Pool(unsigned threads) {
        main_.threads_=std::max(1u,threads); leader_.threads_=2;
        for (unsigned i=1;i<threads;++i) workers_.emplace_back([this,i] { loop(i); });
    }
    ~Pool() {
        { std::lock_guard<std::mutex> l(mutex_); quit_=true; }
        wake_all(); for (auto& t:workers_) t.join();
    }
    unsigned threads() const { return (unsigned)workers_.size()+1; }
    WorkerGroup& all() { partition(0); return main_; }
    void run(uint32_t count,uint32_t grain,const WorkerGroup::Loop& fn) { all().run(count,grain,fn); }

    // One coordinator on each side drives that group's sequence of particle loops.
    template<class F> void split(unsigned second,F body) {
        if (!second || second>=threads()) { body(all(),false); return; }
        partition(second);
        WorkerGroup::Loop launch=[&](uint32_t,uint32_t) { body(other_,true); };
        leader_.start(1,1,launch);
        body(main_,false);
        leader_.finish();
    }
};

} // namespace ux_fluid
