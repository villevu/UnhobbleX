// UnhobbleX own fluid, part 4 of 4: the PhysX 2.8.4 interface adapter.
//
// What ties the simulation to one PhysX version: the byte offsets of NxFluidDescBase, the 81 NxFluid methods in the order of
// the 2.8.4.4 headers (Slots), and the count of which of them the game calls. The census of 2026-12-12 found the same method
// order and descriptor on the 2.8.0 to 2.8.3 cores; a core of another layout (2.7.3) gets an adapter of its own next to this.
#pragma once
#include "ux_fluid_sim.h"
#include <intrin.h>

namespace ux_fluid {

// NxFluidDescBase byte offsets. The BL2 createFluid log reads maxParticles, the multipliers, both methods and flags at these offsets
// from live game descriptors, and they equal the 2.8.4.4 header's; the rest follow the header.
enum DescOffset : unsigned {
    d_initial=0x00, d_max=0x40, d_reserve=0x44, d_rest_ppm=0x48, d_rest_density=0x4C, d_kernel=0x50, d_motion=0x54, d_coll_dist=0x58,
    d_packet_mult=0x5C, d_stiffness=0x60, d_viscosity=0x64, d_surface=0x68, d_damping=0x6C, d_fade_in=0x70, d_ext_acc=0x74,
    d_projection=0x80, d_rest_static=0x90, d_dfric_static=0x94, d_sfric_static=0x98, d_attr_static=0x9C, d_rest_dyn=0xA0,
    d_dfric_dyn=0xA4, d_sfric_dyn=0xA8, d_attr_dyn=0xAC, d_response=0xB0, d_method=0xB4, d_coll_method=0xB8, d_group=0xBC,
    d_groups_mask=0xC0, d_ff_material=0xD0, d_write=0xD4, d_deletion=0x114, d_creation=0x124, d_packets=0x134, d_flags=0x13C
};

inline Config from_desc(const void* d,V3 gravity,uint32_t max_packets) {
    Config c; c.gravity=gravity; c.max_packets=max_packets;
    c.initial=at<ParticleData>(d,d_initial); c.max_particles=at<uint32_t>(d,d_max); c.reserve=at<uint32_t>(d,d_reserve);
    c.rest_ppm=at<float>(d,d_rest_ppm); c.rest_density=at<float>(d,d_rest_density); c.kernel_mult=at<float>(d,d_kernel);
    c.motion_mult=at<float>(d,d_motion); c.coll_dist_mult=at<float>(d,d_coll_dist); c.packet_mult=at<uint32_t>(d,d_packet_mult);
    c.stiffness=at<float>(d,d_stiffness); c.viscosity=at<float>(d,d_viscosity); c.surface=at<float>(d,d_surface);
    c.damping=at<float>(d,d_damping); c.fade_in=at<float>(d,d_fade_in); c.ext_acc=at<V3>(d,d_ext_acc);
    c.projection=at<Plane>(d,d_projection); c.rest_static=at<float>(d,d_rest_static); c.dfric_static=at<float>(d,d_dfric_static);
    c.sfric_static=at<float>(d,d_sfric_static); c.attr_static=at<float>(d,d_attr_static); c.rest_dyn=at<float>(d,d_rest_dyn);
    c.dfric_dyn=at<float>(d,d_dfric_dyn); c.sfric_dyn=at<float>(d,d_sfric_dyn); c.attr_dyn=at<float>(d,d_attr_dyn);
    c.response=at<float>(d,d_response); c.method=at<uint32_t>(d,d_method); c.collision_method=at<uint32_t>(d,d_coll_method);
    c.group=at<uint16_t>(d,d_group); c.groups=at<GroupsMask>(d,d_groups_mask); c.ff_material=at<uint16_t>(d,d_ff_material);
    c.write=at<ParticleData>(d,d_write); c.deletion=at<IdData>(d,d_deletion); c.creation=at<IdData>(d,d_creation);
    c.packets=at<PacketData>(d,d_packets); c.flags=at<uint32_t>(d,d_flags);
    return c;
}

// ---- slot census: which NxFluid methods the game actually calls (first in-game run reads this) --------------------------------
const unsigned kSlots=81;
inline volatile long* slot_calls() { static volatile long calls[kSlots]; return calls; }
inline void tick(unsigned slot) { _InterlockedIncrement(&slot_calls()[slot]); }

// ---- vtable glue: one function per NxFluid slot ----------------------------------------------------------------------------------
struct Slots {
    typedef Fluid F;
    typedef std::lock_guard<std::recursive_mutex> L;              // the setters take the fluid's lock as add and update do (Fluid::add)
    static void* __fastcall dtor(F* s,void*,unsigned flags) { tick(0); if (flags&1) s->destroy(); return s; }
    static void* __fastcall create_emitter(F*,void*,const void*) { tick(1); return nullptr; }   // BL2 emits with addParticles
    static void __fastcall release_emitter(F*,void*,void*) { tick(2); }
    static uint32_t __fastcall nb_emitters(F*,void*) { tick(3); return 0; }
    static void** __fastcall emitters(F*,void*) { tick(4); return nullptr; }
    static uint32_t __fastcall add_particles(F* s,void*,const ParticleData& d,bool append) { tick(5); const uint32_t n=s->add(d,append); return s->experiment?0:n; }
    static void __fastcall remove_all(F* s,void*) { tick(6); s->remove_all(); }
    template<unsigned Slot,class T,T Config::*M> static void __fastcall set(F* s,void*,T v) { tick(Slot); L l(s->game_lock_); s->cfg.*M=v; }
    template<unsigned Slot,class T,T Config::*M> static void __fastcall set_ref(F* s,void*,const T& v) { tick(Slot); L l(s->game_lock_); s->cfg.*M=v; }
    template<unsigned Slot,class T,T Config::*M> static T __fastcall get(F* s,void*) { tick(Slot); return s->cfg.*M; }
    template<unsigned Slot,class T,T Config::*M> static T* __fastcall get_struct(F* s,void*,T* ret) { tick(Slot); *ret=s->cfg.*M; return ret; }
    static uint32_t __fastcall current_limit(F* s,void*) { tick(15); return s->limit; }
    static void __fastcall set_current_limit(F* s,void*,uint32_t v) { tick(16); L l(s->game_lock_); s->limit=std::min(v,s->cfg.max_particles); }
    static void __fastcall update_particles(F* s,void*,const UpdateData& u) { tick(17); s->update(u); }
    static void __fastcall set_collision_response(F* s,void*,float v) { tick(54); L l(s->game_lock_); s->cfg.response=v; }
    static float __fastcall collision_response(F* s,void*) { tick(55); return s->cfg.response; }
    static void __fastcall set_flag(F* s,void*,uint32_t flag,bool v) { tick(56); L l(s->game_lock_); s->cfg.flags=v?s->cfg.flags|flag:s->cfg.flags&~flag; }
    static int __fastcall get_flag(F* s,void*,uint32_t flag) { tick(57); return (s->cfg.flags&flag)?1:0; }
    static void* __fastcall get_scene(F* s,void*) { tick(58); return s->scene; }
    static float __fastcall rest_distance(F* s,void*) { tick(66); return s->spacing(); }
    static float __fastcall particle_mass(F* s,void*) { tick(67); return s->mass(); }
    static void __fastcall world_bounds(F* s,void*,float* dest) { tick(72); memcpy(dest,&s->bounds_lo_,12); memcpy(dest+3,&s->bounds_hi_,12); }
    static bool __fastcall load_from_desc(F*,void*,const void*) { tick(73); return false; }
    static bool __fastcall save_to_desc(F*,void*,void*) { tick(74); return false; }
    static uint32_t __fastcall ppu_time(F*,void*) { tick(75); return 0; }
    static void __fastcall set_name(F* s,void*,const char* n) { tick(76); L l(s->game_lock_); s->name=n; }
    static const char* __fastcall get_name(F* s,void*) { tick(77); return s->name; }
    static void* __fastcall compartment(F*,void*) { tick(78); return nullptr; }

