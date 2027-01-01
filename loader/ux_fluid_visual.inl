// Included inside ux_fluid, after Fluid's baseline solver. Mode 3 optimizes appearance rather than matching PhysX motion.
inline void Fluid::visual_step(float dt,WorkerGroup& group) {
    const uint32_t count=(uint32_t)cur_.size();
    const float H=h(),H2=H*H,space=spacing(),rc=cfg.coll_dist_mult*space;
    const float budget=std::max(.25f,cfg.visual.budget_ms);
    // A soft CPU budget: reduce interaction detail first, then the simulation rate. Rendering and lifetimes still run each fetch.
    const float quality=clampf(budget/std::max(budget,visual_cost_),.125f,1.f);
    const float hz=quality<.35f?15.f:quality<.65f?20.f:cfg.visual.hz;
    const float period=1/std::max(1.f,hz);
    visual_stats.hz=hz;
    for (P& p:cur_) { p.age+=dt; p.shown_t+=dt; p.pending+=dt; }
    if (!visual_had_) visual_free_=cfg.visual.free_start;
    visual_had_=count!=0;
    visual_pending_+=dt;
    // A force must reach the particle at the next fetch even when the regular simulation tick is skipped.
    auto pushed=[&](uint32_t id) { return !field_acceleration.empty() && dot(field_acceleration[id],field_acceleration[id])>1e-6f; };
    bool forced=field_tick && !field_acceleration.empty(); for (const P& p:cur_) forced|=push_[p.id]!=0;
    if (visual_pending_+1e-6f<period && !forced) { ++visual_stats.skipped; return; }
    visual_pending_=std::fmod(visual_pending_,period); ++visual_tick_; ++visual_stats.ticks;
    const bool free=visual_free_>0; if (free) --visual_free_;
    const auto start=std::chrono::steady_clock::now(); lap();
    const uint64_t geometry=world?world->geometry_epoch():0,motion=world?world->motion_epoch():0;
    const V3 gravity=(cfg.flags&FF_DISABLE_GRAVITY)?V3{0,0,0}:cfg.gravity;
    const V3 acceleration=gravity+cfg.ext_acc;
    const bool acceleration_changed=dot(acceleration-visual_acceleration_,acceleration-visual_acceleration_)>1e-6f;
    visual_acceleration_=acceleration;
    const uint32_t cap=std::max(1u,(uint32_t)(cfg.visual.sph_limit*quality));
    const uint32_t neighbour_cap=std::max(std::max(4u,cfg.visual.min_neighbours),(uint32_t)(cfg.visual.neighbours*quality));
    visual_stats.neighbour_cap=neighbour_cap;
    visual_active_.clear(); visual_sph_.assign(count,0); visual_update_.assign(count,0); visual_lift_.assign(count,0); visual_dt_.resize(count); visual_slot_.resize(count);
    // Static geometry changes invalidate puddles. Dynamic objects are checked locally at a staggered, reduced rate below.
    // A field disturbs a resting particle only if it would bring it past the speed it sleeps at within a tenth of a second. Alice's
    // slowing field asks 0.008 m/s2 of everything within 34 m of her: that must not keep every puddle awake and off its floor contact.
    const float still=cfg.visual.sleep_speed>0?cfg.visual.sleep_speed:space,disturb=still*10;
    for (uint32_t i=0;i<count;++i) {
        P& p=cur_[i]; VisualState& q=visual_[p.id];
        const bool field=!field_acceleration.empty() && dot(field_acceleration[p.id],field_acceleration[p.id])>disturb*disturb;
        if (field || q.geometry!=geometry || push_[p.id] || acceleration_changed) {
            q.sleeping=false; q.grounded=false; q.idle=0; q.geometry=geometry;
        }
        if (!q.sleeping) visual_active_.push_back(i);
    }
    // The grid holds moving particles only: sleeping puddles contribute no pressure or viscosity work. Particles that do not act on
    // each other (chips, glass) need none, nor does one that flies by wake one that lies there.
    const uint32_t grid_count=interacting()?(uint32_t)visual_active_.size():0;
    uint32_t size=16; while (size<grid_count*2) size<<=1;
    bucket_start_.assign(size+1,0); bucket_items_.resize(grid_count);
    visual_key_.resize(grid_count);
    group.run(grid_count,1024,[&](uint32_t first,uint32_t end) { for (uint32_t k=first;k<end;++k) visual_key_[k]=bucket(cur_[visual_active_[k]].x,H); });
    for (uint32_t key:visual_key_) ++bucket_start_[key+1];
    for (uint32_t b=0;b<size;++b) bucket_start_[b+1]+=bucket_start_[b];
    visual_fill_.assign(bucket_start_.begin(),bucket_start_.end()-1);
    for (size_t k=0;k<grid_count;++k) bucket_items_[visual_fill_[visual_key_[k]]++]=visual_active_[k];
    // The grid's particles as three float columns in grid order, so that a bucket is tested four particles at a time. The hits come
    // out in the order a particle-by-particle walk gives, with the same distances.
    visual_gx_.resize(grid_count+3); visual_gy_.resize(grid_count+3); visual_gz_.resize(grid_count+3);
    group.run(grid_count,1024,[&](uint32_t first,uint32_t end) {
        for (uint32_t k=first;k<end;++k) { const V3 x=cur_[bucket_items_[k]].x; visual_gx_[k]=x.x; visual_gy_[k]=x.y; visual_gz_[k]=x.z; }
    });
    auto neighbours=[&](uint32_t i,uint32_t limit,auto&& fn) {
        const V3 x=cur_[i].x; uint32_t seen[27],ns=0,found=0,kx[3],ky[3],kz[3]; const uint32_t mask=(uint32_t)(bucket_start_.size()-2);
        for (int d=-1;d<=1;++d) {                                    // bucket()'s hash, an axis at a time
            kx[d+1]=(uint32_t)ifloor((x.x+d*H)/H)*73856093u; ky[d+1]=(uint32_t)ifloor((x.y+d*H)/H)*19349663u; kz[d+1]=(uint32_t)ifloor((x.z+d*H)/H)*83492791u;
        }
        const __m128 px=_mm_set1_ps(x.x),py=_mm_set1_ps(x.y),pz=_mm_set1_ps(x.z),reach=_mm_set1_ps(H2);
        for (int dx=0;dx<3;++dx) for (int dy=0;dy<3;++dy) for (int dz=0;dz<3;++dz) {
            const uint32_t b=(kx[dx]^ky[dy]^kz[dz])&mask; bool duplicate=false;
            if (bucket_start_[b]==bucket_start_[b+1]) continue;
            for (uint32_t k=0;k<ns;++k) duplicate|=seen[k]==b;
            if (duplicate) continue; seen[ns++]=b;
            for (uint32_t k=bucket_start_[b],end=bucket_start_[b+1];k<end;k+=4) {
                const __m128 ex=_mm_sub_ps(px,_mm_loadu_ps(&visual_gx_[k])),ey=_mm_sub_ps(py,_mm_loadu_ps(&visual_gy_[k])),ez=_mm_sub_ps(pz,_mm_loadu_ps(&visual_gz_[k]));
                const __m128 r=_mm_add_ps(_mm_add_ps(_mm_mul_ps(ex,ex),_mm_mul_ps(ey,ey)),_mm_mul_ps(ez,ez));
                unsigned hits=(unsigned)_mm_movemask_ps(_mm_cmplt_ps(r,reach)); if (end-k<4) hits&=(1u<<(end-k))-1;
                if (!hits) continue;
                alignas(16) float r2[4]; _mm_store_ps(r2,r);
                for (unsigned n=0;hits;++n,hits>>=1) if (hits&1) {
                    const uint32_t j=bucket_items_[k+n]; if (i==j) continue;
                    fn(j,V3{x.x-visual_gx_[k+n],x.y-visual_gy_[k+n],x.z-visual_gz_[k+n]},r2[n]); if (++found>=limit) return;
                }
            }
        }
    };
    visual_stats.sleeping=visual_stats.active=visual_stats.sph=0;
    // Each sleeper looks around on every eighth tick. It changes only its own state and reads the others' speeds, so the order is free.
    if (visual_active_.size()<count) group.run(count,256,[&](uint32_t first,uint32_t end) {
        for (uint32_t i=first;i<end;++i) {
            const P& p=cur_[i]; VisualState& q=visual_[p.id];
            if (!q.sleeping || (visual_tick_+p.id)%8) continue;
            bool wake=false;
            if (grid_count) neighbours(i,8,[&](uint32_t j,V3,float) { wake|=dot(cur_[j].v,cur_[j].v)>space*space*4; });
            if (world && (cfg.collision_method&COLLIDE_DYNAMIC) && q.motion!=motion) {
                V3 x=p.x; Contact c;
                wake|=world->deepest(x,x,rc,COLLIDE_DYNAMIC,c,false); q.motion=motion;
            }
            if (wake) { q.sleeping=false; q.idle=0; }
        }
    });
    for (uint32_t i=0;i<count;++i) {
        P& p=cur_[i]; VisualState& q=visual_[p.id];
        if (q.sleeping) { ++visual_stats.sleeping; p.pending=0; continue; }
        ++visual_stats.active;
        const bool slow=p.age>cfg.visual.fresh_time && dot(p.v,p.v)<space*space*4 && !push_[p.id];
        const float interval=slow?1/std::max(1.f,std::min(cfg.visual.slow_hz,hz*.5f)):period;
        if (p.pending+1e-6f<interval && !push_[p.id] && !(field_tick && pushed(p.id))) continue;
        visual_update_[i]=1; visual_dt_[i]=std::min(p.pending,1/15.f);
    }
    // Fresh particles get the detailed workload first. Older moving particles get the remaining slots.
    if (interacting()) for (int pass=0;pass<2;++pass) for (uint32_t i:visual_active_) {
        if (visual_stats.sph>=cap) break;
        if (visual_update_[i] && ((cur_[i].age<cfg.visual.fresh_time)==(pass==0))) { visual_sph_[i]=1; visual_slot_[i]=visual_stats.sph++; }
    }
    // The density pass keeps each detailed particle's neighbours for the force pass: the same ones in the same order, found once.
    visual_near_.resize((size_t)visual_stats.sph*neighbour_cap); visual_near_count_.resize(visual_stats.sph);
    const float m=mass(),pi=3.14159265f,poly6=315/(64*pi*std::pow(H,9.f));
    const float spiky=-45/(pi*std::pow(H,6.f)),visc=45/(pi*std::pow(H,6.f));
    dens_.assign(count,cfg.rest_density);
    times.setup+=lap();                                              // all of the above, mostly on one thread
    group.run(count,256,[&](uint32_t b,uint32_t e) {
        for (uint32_t i=b;i<e;++i) if (visual_sph_[i]) {
            float sum=H2*H2*H2; uint32_t* const list=&visual_near_[(size_t)visual_slot_[i]*neighbour_cap]; uint32_t found=0;
            neighbours(i,neighbour_cap,[&](uint32_t j,V3,float r2) { const float w=H2-r2; sum+=w*w*w; list[found++]=j; });
            visual_near_count_[visual_slot_[i]]=(uint16_t)found;
            dens_[i]=std::max(cfg.rest_density*.1f,m*poly6*sum);
        }
    });
    times.density+=lap(); next_.resize(count); target_.resize(count);
    // Config::mixed_alternate: half the particle forces on every tick, the core's impulse over the two steps a 30 Hz tick spans.
    const bool halved=alternating();
    // limit_speed's step: the scene's fixed step the host read (limit_step), else this simulate's dt (variable timing).
    const float game_step=cfg.visual.limit_step>0?cfg.visual.limit_step:dt;
    group.run(count,256,[&](uint32_t b,uint32_t e) {
        for (uint32_t i=b;i<e;++i) if (!visual_update_[i]) next_[i]=cur_[i]; else {
            P p=cur_[i]; const float tick_dt=visual_dt_[i];
            p.from=display_position(p); p.shown_t=0; p.shown_T=cfg.visual.show_now && p.pending<=dt*1.01f?0.f:p.pending; p.pending=0;
            V3 acc=gravity+cfg.ext_acc; p.flags=0; p.n={0,0,0}; p.density=dens_[i];
            // field_tick: the last step's answer, over the last step's time (Fluid::field_tick), whatever time the particle has waited.
            if (!field_acceleration.empty()) acc=acc+field_acceleration[p.id]*(field_tick?dt*field_share_/tick_dt:1.f);
            if (visual_sph_[i]) {
                const float pressure=std::max(0.f,cfg.stiffness*(dens_[i]-cfg.rest_density)); V3 force{0,0,0}; bool lift=false;
                const uint32_t* const list=&visual_near_[(size_t)visual_slot_[i]*neighbour_cap]; const V3 x=cur_[i].x;
                for (uint32_t n=0,found=visual_near_count_[visual_slot_[i]];n<found;++n) {
                    const uint32_t j=list[n]; const V3 d=x-cur_[j].x; const float r2=dot(d,d);
                    if (r2<1e-12f) continue; const float r=std::sqrt(r2),k=H-r;
                    const float other=std::max(0.f,cfg.stiffness*(dens_[j]-cfg.rest_density));
                    force=force-d*(m*(pressure+other)/(2*dens_[i]*dens_[j])*spiky*k*k/r);
                    lift|=pressure+other>0;
                    force=force+(cur_[j].v-p.v)*(cfg.viscosity*m/(dens_[i]*dens_[j])*visc*k);
                }
                const float native_scale=100/(cfg.rest_ppm*cfg.rest_ppm);
                acc=acc+force*(halved?native_scale*.5f:native_scale); visual_lift_[i]=lift;
            } else if (interacting() && p.age<3) {
                // Cheap local separation gives older goo some spread without pressure/density evaluation.
                neighbours(i,4,[&](uint32_t,V3 d,float r2) {
                    if (r2>1e-8f && r2<space*space) { const float push=2*(space*space-r2)/(space*space); acc=acc+d*(halved?push*.5f:push); }
                });
            }
            V3 dv=acc*tick_dt;
            if (push_[p.id]) {
                const V3 f=push_force_[p.id]; const uint32_t mode=push_mode_[p.id];
                dv=dv+(mode==ACCELERATION?f*tick_dt:mode==FORCE?f*(tick_dt/m):mode==IMPULSE||mode==SMOOTH_IMPULSE?f*(1/m):f);
                push_[p.id]=0;
            }
            p.v=(p.v+dv)*std::max(0.f,1-cfg.damping*tick_dt);
            // The game's limit is a distance per its step (game_step). limit_speed scales it to this tick, keeping the game's top
            // speed in m/s whatever the frame time and the tick.
            V3 move=p.v*tick_dt; const float length=len(move),limit_d=cfg.visual.limit_speed?cfg.motion_mult*space*(tick_dt/game_step):cfg.motion_mult*space;
            if (length>limit_d) { move=move*(limit_d/length); p.v=move*(1/tick_dt); p.flags|=FP_MOTION_LIMIT; }
            next_[i]=p; target_[i]=p.x+move;
        }
    });
    times.forces+=lap(); std::atomic<uint32_t> cached{0},lost{0};
    const float reach=cfg.visual.reuse_reach>0?cfg.visual.reuse_reach:space*.5f;
    group.run(count,256,[&](uint32_t b,uint32_t e) {
        for (uint32_t i=b;i<e;++i) if (visual_update_[i]) {
            P p=next_[i]; VisualState& q=visual_[p.id]; V3 x=target_[i]; Contact c;
            // Out of any level, or not a number: it goes, as through a drain. Nothing should send one that far; what did is kept.
            auto gone=[&](uint32_t by) {
                if (dot(x,x)<1e12f && dot(p.v,p.v)<1e12f) return false;
                if (!lost++) last_lost={p.x,x,p.v,by?c.n:V3{0,0,0},by?c.depth:0,p.age,by,cur_[i].v,target_[i],i,count,p.id,p.flags};
                p.v={0,0,0}; p.flags|=kDrained; next_[i]=p; return true;
            };
            if (gone(0)) continue;
            q.contact_age+=visual_dt_[i]; const V3 delta=x-q.contact;
            const V3 lateral=delta-q.normal*dot(delta,q.normal);
            const float friction_steps=cfg.visual.friction_per_step && game_step>0?visual_dt_[i]/game_step:1.f;
            const bool reuse=!cfg.visual.core_contacts && q.grounded && q.geometry==geometry && q.contact_age<.2f && dot(lateral,lateral)<reach*reach && dot(p.v,q.normal)<=.1f;
            bool rubbed=false,grounded=false,held=false,slid=!(cfg.visual.sliding_steps && q.grounded && friction_steps>1.001f) || (p.flags&FP_MOTION_LIMIT); float press=0;
            auto respond=[&](const Contact& hit) {
                x=x+hit.n*hit.depth;
                const float vn=dot(p.v,hit.n); V3 tangent=p.v-hit.n*vn;
                if (cfg.visual.static_friction && !hit.dynamic && cfg.sfric_static>0) {            // VisualConfig::static_friction
                    float w=std::max(0.f,-vn);
                    // In contact last tick too, and no neighbour pressed on it this tick (see the note at static_friction)
                    if (q.press>0 && !visual_lift_[i]) w=std::max(w,(q.press+std::max(0.f,-dot(acceleration,hit.n))*visual_dt_[i])*std::max(0.f,1-cfg.damping*visual_dt_[i]));
                    press=std::max(press,w);
                    // A held particle is tested with the speed one step of the game gave it, as the core tests it every step
                    const float limit=cfg.sfric_static*w*(q.stuck?friction_steps:1.f);
                    if (dot(tangent,tangent)<limit*limit) { tangent={0,0,0}; held=true; }
                }
                const bool floor=!hit.dynamic && !hit.drain && dot(hit.n,gravity)<-len(gravity)*.6f;
                // Old goo should settle even in BL2's strong gravity: a small restitution coefficient can still keep it bouncing.
                const float rest=hit.dynamic?cfg.rest_dyn:(floor && p.age>cfg.visual.fresh_time && !(cfg.visual.bounce_speed>0 && -vn>cfg.visual.bounce_speed)?0.f:std::min(cfg.visual.max_restitution,cfg.rest_static));
                const float friction=hit.dynamic?cfg.dfric_dyn:std::max(cfg.visual.min_friction,cfg.dfric_static);
                const float keep=rubbed?1.f:std::max(0.f,1-friction); rubbed=cfg.visual.friction_once;
                if (!slid && !hit.dynamic && keep<1 && !held) {      // VisualConfig::sliding_steps: the same slide, step by step
                    const V3 v0=cur_[i].v,old=v0-hit.n*dot(v0,hit.n),kick=(tangent-old)*(1/friction_steps);
                    const float n=friction_steps,all=std::pow(keep,n),sum=(1-all)/friction;
                    x=x+(old*sum+kick*((n-keep*sum)/friction))*game_step-tangent*visual_dt_[i];
                    tangent=old*all+kick*(keep*sum); slid=true;
                } else tangent=tangent*(std::fabs(friction_steps-1)>1e-3f?std::pow(keep,friction_steps):keep);
                p.v=tangent+hit.n*(vn<0?-vn*rest:vn);
                p.n=hit.n; p.flags|=hit.dynamic?FP_DYNAMIC:FP_STATIC;
                if (hit.drain) p.flags|=kDrained;
                if (floor) {
                    grounded=true; q.normal=hit.n;
                    if (!reuse) { q.contact=x; q.contact_age=0; }
                }
            };
            if (reuse) { respond(Contact{q.normal,std::max(0.f,-dot(delta,q.normal)),false,false,nullptr}); ++cached; }
            // Cached floor contacts skip mesh traversal, but nearby primitive walls and drains still have to collide.
            const uint32_t methods=free?cfg.collision_method&~(uint32_t)COLLIDE_DYNAMIC:cfg.collision_method;
            const bool fast=dot(x-p.x,x-p.x)>rc*rc*4;
            // pass_from_inside: a surface it ends up behind lets it go for good, so in a corner the floor's push must not leave it in the wall.
            const int iterations=cfg.visual.core_contacts?0:fast || cfg.visual.pass_from_inside?3:1;
            for (int it=0;it<iterations && world && methods && world->deepest(p.x,x,rc,methods,c,fast,!reuse,cfg.visual.strict_triangles,cfg.visual.one_sided_triangles,!cfg.visual.pass_from_inside);++it) {
                if (it && c.depth<1e-4f && cfg.visual.pass_from_inside) break;   // the surface it was just put on, by rounding
                respond(c); if (c.drain || !(dot(x,x)<1e12f)) break;
            }
            if (cfg.visual.core_contacts && world && methods) {          // VisualConfig::core_contacts
                const float step=visual_dt_[i],share=std::fabs(friction_steps-1)>1e-3f?friction_steps:1.f; V3 v=p.v; bool done=false;
                const bool contact=(cur_[i].flags&(FP_STATIC|FP_DYNAMIC))!=0,touched=q.touched; q.touched=false;
                const V3 before=field_tick && !field_acceleration.empty()?cur_[i].v+field_acceleration[p.id]*(dt*field_share_):cur_[i].v;
                auto reflect=[&](V3 from,const V3* held,const Contact& hit) {   // held: the speed that rebounds, for a particle near by
                    const V3 surface=hit.dynamic && hit.shape?hit.shape->speed_at(p.x):V3{0,0,0},relative=from-surface; const float vn=dot(relative,hit.n),back=held?dot(*held-surface,hit.n):vn;
                    p.n=hit.n; p.flags|=hit.dynamic?FP_DYNAMIC:FP_STATIC; if (hit.drain) p.flags|=kDrained;
                    if (!hit.dynamic && !hit.drain && dot(hit.n,gravity)<-len(gravity)*.6f) { grounded=true; q.normal=hit.n; }
                    if (vn>=0 && !held) return from;
                    float friction=std::max(0.f,1-(hit.dynamic?cfg.dfric_dyn:cfg.dfric_static)),keep=rubbed?1.f:share==1?friction:std::pow(friction,share); rubbed=true;
                    if (held && !cfg.visual.core_280) {                // static friction
                        const V3 gained=from-*held; const float into=dot(gained,hit.n),grip=into*(hit.dynamic?cfg.sfric_dyn:cfg.sfric_static); const V3 along=gained-hit.n*into;
                        if (dot(along,along)<grip*grip) keep=0;
                    }
                    return surface+(relative-hit.n*vn)*keep+hit.n*(back<0?-back*(hit.dynamic?cfg.rest_dyn:cfg.rest_static):0.f);
                };
                int first=0;
                if (contact) {                                         // it was on something: that still counts where it is, though the target is past its edge
                    V3 here=p.x; Contact hit;
                    if (world->deepest(p.x,here,2*rc,methods,hit,false,true,cfg.visual.strict_triangles,cfg.visual.one_sided_triangles,false)) {
                        const V3 surface=hit.dynamic && hit.shape?hit.shape->speed_at(p.x):V3{0,0,0}; const float gap=rc-hit.depth;
                        const bool box=hit.shape && hit.shape->kind==Shape::box && !cfg.visual.core_280; q.touched=box && gap<1e-4f;
                        if (gap>-1e-4f && gap+dot(v-surface,hit.n)*step<0 && (!box || q.touched || touched)) { c=hit; c.depth=0; v=reflect(v,&before,hit); x=p.x+v*step; first=1; }
                    }
                }
                for (int it=first;it<3 && !done;++it) {
                    V3 at=x; Contact hit;
                    if (!world->deepest(p.x,at,rc,methods,hit,true,true,cfg.visual.strict_triangles,cfg.visual.one_sided_triangles,false)) { done=true; break; }
                    const float gap=dot(p.x-(at+hit.n*hit.depth),hit.n); c=hit;
                    if (gap<-1e-4f) {                                  // it starts inside, or slips past an edge
                        Contact out; V3 here=p.x; done=true;
                        if (world->deepest(p.x,here,rc,methods,out,false,true,cfg.visual.strict_triangles,cfg.visual.one_sided_triangles,false)) { x=p.x+out.n*out.depth; v=reflect(v,nullptr,out); c=out; }
                        else { x=at+hit.n*hit.depth; v=reflect(v,nullptr,hit); }
                    } else if (gap<rc && (gap<1e-4f || touched || cfg.visual.core_280 || !(hit.shape && hit.shape->kind==Shape::box))) {   // near enough to have had it as a constraint already
                        if (it && hit.depth<1e-3f && dot(v-(hit.dynamic && hit.shape?hit.shape->speed_at(p.x):V3{0,0,0}),hit.n)>=0) { done=true; break; }   // the one it just left
                        v=reflect(v,it?&v:&before,hit); x=p.x+v*step; q.touched|=gap<1e-4f;
                    } else {                                           // it came fast
                        const bool through=hit.depth>rc || dot(at-x,at-x)>0,box=hit.shape && hit.shape->kind==Shape::box; v=reflect(v,nullptr,hit); done=true;
                        if (!through) x=x+hit.n*hit.depth;             // its middle stays outside: put on the surface
                        else if (box) x=at+hit.n*hit.depth;            // where its middle goes in
                        else x=p.x;
                        q.touched=box;
                    }
                    if (hit.drain) done=true;
                }
                if (!done) x=p.x;                                      // a corner it cannot get out of in this step
                p.v=v;
            }
            if (gone(c.dynamic?2:1)) continue;
            q.grounded=grounded; q.geometry=geometry; q.motion=motion; q.press=press; q.stuck=held;
            if (grounded && dot(p.v,p.v)<still*still && p.age>.25f) q.idle+=visual_dt_[i]; else q.idle=0;
            if (q.idle>=cfg.visual.sleep_delay && !(p.flags&kDrained)) { q.sleeping=true; p.v={0,0,0}; }
            if (cfg.flags&FF_PROJECT) { const V3 n=cfg.projection.n; x=x-n*(dot(n,x)+cfg.projection.d); p.v=p.v-n*dot(p.v,n); }
            p.x=x; next_[i]=p;
        }
    });
    times.collide+=lap(); visual_stats.cached_contacts+=cached.load(); visual_stats.lost+=lost.load(); cur_.swap(next_);
    const float cost=(float)std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    visual_cost_=visual_cost_?visual_cost_*.9f+cost*.1f:cost;
}
