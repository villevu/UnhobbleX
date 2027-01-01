// Scheduling for one scene step. Each fluid occurs once. Only the simulation runs
// concurrently. The host still lands and publishes the original job list in order.
#pragma once
#include "ux_fluid_sim.h"
#include <cmath>

namespace ux_fluid {

struct FluidJob {
    Fluid* fluid;
    bool ok=true,secondary=false;
    double ms=0;
    explicit FluidJob(Fluid* f) : fluid(f) {}
};

class FluidSchedule {
    std::vector<FluidJob*> order_;

    // Greedy partition by recent work. Sort pointers, never the publication list.
    template<class Jobs> unsigned plan(Jobs& jobs,unsigned threads) {
        if (threads<2 || jobs.size()<2) return 0;
        order_.clear();
        for (auto& j:jobs) order_.push_back(&j);
        std::sort(order_.begin(),order_.end(),[](const FluidJob* a,const FluidJob* b) {
            return a->fluid->schedule_weight>b->fluid->schedule_weight;
        });
        double weight[2]={},ms[2]={};
        for (FluidJob* j:order_) {
            const bool side=weight[1]<weight[0];
            j->secondary=side;
            weight[side]+=j->fluid->schedule_weight;
            ms[side]+=j->fluid->schedule_ms;
        }
        // Cold start, a single busy fluid, or too little overlap to repay two barriers.
        const double min_overlap_ms=.08,min_share=.08;
        if (std::min(ms[0],ms[1])<std::max(min_overlap_ms,min_share*std::max(ms[0],ms[1]))) return 0;
        const unsigned n=(unsigned)(threads*weight[1]/(weight[0]+weight[1])+.5);
        return std::max(1u,std::min(threads-1,n));
    }

    static void observe(Fluid& f,unsigned width) {
        if (!f.live_count()) { f.schedule_ms=f.schedule_weight=0; return; }
        // A 256-particle chunk cannot use extra helpers. Discount sublinear scaling
        // for larger loops (packet sorting and other serial work are included).
        const unsigned chunks=(f.live_count()+255)/256;
        const double work=f.last_step_ms*std::sqrt((double)std::min(chunks,width));
        const double alpha=f.schedule_ms>0?.125:1.;
        f.schedule_ms+=alpha*(f.last_step_ms-f.schedule_ms);
        f.schedule_weight+=alpha*(work-f.schedule_weight);
    }
public:
    // Both callbacks return false on a fault. In the host they guard the solver
    // and world preparation with SEH. The test harness calls them directly.
    template<class Jobs,class Sync,class Step>
    unsigned run(Pool& pool,Jobs& jobs,float dt,bool adaptive,Sync sync,Step step) {
        const unsigned second=adaptive?plan(jobs,pool.threads()):0;
        if (second) {
            // sync can rebuild indices and reset the cell cache. No queries may
            // overlap it, even when two collision groups share one world.
            for (size_t i=0;i<jobs.size();++i) {
                World* w=jobs[i].fluid->world;
                if (!w) continue;
                size_t k=0; while (k<i && jobs[k].fluid->world!=w) ++k;
                if (k==i && !sync(w)) {
                    for (auto& j:jobs) { j.ok=false; j.ms=0; }
                    return 0;
                }
            }
        }
        pool.split(second,[&](WorkerGroup& group,bool side) {
            for (auto& j:jobs) {
                if (second && j.secondary!=side) continue;
                Fluid& f=*j.fluid;
                j.ok=step(&f,dt,second?&group:nullptr);
                j.ms=j.ok?f.last_step_ms:0;
                if (adaptive && j.ok) observe(f,group.threads());
            }
        });
        return second;
    }
};

} // namespace ux_fluid