    static void** table() {
        typedef Config C;
        static void* vt[kSlots]={
            (void*)dtor,(void*)create_emitter,(void*)release_emitter,(void*)nb_emitters,(void*)emitters,(void*)add_particles,(void*)remove_all,
            (void*)set_ref<7,ParticleData,&C::write>,(void*)get_struct<8,ParticleData,&C::write>,
            (void*)set_ref<9,IdData,&C::deletion>,(void*)get_struct<10,IdData,&C::deletion>,
            (void*)set_ref<11,IdData,&C::creation>,(void*)get_struct<12,IdData,&C::creation>,
            (void*)get<13,uint32_t,&C::reserve>,(void*)set<14,uint32_t,&C::reserve>,(void*)current_limit,(void*)set_current_limit,
            (void*)update_particles,(void*)set_ref<18,PacketData,&C::packets>,(void*)get_struct<19,PacketData,&C::packets>,
            (void*)get<20,uint32_t,&C::method>,(void*)set<21,uint32_t,&C::method>,
            (void*)get<22,float,&C::stiffness>,(void*)set<23,float,&C::stiffness>,(void*)get<24,float,&C::viscosity>,(void*)set<25,float,&C::viscosity>,
            (void*)get<26,float,&C::surface>,(void*)set<27,float,&C::surface>,(void*)get<28,float,&C::damping>,(void*)set<29,float,&C::damping>,
            (void*)get<30,float,&C::fade_in>,(void*)set<31,float,&C::fade_in>,
            (void*)get_struct<32,V3,&C::ext_acc>,(void*)set_ref<33,V3,&C::ext_acc>,(void*)get_struct<34,Plane,&C::projection>,(void*)set_ref<35,Plane,&C::projection>,
            (void*)get<36,uint32_t,&C::collision_method>,(void*)set<37,uint32_t,&C::collision_method>,
            (void*)get<38,float,&C::rest_static>,(void*)set<39,float,&C::rest_static>,(void*)get<40,float,&C::dfric_static>,(void*)set<41,float,&C::dfric_static>,
            (void*)get<42,float,&C::sfric_static>,(void*)set<43,float,&C::sfric_static>,(void*)get<44,float,&C::attr_static>,(void*)set<45,float,&C::attr_static>,
            (void*)get<46,float,&C::rest_dyn>,(void*)set<47,float,&C::rest_dyn>,(void*)get<48,float,&C::dfric_dyn>,(void*)set<49,float,&C::dfric_dyn>,
            (void*)get<50,float,&C::sfric_dyn>,(void*)set<51,float,&C::sfric_dyn>,(void*)get<52,float,&C::attr_dyn>,(void*)set<53,float,&C::attr_dyn>,
            (void*)set_collision_response,(void*)collision_response,(void*)set_flag,(void*)get_flag,(void*)get_scene,
            (void*)get<59,uint32_t,&C::max_particles>,(void*)get<60,float,&C::kernel_mult>,(void*)get<61,float,&C::motion_mult>,
            (void*)get<62,float,&C::coll_dist_mult>,(void*)get<63,uint32_t,&C::packet_mult>,(void*)get<64,float,&C::rest_ppm>,
            (void*)get<65,float,&C::rest_density>,(void*)rest_distance,(void*)particle_mass,
            (void*)set<68,uint16_t,&C::group>,(void*)get<69,uint16_t,&C::group>,
            (void*)set_ref<70,GroupsMask,&C::groups>,(void*)get_struct<71,GroupsMask,&C::groups>,
            (void*)world_bounds,(void*)load_from_desc,(void*)save_to_desc,(void*)ppu_time,(void*)set_name,(void*)get_name,(void*)compartment,
            (void*)get<79,uint16_t,&C::ff_material>,(void*)set<80,uint16_t,&C::ff_material>};
        return vt;
    }
};

} // namespace ux_fluid
