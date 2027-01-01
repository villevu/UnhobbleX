// Guarded native Mafia II scene entry and read-only PhysX inventory after fetch.
// Never replaces APEX's buffers or modifies particle IDs/lifetimes.
#include <windows.h>
#include <xinput.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
extern "C" {
#include "par_ctl.h"
void logf_(const char*, ...);
}

// ---- the few 32-bit PhysX 2.8 calls the inventory makes (no SDK headers needed) ----------------------------------------------
// Virtual slots of NxScene, NxActor and NxFluid; they are the offsets MSVC generated from the 2.8.4.4 headers (slot x 4 bytes).
// Each is a thiscall method, called as __fastcall with a dummy edx like the rest of the loader.
enum : unsigned { scene_nb_actors=63, scene_actors=64, scene_nb_fluids=128, scene_fluids=129 };
enum : unsigned { actor_is_dynamic=29, actor_is_sleeping=80 };
enum : unsigned { fluid_write_data=8, fluid_simulation_method=20, fluid_collision_method=36, fluid_max_particles=59 };
// NxParticleData (64 bytes); same layout as ParticleData in ux_fluid.h.
struct ParticleWriteData {
    unsigned* count; float *pos,*vel,*life,*density; unsigned *id,*flags; float* normal;
    unsigned pos_stride,vel_stride,life_stride,density_stride,id_stride,flags_stride,normal_stride; const char* name;
};
static_assert(sizeof(ParticleWriteData)==64, "32-bit NxParticleData");
enum : unsigned { FP_COLLISION_WITH_STATIC=1u<<0, FP_COLLISION_WITH_DYNAMIC=1u<<1 };   // NxParticleFlag
template<class R> static R call(void* self, unsigned slot)
{
    return ((R (__fastcall*)(void*, void*))(*(void***)self)[slot])(self, NULL);
}
// getParticlesWriteData returns the struct through a hidden pointer, like ux_fluid.h's get_struct slots.
static ParticleWriteData write_data(void* fluid)
{
    ParticleWriteData data;
    ((ParticleWriteData* (__fastcall*)(void*, void*, ParticleWriteData*))(*(void***)fluid)[fluid_write_data])(fluid, NULL, &data);
    return data;
}

static bool benchmark_requested;
static bool benchmark_started;
static DWORD benchmark_deadline;
static DWORD benchmark_thread;
static bool benchmark_timer_pending;
static bool benchmark_profile_requested;
static DWORD benchmark_menu_ready_since;
static bool demo_street_requested;
static bool demo_yard_requested;
static bool demo_street_queued;   // set once either demo scene is queued
static bool demo_street_moved;
static bool demo_street_equipped;
static bool demo_street_mount_skipped;
static DWORD demo_street_poll;
static char demo_street_status[192];

struct BenchmarkBuild {
    unsigned gui, hash_name, find_layer, current_screen, activate_screen;
    unsigned allocate, construct_action, queue_action;
};

static const BenchmarkBuild classic_benchmark = {
    0x18bac28, 0x141d0d0, 0x4762b0, 0x476de0, 0x4d9760, 0x1830, 0x472880, 0x53ef0
};
static const BenchmarkBuild demo_benchmark = {
    0x194dc94, 0x144ba50, 0x47fae0, 0x480610, 0x4e2df0, 0x1830, 0x47c090, 0x57ca0
};
static const BenchmarkBuild* benchmark_build;

typedef int (__cdecl *gettop_fn)(void*);
typedef void (__cdecl *settop_fn)(void*, int);
typedef int (__cdecl *load_fn)(void*, const char*);
typedef int (__cdecl *pcall_fn)(void*, int, int, int);
typedef const char* (__cdecl *string_fn)(void*, int, size_t*);
typedef int (__cdecl *lua_binding_fn)(void*);
static lua_binding_fn demo_stream_original, demo_title_original, demo_mount_original;
static void* demo_street_inventory;
static bool demo_magazine_logged;

static unsigned char* read_pointer(unsigned char* object, unsigned offset)
{
    if (!object || IsBadReadPtr(object + offset, sizeof(void*))) return NULL;
    return *(unsigned char**)(object + offset);
}

static void* demo_player_inventory(unsigned char* exe)
{
    // GetActivePlayer uses the first player slot in this verified build.
    unsigned char* manager = read_pointer(exe, 0x1751024);
    unsigned char* player = read_pointer(manager, 0x118);
    return read_pointer(player, 0xa0);
}

static unsigned demo_refill_magazines(unsigned char* exe, unsigned char* inventory)
{
    // The game's equipped-weapon ammo query examines these two slots. Use
    // the same item type and capacity as its regular reload path.
    typedef int (__fastcall *item_type_fn)(void*, void*);
    typedef void (__fastcall *magazine_set_fn)(void*, void*, int);
    unsigned char* slots = read_pointer(inventory, 0x38);
    unsigned char* end = read_pointer(inventory, 0x3c);
    if (!slots || !end || end < slots + 2 * sizeof(void*)) return 0;
    unsigned shots = 0;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned char* slot = read_pointer(slots, i * sizeof(void*));
        unsigned char* definition = read_pointer(slot, 0x34);
        unsigned char* first_item = read_pointer(slot, 0x14);
        unsigned char* last_item = read_pointer(slot, 0x18);
        if (!definition || !first_item || first_item == last_item) continue;
        unsigned char* item = read_pointer(read_pointer(first_item, 0), 0xc);
        unsigned char* data = read_pointer(item, 8);
        if (!data || IsBadReadPtr(data, 0x10) || IsBadReadPtr(definition, 0x5c)) continue;
        if (((item_type_fn)(exe + 0x63d080))(item, NULL) != 0) continue;
        int capacity = *(const int*)(definition + 0x58);
        int loaded = *(const int*)(data + 0xc);
        if (capacity <= 0 || capacity > 1000 || loaded < 0 || loaded >= capacity) continue;
        ((magazine_set_fn)(exe + 0x5bcc80))(item, NULL, capacity);
        shots += capacity - loaded;
        if (!demo_magazine_logged) {
            demo_magazine_logged = true;
            logf_("par/mafia/street: refilled Vito's magazine from %d to %d", loaded, capacity);
        }
    }
    return shots;
}

static int demo_lua_call(unsigned char* exe, void* state, const char* script)
{
    int error = ((load_fn)(exe + 0x1d9970))(state, script);
    return error ? error : ((pcall_fn)(exe + 0x1d7ca0))(state, 0, 1, 0);
}

static int demo_cinematic_binding(void* state, lua_binding_fn original, bool stream)
{
    if (!demo_street_queued || benchmark_started || GetCurrentThreadId() != benchmark_thread) return original(state);
    unsigned char* exe = (unsigned char*)GetModuleHandleW(NULL);
    const char* name = ((string_fn)(exe + 0x1d6d80))(state, 2, NULL);
    if (!name) return original(state);
    bool cinematic = stream
        ? !strcmp(name, "fmv_intro_start") || !strcmp(name, "fmv_0505_start")
        : !strcmp(name, "0551010019");
    if (!cinematic) return original(state);

    // Return an immediately due native sync object so the command buffer
    // still runs the loading and encounter steps around the cinematic.
    int top = ((gettop_fn)(exe + 0x1d6520))(state);
    if (demo_lua_call(exe, state, "return game.delayed:CreateDelayedSynchroObject(0)")) {
        ((settop_fn)(exe + 0x1d6540))(state, top);
        logf_("par/mafia/street: cinematic bypass failed for %s", name);
        return original(state);
    }
    logf_("par/mafia/street: skipped %s", name);
    return 1;
}

static int __cdecl demo_stream_binding(void* state) { return demo_cinematic_binding(state, demo_stream_original, true); }
static int __cdecl demo_title_binding(void* state) { return demo_cinematic_binding(state, demo_title_original, false); }

static int __cdecl demo_mount_binding(void* state)
{
    // GangUlice's opening MG42 command runs once. Keep the rest of that
    // command buffer, including the fade-in and actor setup.
    if (!demo_street_moved || demo_street_mount_skipped || benchmark_started ||
        GetCurrentThreadId() != benchmark_thread) return demo_mount_original(state);
    demo_street_mount_skipped = true;
    logf_("par/mafia/street: skipped automatic MG42 mount");
    return 0;
}

static bool demo_hook_binding(unsigned char* entry, const unsigned char* signature, unsigned length,
    lua_binding_fn replacement, lua_binding_fn& original)
{
    if (original) return true;
    if (memcmp(entry, signature, length)) return false;
    unsigned char* bridge = (unsigned char*)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!bridge) return false;
    memcpy(bridge, signature, length);
    bridge[length] = 0xe9;
    *(int*)(bridge + length + 1) = (int)(entry - bridge - 5);
    FlushInstructionCache(GetCurrentProcess(), bridge, length + 5);
    DWORD old;
    if (!VirtualProtect(entry, length, PAGE_EXECUTE_READWRITE, &old)) {
        VirtualFree(bridge, 0, MEM_RELEASE);
        return false;
    }
    original = (lua_binding_fn)bridge;
    entry[0] = 0xe9;
    *(int*)(entry + 1) = (int)((unsigned char*)replacement - entry - 5);
    memset(entry + 5, 0x90, length - 5);
    VirtualProtect(entry, length, old, &old);
    FlushInstructionCache(GetCurrentProcess(), entry, length);
    return true;
}

static bool demo_prepare_street(unsigned char* exe)
{
    static const unsigned char stream[] = {0x83, 0xec, 0x08, 0x56, 0x8b, 0x74, 0x24, 0x10};
    static const unsigned char title[] = {0x83, 0xec, 0x08, 0x53, 0x55, 0x56};
    static const unsigned char mount[] = {0x51, 0x53, 0x56, 0x8b, 0x74, 0x24, 0x10};
    return demo_hook_binding(exe + 0x6efd20, stream, sizeof stream, demo_stream_binding, demo_stream_original) &&
        demo_hook_binding(exe + 0x502680, title, sizeof title, demo_title_binding, demo_title_original) &&
        demo_hook_binding(exe + 0x9a27a0, mount, sizeof mount, demo_mount_binding, demo_mount_original);
}

// Called once the scene's Thompson is drawn: top up its magazines from now on.
static bool demo_scene_ready(unsigned char* exe)
{
    void* inventory = demo_player_inventory(exe);
    if (!inventory) {
        logf_("par/mafia/street: magazine setup failed");
        return true;
    }
    demo_street_inventory = inventory;
    logf_("par/mafia/street: infinite magazines enabled for Vito");
    return true;
}

static void* demo_main_lua(unsigned char* exe)
{
    unsigned char* manager = read_pointer(exe, 0x1751e90);
    unsigned char* machine = read_pointer(manager, 4);
    unsigned char* pool = read_pointer(machine, 4);
    unsigned char* slot = read_pointer(pool, 0);
    void* state = read_pointer(slot, 0x50);
    return state && !IsBadReadPtr(state, 0x24) && ((gettop_fn)(exe + 0x1d6520))(state) == 0 ? state : NULL;
}

typedef DWORD (WINAPI *controller_state_fn)(DWORD, XINPUT_STATE*);
typedef DWORD (WINAPI *controller_caps_fn)(DWORD, DWORD, XINPUT_CAPABILITIES*);
static controller_state_fn demo_controller_original;
static controller_caps_fn demo_controller_caps_original;

enum { ReplayPad = 1, ReplayAim = 2, ReplayFire = 4, ReplayConfirm = 8 };
// Low bits hold the input, upper bits are the XInput packet number. Publish a
// coherent state for the game's input poll without touching system input.
static volatile LONG demo_controller_packet;

static void demo_controller_set(unsigned buttons)
{
    unsigned previous = (unsigned)demo_controller_packet;
    if ((previous & 15) != buttons)
        InterlockedExchange(&demo_controller_packet, (LONG)(((previous + 16) & ~15u) | buttons));
}

static DWORD WINAPI demo_controller_state(DWORD index, XINPUT_STATE* state)
{
    unsigned packet = (unsigned)demo_controller_packet;
    if (!(packet & ReplayPad) || index != 0 || !state) return demo_controller_original(index, state);
    state->dwPacketNumber = packet >> 4;
    state->Gamepad = {};
    if (packet & ReplayConfirm) state->Gamepad.wButtons = XINPUT_GAMEPAD_A;
    state->Gamepad.bLeftTrigger = packet & ReplayAim ? 255 : 0;
    state->Gamepad.bRightTrigger = packet & ReplayFire ? 255 : 0;
    return ERROR_SUCCESS;
}

static DWORD WINAPI demo_controller_caps(DWORD index, DWORD flags, XINPUT_CAPABILITIES* caps)
{
    if (!(demo_controller_packet & ReplayPad) || index != 0 || !caps) return demo_controller_caps_original(index, flags, caps);
    *caps = {};
    caps->Type = XINPUT_DEVTYPE_GAMEPAD;
    caps->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
    caps->Gamepad.wButtons = XINPUT_GAMEPAD_A;
    caps->Gamepad.bLeftTrigger = caps->Gamepad.bRightTrigger = 255;
    return ERROR_SUCCESS;
}

static bool demo_hook_controller(unsigned char* exe)
{
    // Ordinals 2 and 4 of XInput 1.3 in the verified Public Demo import table.
    controller_state_fn* slot = (controller_state_fn*)(exe + 0x15294f0);
    controller_caps_fn* caps = (controller_caps_fn*)(exe + 0x15294e8);
    if (demo_controller_original) return true;
    HMODULE module = GetModuleHandleA("xinput1_3.dll");
    if (!module || *slot != (controller_state_fn)GetProcAddress(module, "XInputGetState") ||
        *caps != (controller_caps_fn)GetProcAddress(module, "XInputGetCapabilities")) return false;
    DWORD old;
    if (!VirtualProtect(caps, 12, PAGE_READWRITE, &old)) return false;
    demo_controller_original = *slot;
    demo_controller_caps_original = *caps;
    *slot = demo_controller_state;
    *caps = demo_controller_caps;
    VirtualProtect(caps, 12, old, &old);
    return true;
}

struct DemoBurst {
    int aim, fire, release, x, y, z;
    int stand_x, stand_y, stand_z;
    int vehicle, damage_gain;
    int end_x, end_y, end_z;
    int advance_on_explosion;
};
static constexpr int demo_vehicle_sweep_delay_ms = 3000;
static DemoBurst demo_bursts[16];
static int demo_burst_count, demo_replay_duration, demo_replay_index;
static wchar_t demo_replay_path[MAX_PATH * 2];
static unsigned demo_replay_ready_ms, demo_replay_start_ms, demo_replay_start_frame, demo_replay_start_count;
static unsigned demo_burst_shots;
static int demo_replay_advance_ms;
static int demo_hold_aim;
static unsigned demo_next_aim;
static unsigned demo_next_vehicle_check;
static bool demo_vehicle_detonated;
static bool demo_vehicle_requested;
enum class DemoReplay { none, settling, aiming, firing, between, finished, failed };
static DemoReplay demo_replay;

static void demo_replay_fail(const char* reason)
{
    demo_controller_set(0);
    demo_replay = DemoReplay::failed;
    logf_("par/mafia/street: replay failed: %s", reason);
}

static bool demo_read_replay()
{
    FILE* file = _wfopen(demo_replay_path, L"rt");
    if (!file) return false;
    bool ok = fscanf_s(file, "%d%d%d", &demo_replay_duration, &demo_burst_count, &demo_hold_aim) == 3 &&
        (demo_hold_aim == 0 || demo_hold_aim == 1) &&
        demo_replay_duration >= 2000 && demo_replay_duration <= 90000 &&
        demo_burst_count > 0 && demo_burst_count <= _countof(demo_bursts);
    int previous_release = 0;
    for (int i = 0; ok && i < demo_burst_count; ++i) {
        DemoBurst& b = demo_bursts[i];
        ok = fscanf_s(file, "%d%d%d%d%d%d%d%d%d%d%d%d%d%d%d", &b.aim, &b.fire, &b.release, &b.x, &b.y, &b.z,
                &b.stand_x, &b.stand_y, &b.stand_z, &b.vehicle, &b.damage_gain, &b.end_x, &b.end_y, &b.end_z,
                &b.advance_on_explosion) == 15 &&
            b.aim >= previous_release && b.fire >= b.aim && b.release >= b.fire && b.release < demo_replay_duration &&
            b.fire - b.aim >= 100 && b.release - b.fire >= 400 &&
            b.x >= -156500 && b.x <= -150500 && b.y >= -12600 && b.y <= -6600 && b.z >= -2100 && b.z <= -900;
        ok = ok && ((b.stand_x == 0 && b.stand_y == 0 && b.stand_z == 0) ||
                    (demo_hold_aim && b.stand_x >= -154300 && b.stand_x <= -153500 &&
                     b.stand_y >= -10500 && b.stand_y <= -8600 && b.stand_z >= -1850 && b.stand_z <= -1800));
        ok = ok && ((b.vehicle == 0 && b.damage_gain == 0) ||
                    (demo_hold_aim && b.vehicle >= 1 && b.vehicle <= 3 && b.damage_gain >= 3 && b.damage_gain <= 80));
        ok = ok && ((b.end_x == 0 && b.end_y == 0 && b.end_z == 0) ||
                    (demo_hold_aim && b.end_x >= -156500 && b.end_x <= -150500 &&
                     b.end_y >= -12600 && b.end_y <= -6600 && b.end_z >= -2100 && b.end_z <= -900 &&
                     (!b.vehicle || b.release - b.fire > demo_vehicle_sweep_delay_ms)));
        ok = ok && (!b.advance_on_explosion || (b.advance_on_explosion == 1 && b.vehicle));
        previous_release = b.release;
    }
    char extra[2];
    ok = ok && demo_bursts[0].aim == 0 && fscanf_s(file, "%1s", extra, (unsigned)sizeof extra) == EOF;
    fclose(file);
    return ok;
}

static bool demo_aim_at(unsigned char* exe, void* state, const DemoBurst& burst, int elapsed, bool start)
{
    int x = burst.x, y = burst.y, z = burst.z;
    const int sweep_start = burst.fire + (burst.vehicle ? demo_vehicle_sweep_delay_ms : 0);
    if (burst.end_x && elapsed > sweep_start) {
        const int time = elapsed - sweep_start, span = burst.release - sweep_start;
        x += (burst.end_x - x) * time / span;
        y += (burst.end_y - y) * time / span;
        z += (burst.end_z - z) * time / span;
    }
    char script[1024];
    snprintf(script, sizeof script,
        "local p = game.game:GetActivePlayer()\n"
        "if not p or p:GetOwner() or p:GetControlStyleStr() ~= 'CS_DISTILLERY' or "
        "p:InventoryGetSelected() ~= 21 or not p:HaveFireWeaponInHand() then return 'unavailable' end\n"
        "local x,y,z = %d/100,%d/100,%d/100\n"
        "if %s then p:SetPos(Math:newVector(x,y,z)) end\n"
        "local pos = p:GetPos()\n"
        "if math.abs(pos.x - x) > 2 or math.abs(pos.y - y) > 2 then return 'moved' end\n"
        "game.cameramanager:GetPlayerMainCamera(0):SetCameraRotation(Math:newVector(%d/100,%d/100,%d/100))\n"
        "return 'aimed'", burst.stand_x ? burst.stand_x : -153650,
        burst.stand_x ? burst.stand_y : -9680, burst.stand_z,
        start && burst.stand_x ? "true" : "false", x, y, z);
    int error = demo_lua_call(exe, state, script);
    const char* result = ((string_fn)(exe + 0x1d6d80))(state, -1, NULL);
    bool ok = !error && result && !strcmp(result, "aimed");
    if (!ok) logf_("par/mafia/street: aim response: %s", result ? result : "(none)");
    ((settop_fn)(exe + 0x1d6540))(state, 0);
    return ok;
}

static bool demo_latest_frame(unsigned& count, unsigned& time)
{
    const volatile ParCtl* control = g_ctl;
    if (!control) return false;
    count = control->frames_total;
    if (!count) return false;
    time = control->frames[(count - 1) % PARCTL_FRAMES].t_ms;
    return true;
}

// ---- Live aim loop (diagnostic): the Thompson stays in the street, the camera is held on a point read from a file,
// and a burst is fired whenever the file asks. File (text, metres): line 1 "x y z|tail", where tail is the trailing
// LockLookAt arguments such as ", 0, 0"; line 2 "fire <id> <ms>" fires once for each new id.
static wchar_t demo_live_aim_path[MAX_PATH * 2];
static bool demo_live_hooked;
static bool demo_live_have_target;
static float demo_live_target[3];
static char demo_live_tail[64] = ", 0, 0";
static bool demo_live_rot_mode;
static char demo_live_rot[64] = "0";
static bool demo_live_ent_mode;
static char demo_live_ent[64] = "";
static char demo_live_ent_args[64] = "";
static char demo_live_last_line[256];
static char demo_live_last_result[64];
static int demo_live_fire_id = -1;
static DWORD demo_live_fire_end;
static DWORD demo_live_next_poll;
static bool demo_live_reset_pending;

static void demo_live_poll(void)
{
    FILE* file = _wfopen(demo_live_aim_path, L"rt");
    if (!file) return;
    char line[256];
    if (fgets(line, sizeof line, file)) {
        float v[3];
        if (sscanf_s(line, "%f %f %f", &v[0], &v[1], &v[2]) == 3) {
            demo_live_target[0] = v[0]; demo_live_target[1] = v[1]; demo_live_target[2] = v[2];
            demo_live_have_target = true;
        }
        const char* bar = strchr(line, '|');
        if (bar) {
            char tail[64];
            strncpy_s(tail, sizeof tail, bar + 1, _TRUNCATE);
            tail[strcspn(tail, "\r\n")] = 0;
            if (strncmp(tail, "ent ", 4) == 0) {
                // "ent <name>;<args>": hold LockLookAtEntity(entity named <name>, <args>) instead of a point.
                const char* semi = strchr(tail + 4, ';');
                size_t n = semi ? (size_t)(semi - (tail + 4)) : strlen(tail + 4);
                if (n >= sizeof demo_live_ent) n = sizeof demo_live_ent - 1;
                memcpy(demo_live_ent, tail + 4, n);
                demo_live_ent[n] = 0;
                strncpy_s(demo_live_ent_args, sizeof demo_live_ent_args, semi ? semi + 1 : "", _TRUNCATE);
                demo_live_ent_mode = true;
                demo_live_rot_mode = false;
            }
            else if (strncmp(tail, "rot ", 4) == 0) {
                // "rot <value>": hold SetCameraRotation(value) instead of LockLookAt, to test the rotation argument.
                strncpy_s(demo_live_rot, sizeof demo_live_rot, tail + 4, _TRUNCATE);
                demo_live_rot_mode = true;
                demo_live_ent_mode = false;
            }
            else {
                demo_live_rot_mode = false;
                demo_live_ent_mode = false;
                if (tail[0]) strncpy_s(demo_live_tail, sizeof demo_live_tail, tail, _TRUNCATE);
            }
        }
        if (strcmp(line, demo_live_last_line)) {
            strncpy_s(demo_live_last_line, sizeof demo_live_last_line, line, _TRUNCATE);
            demo_live_last_line[strcspn(demo_live_last_line, "\r\n")] = 0;
            logf_("par/mafia/live: aim %s (LockLookAt tail '%s')", demo_live_last_line, demo_live_tail);
        }
    }
    if (fgets(line, sizeof line, file)) {
        int id = 0, ms = 0;
        char word[16] = "";
        if (sscanf_s(line, "fire %d %d %15s", &id, &ms, word, (unsigned)sizeof word) >= 2 && id != demo_live_fire_id) {
            demo_live_fire_id = id;
            demo_live_fire_end = GetTickCount() + (DWORD)(ms > 0 ? ms : 0);
            demo_live_reset_pending = strcmp(word, "reset") == 0;
            logf_("par/mafia/live: fire %d for %d ms%s", id, ms, demo_live_reset_pending ? " after a camera reset" : "");
        }
    }
    fclose(file);
}

static void demo_live_tick(unsigned char* exe)
{
    if (!demo_live_aim_path[0]) return;
    if (!demo_live_hooked) {
        if (!demo_hook_controller(exe)) {
            demo_live_aim_path[0] = 0;
            logf_("par/mafia/live: the game's controller input was unavailable");
            return;
        }
        demo_live_hooked = true;
        logf_("par/mafia/live: aim loop ready");
    }
    DWORD now = GetTickCount();
    if ((LONG)(now - demo_live_next_poll) >= 0) { demo_live_next_poll = now + 100; demo_live_poll(); }
    bool firing = demo_live_fire_end && (LONG)(now - demo_live_fire_end) < 0;
    if (demo_live_reset_pending && firing) {
        demo_live_reset_pending = false;
        if (void* reset_state = demo_main_lua(exe)) {
            int reset_error = demo_lua_call(exe, reset_state, "game.cameramanager:GetPlayerMainCamera(0):SetCameraRotation(0)\nreturn 'reset'");
            const char* reset_result = ((string_fn)(exe + 0x1d6d80))(reset_state, -1, NULL);
            logf_("par/mafia/live: camera reset: %s", reset_error ? "error" : reset_result ? reset_result : "(none)");
            ((settop_fn)(exe + 0x1d6540))(reset_state, 0);
        }
    }
    if (demo_live_have_target) {
        if (void* state = demo_main_lua(exe)) {
            char script[768];
            if (demo_live_ent_mode && strcmp(demo_live_ent_args, "probe") == 0)
                snprintf(script, sizeof script,
                    "local e = game.entitywrapper:GetEntityByName('%s')\n"
                    "if not e then return 'missing %s' end\n"
                    "local ok, v = pcall(function() return e:GetPos() end)\n"
                    "if not ok then return 'no position %s' end\n"
                    "return string.format('found %s %%.2f %%.2f %%.2f', v.x, v.y, v.z)",
                    demo_live_ent, demo_live_ent, demo_live_ent, demo_live_ent);
            else if (demo_live_ent_mode)
                snprintf(script, sizeof script,
                    "local p = game.game:GetActivePlayer()\n"
                    "if not p or p:GetOwner() or p:GetControlStyleStr() ~= 'CS_DISTILLERY' or "
                    "p:InventoryGetSelected() ~= 21 or not p:HaveFireWeaponInHand() then return 'unavailable' end\n"
                    "local e = game.entitywrapper:GetEntityByName('%s')\n"
                    "if not e then return 'missing entity' end\n"
                    "game.cameramanager:GetPlayerMainCamera(0):LockLookAtEntity(e%s)\n"
                    "return 'aimed'",
                    demo_live_ent, demo_live_ent_args);
            else if (demo_live_rot_mode)
                snprintf(script, sizeof script,
                    "local p = game.game:GetActivePlayer()\n"
                    "if not p or p:GetOwner() or p:GetControlStyleStr() ~= 'CS_DISTILLERY' or "
                    "p:InventoryGetSelected() ~= 21 or not p:HaveFireWeaponInHand() then return 'unavailable' end\n"
                    "game.cameramanager:GetPlayerMainCamera(0):SetCameraRotation(%s)\n"
                    "return 'aimed'",
                    demo_live_rot);
            else
                snprintf(script, sizeof script,
                    "local p = game.game:GetActivePlayer()\n"
                    "if not p or p:GetOwner() or p:GetControlStyleStr() ~= 'CS_DISTILLERY' or "
                    "p:InventoryGetSelected() ~= 21 or not p:HaveFireWeaponInHand() then return 'unavailable' end\n"
                    "game.cameramanager:GetPlayerMainCamera(0):LockLookAt(Math:newVector(%.4f,%.4f,%.4f)%s)\n"
                    "return 'aimed'",
                    demo_live_target[0], demo_live_target[1], demo_live_target[2], demo_live_tail);
            int error = demo_lua_call(exe, state, script);
            const char* result = ((string_fn)(exe + 0x1d6d80))(state, -1, NULL);
            const char* text = error ? "error" : result ? result : "(none)";
            if (strcmp(text, demo_live_last_result)) {
                strncpy_s(demo_live_last_result, sizeof demo_live_last_result, text, _TRUNCATE);
                logf_("par/mafia/live: aim response: %s", text);
            }
            ((settop_fn)(exe + 0x1d6540))(state, 0);
        }
    }
    demo_controller_set(firing ? (ReplayPad | ReplayAim | ReplayFire) : (ReplayPad | ReplayAim));
}

static void demo_log_car_damage(unsigned char* exe, unsigned burst, const char* edge, bool force = false)
{
    char enabled[4] = {};
    if (!force && (!GetEnvironmentVariableA("PXPAR_MAFIA_VERIFY_TARGETS", enabled, sizeof enabled) || enabled[0] != '1')) return;
    void* state = demo_main_lua(exe);
    if (!state) return;
    static const char script[] =
        "local names = {'disAutoOchranky','disAutoTlustocha','autoHori','m05BrokenCar','disAutoOchranky2'}\n"
        "local values = {}\n"
        "for _,name in ipairs(names) do\n"
        " local e = _G[name] or game.entitywrapper:GetEntityByName(name)\n"
        " if e then\n"
        "  local ok, damage = pcall(function() return e:GetDamage() end)\n"
        "  local motorOk, motor = pcall(function() return e:GetMotorDamage() end)\n"
        "  if ok or motorOk then values[#values+1] = name .. '=' .. tostring(ok and damage or '-') .. '/' .. tostring(motorOk and motor or '-') end\n"
        " end\n"
        "end\n"
        "return table.concat(values, ', ')";
    int error = demo_lua_call(exe, state, script);
    const char* result = ((string_fn)(exe + 0x1d6d80))(state, -1, NULL);
    if (!error && result && result[0]) logf_("par/mafia/street: burst %u %s car damage/motor: %s", burst, edge, result);
    ((settop_fn)(exe + 0x1d6540))(state, 0);
}

static bool demo_check_vehicle(unsigned char* exe, const DemoBurst& burst, bool arm)
{
    static const char* const names[] = { "", "m05BrokenCar", "disAutoOchranky", "disAutoTlustocha" };
    void* state = demo_main_lua(exe);
    if (!state) return false;
    char script[768];
    snprintf(script, sizeof script,
        "local name = '%s'\n"
        "local car = _G[name] or game.entitywrapper:GetEntityByName(name)\n"
        "if not car then return 'missing' end\n"
        "local d = car:GetDamage()\n"
        "if %s then car:DisableExplosion(false); PXReplayVehicleDamage = d; return 'armed' end\n"
        "if d >= 100 and car:GetMotorDamage() >= 100 then return 'exploded' end\n"
        "if %s or d - PXReplayVehicleDamage < %d then return 'waiting' end\n"
        "car:Explode()\n"
        "return 'requested'", names[burst.vehicle], arm ? "true" : "false",
        demo_vehicle_requested ? "true" : "false", burst.damage_gain);
    int error = demo_lua_call(exe, state, script);
    const char* result = ((string_fn)(exe + 0x1d6d80))(state, -1, NULL);
    bool ok = !error && result && !strcmp(result, arm ? "armed" : "exploded");
    if (!error && result && !strcmp(result, "requested")) demo_vehicle_requested = true;
    if (ok && !arm) logf_("par/mafia/street: %s exploded after the firing burst met its damage threshold", names[burst.vehicle]);
    ((settop_fn)(exe + 0x1d6540))(state, 0);
    return ok;
}

static void demo_replay_tick(unsigned char* exe, unsigned shots)
{
    if (!demo_replay_path[0] || demo_replay == DemoReplay::finished || demo_replay == DemoReplay::failed) return;
    unsigned now = par_ctl_now_ms();
    if (demo_replay == DemoReplay::none) {
        if (!demo_read_replay()) { demo_replay_fail("The take file was invalid."); return; }
        if (!demo_hook_controller(exe)) { demo_replay_fail("The game's controller input was unavailable."); return; }
        demo_controller_set(ReplayPad);
        demo_replay_ready_ms = now + 2500;
        demo_replay = DemoReplay::settling;
        return;
    }

    if (demo_replay == DemoReplay::firing) demo_burst_shots += shots;
    if (demo_replay == DemoReplay::settling) {
        if (now < demo_replay_ready_ms) return;
        if (!demo_latest_frame(demo_replay_start_count, demo_replay_start_frame) ||
            par_ctl_now_ms() - demo_replay_start_frame > 500) {
            demo_replay_fail("The Present hook did not provide a starting frame."); return;
        }
        demo_replay_start_ms = now;
        demo_replay = DemoReplay::between;
        logf_("par/mafia/street: replay started");
    }

    const int replay_elapsed = (int)(now - demo_replay_start_ms);
    if (demo_replay_index == demo_burst_count) {
        if (replay_elapsed < demo_replay_duration) return;
        unsigned count, end;
        if (!demo_latest_frame(count, end) || count <= demo_replay_start_count || count - demo_replay_start_count < 30 ||
            end <= demo_replay_start_frame || par_ctl_now_ms() - end > 500) {
            demo_replay_fail("The take did not produce a complete frame window."); return;
        }
        demo_replay = DemoReplay::finished;
        logf_("par/mafia/street: replay window %u %u %u", demo_replay_start_frame, end, count - demo_replay_start_count);
        return;
    }

    int elapsed = replay_elapsed + demo_replay_advance_ms;
    const DemoBurst& burst = demo_bursts[demo_replay_index];
    if (demo_hold_aim && !demo_vehicle_detonated && (demo_replay == DemoReplay::aiming || demo_replay == DemoReplay::firing) &&
        elapsed < burst.release && now >= demo_next_aim) {
        if (void* state = demo_main_lua(exe)) {
            if (!demo_aim_at(exe, state, burst, elapsed, false)) { demo_replay_fail("The recorded aim could not be held."); return; }
            demo_next_aim = now + 60;
        }
    }
    if (demo_replay == DemoReplay::firing) {
        if (burst.vehicle && !demo_vehicle_detonated && demo_burst_shots >= 20 &&
            (now >= demo_next_vehicle_check || elapsed >= burst.release)) {
            demo_next_vehicle_check = now + 250;
            demo_vehicle_detonated = demo_check_vehicle(exe, burst, false);
            if (demo_vehicle_detonated) {
                demo_controller_set(ReplayPad);
                // Bring the remaining cues forward without changing the scored length.
                if (burst.advance_on_explosion && elapsed < burst.release) {
                    demo_replay_advance_ms += burst.release - elapsed;
                    elapsed = burst.release;
                }
            }
        }
        if (elapsed < burst.release) return;
        demo_controller_set(ReplayPad);
        if (!demo_burst_shots) { demo_replay_fail("The Thompson did not fire during a recorded burst."); return; }
        logf_("par/mafia/street: burst %d released at %d ms (%u shots)", demo_replay_index + 1, replay_elapsed, demo_burst_shots);
        const bool missed_vehicle = burst.vehicle && !demo_vehicle_detonated;
        demo_log_car_damage(exe, demo_replay_index + 1, "after", missed_vehicle);
        if (missed_vehicle) { demo_replay_fail("A targeted car did not reach its damage threshold."); return; }
        ++demo_replay_index;
        demo_replay = DemoReplay::between;
        return;
    }
    if (elapsed >= burst.release) { demo_replay_fail("A recorded burst was skipped."); return; }
    if (demo_replay == DemoReplay::aiming) {
        if (elapsed < burst.fire) return;
        if (burst.vehicle && !demo_check_vehicle(exe, burst, true)) { demo_replay_fail("A targeted car was unavailable."); return; }
        demo_log_car_damage(exe, demo_replay_index + 1, "before");
        demo_next_vehicle_check = now + 250;
        demo_burst_shots = 0;
        demo_controller_set(ReplayPad | ReplayAim | ReplayFire);
        demo_replay = DemoReplay::firing;
        logf_("par/mafia/street: burst %d fired at %d ms", demo_replay_index + 1, replay_elapsed);
        return;
    }
    if (elapsed < burst.aim) return;
    void* state = demo_main_lua(exe);
    if (!state) return;
    if (!demo_aim_at(exe, state, burst, elapsed, true)) { demo_replay_fail("The curb position or aim was unavailable."); return; }
    demo_vehicle_detonated = demo_vehicle_requested = false;
    demo_next_aim = now + 250;
    demo_controller_set(ReplayPad | ReplayAim);
    demo_replay = DemoReplay::aiming;
    logf_("par/mafia/street: burst %d aimed at %d ms (%d %d %d cm)", demo_replay_index + 1, replay_elapsed, burst.x, burst.y, burst.z);
}

static bool demo_street_tick(unsigned char* exe)
{
    DWORD now = GetTickCount();
    if ((LONG)(now - demo_street_poll) < 0) return false;
    demo_street_poll = now + 250;

    // Verified Public Demo Lua 5.1 VM. Use the main script pool and preserve
    // its stack even when a binding rejects an operation.
    void* state = demo_main_lua(exe);
    if (!state) return false;

    // Front yard preset. The stock opening needs the ringing phone answered before the door and the street are available;
    // this answers it through the game's own telephone entity, hangs up, then places Vito on the front steps with normal
    // controls. The state lives in one Lua global, so every call is the same stateless script.
    static const char yard_scene[] =
        "if not game or not game.game or not game.hud or not game.entitywrapper then return 'waiting for the game' end\n"
        "local player = game.game:GetActivePlayer()\n"
        "if not player then return 'waiting for the player' end\n"
        "local now = game.game:GetMissionTime()\n"
        "local style = player:GetControlStyleStr()\n"
        "PXYard = PXYard or {}\n"
        "local Y = PXYard\n"
        "if not Y.placed then\n"
        "  local phone = game.entitywrapper:GetEntityByName('P_Phone')\n"
        "  if not Y.answered then\n"
        "    if style ~= 'CS_FRIENDLY' or not phone or not phone:IsRinging() then return 'waiting for the ringing phone (' .. style .. ')' end\n"
        "    Y.ring = Y.ring or now\n"
        "    if now - Y.ring < 2000 then return 'phone is ringing' end\n"
        "    phone:Pick(player)\n"
        "    Y.answered = now\n"
        "    return 'answered the phone'\n"
        "  end\n"
        "  if now - Y.answered < 1500 then return 'on the phone' end\n"
        "  phone:Hang(player)\n"
        "  player:SetPos(Math:newVector(-1310.27, 990.18, -17.59))\n"
        "  player:SetControlStyleStr('CS_NORMAL')\n"
        "  player:SetDir(Math:newVector(-1, -0.03, 0))\n"
        "  Y.placed = now\n"
        "  return 'placed in the front yard'\n"
        "end\n"
        "if now - Y.placed < 1500 then return 'settling in the yard' end\n"
        "if not Y.equipped then\n"
        // No police reaction to the drawn gun, and no mission countdown that would end the scene.
        "  pcall(function() game.traffic:SetPolice(false) end)\n"
        "  pcall(function() game.traffic:DespawnPolice() end)\n"
        "  game.hud:TimerStop()\n"
        "  game.hud:TimerShow(false)\n"
        // The scripted opening camera still points at the door; re-centre it behind Vito.
        "  game.cameramanager:GetPlayerMainCamera(0):SetCameraRotation(0)\n"
        "  player.invulnerability = true\n"
        "  player:InventoryAddWeapon(11, 150)\n"
        "  player:InventorySetUnlimitedAmmo(true)\n"
        "  player:InventorySelect(21, false)\n"
        "  Y.equipped = now\n"
        "  return 'Thompson added'\n"
        "end\n"
        "local selected, drawn = player:InventoryGetSelected(), player:HaveFireWeaponInHand()\n"
        "if selected ~= 21 or not drawn then return 'waiting for the Thompson to be drawn (slot ' .. tostring(selected) .. ', drawn ' .. tostring(drawn) .. ')' end\n"
        "if not player.invulnerability then error('player invulnerability did not apply') end\n"
        "if game.hud:TimerIsRunning() then game.hud:TimerStop(); game.hud:TimerShow(false) end\n"
        "local pos = player:GetPos()\n"
        "if player:GetOwner() or player:GetControlStyleStr() ~= 'CS_NORMAL' or math.abs(pos.x + 1310.27) > 2 or math.abs(pos.y - 990.18) > 2 or math.abs(pos.z + 17.59) > 1 then\n"
        "  return string.format('waiting for on-foot yard position (%.2f, %.2f, %.2f, %s)', pos.x, pos.y, pos.z, player:GetControlStyleStr())\n"
        "end\n"
        "return string.format('Thompson selected: 21, on foot in the front yard at %.2f, %.2f, %.2f with invulnerability and unlimited ammo enabled', pos.x, pos.y, pos.z)\n";

    if (demo_yard_requested) {
        int error = demo_lua_call(exe, state, yard_scene);
        const char* result = ((string_fn)(exe + 0x1d6d80))(state, -1, NULL);
        if (result && strcmp(result, demo_street_status)) {
            snprintf(demo_street_status, sizeof demo_street_status, "%s", result);
            logf_("par/mafia/street: %s%s", error ? "Lua error: " : "", demo_street_status);
        }
        bool complete = !error && result && !strncmp(result, "Thompson selected:", 18);
        ((settop_fn)(exe + 0x1d6540))(state, 0);
        if (complete) return demo_scene_ready(exe);
        return error != 0;
    }

    static const char move_to_street[] =
        "if not game or not game.datastore or not game.datastore:IsVariableExist('CON_DEMO') then return 'waiting for demo story' end\n"
        "local player = game.game:GetActivePlayer()\n"
        "if not player or player:GetControlStyleStr() ~= 'CS_FRIENDLY' then return 'waiting for apartment setup' end\n"
        "local marker = game.entitywrapper:GetEntityByName('m05StreetStartPoint')\n"
        "if not marker then return 'waiting for the street marker' end\n"
        "player:SetPos(marker:GetPos())\n"
        "return 'moved to Misery Lane'\n";
    static const char equip_thompson[] =
        "if not game.datastore:IsVariableExist('distilleryUliceStart') then return 'waiting for the stock street transition' end\n"
        "local player = game.game:GetActivePlayer()\n"
        "if not player then return 'waiting for the street player' end\n"
        "if player:GetOwner() or player:GetControlStyle() ~= enums.ControlStyle.FREE then return 'waiting for the on-foot controls (' .. tostring(player:GetControlStyle()) .. ')' end\n"
        "if player:GetControlStyleStr() ~= 'CS_DISTILLERY' then return 'waiting for distillery controls' end\n"
        // Curb in front of the distillery stairwell, clear of the parked car.
        "local street = Math:newVector(-1536.5, -96.8, -18.37)\n"
        "player.invulnerability = true\n"
        "local camera = game.cameramanager:GetPlayerMainCamera(0)\n"
        "camera:SetSensitivityMultiplier(1)\n"
        "player:SetPos(street)\n"
        "camera:SetCameraRotation(180)\n"
        "player:InventoryAddWeapon(11, 150)\n"
        "player:InventorySetUnlimitedAmmo(true)\n"
        "player:InventorySelect(21, false)\n"
        "return 'Thompson added'\n";
    static const char check_thompson[] =
        "local player = game.game:GetActivePlayer()\n"
        "if not player then return 'waiting for the street player' end\n"
        "local selected, drawn = player:InventoryGetSelected(), player:HaveFireWeaponInHand()\n"
        "if selected ~= 21 or not drawn then return 'waiting for the Thompson to be drawn (slot ' .. tostring(selected) .. ', drawn ' .. tostring(drawn) .. ')' end\n"
        "if not player.invulnerability then error('player invulnerability did not apply') end\n"
        "local pos = player:GetPos()\n"
        "if player:GetOwner() or math.abs(pos.x + 1536.5) > 2 or math.abs(pos.y + 96.8) > 2 or math.abs(pos.z + 18.37) > 1 then\n"
        "  return string.format('waiting for on-foot street position (%.2f, %.2f, %.2f)', pos.x, pos.y, pos.z)\n"
        "end\n"
        "return string.format('Thompson selected: 21, on foot at %.2f, %.2f, %.2f with invulnerability and unlimited ammo enabled', pos.x, pos.y, pos.z)\n";

    if (demo_street_moved && !demo_street_mount_skipped) return false;
    const char* script = demo_street_equipped ? check_thompson : demo_street_moved ? equip_thompson : move_to_street;
    int error = demo_lua_call(exe, state, script);
    const char* result = ((string_fn)(exe + 0x1d6d80))(state, -1, NULL);
    if (result && strcmp(result, demo_street_status)) {
        snprintf(demo_street_status, sizeof demo_street_status, "%s", result);
        logf_("par/mafia/street: %s%s", error ? "Lua error: " : "", demo_street_status);
    }
    if (!error && result && !strcmp(result, "moved to Misery Lane")) demo_street_moved = true;
    if (!error && result && !strcmp(result, "Thompson added")) {
        demo_street_equipped = true;
        demo_street_poll = now + 1000; // Let the position and draw settle in the scene.
    }
    bool complete = !error && result && !strncmp(result, "Thompson selected:", 18);
    ((settop_fn)(exe + 0x1d6540))(state, 0);
    if (complete) return demo_scene_ready(exe);
    return error != 0;
}

struct MenuName { unsigned lo, hi; };
static bool same_name(const MenuName& a, const MenuName& b)
{
    return a.lo == b.lo && a.hi == b.hi;
}

// Startup/StartupFirst normally enters LoadingProfile on startPC. Its show
// event runs menu.LoadProfileNotify, then LoadingDLC reconstructs MainMenu.
// Starting a mission before that flow completes leaves profile/APEX settings
// and DLC entries uninitialized, despite cloth and particle pools existing.
static bool benchmark_menu_ready(unsigned char* exe, void* gui)
{
    typedef void (__fastcall *name_fn)(MenuName*, void*, const char*);
    typedef void* (__fastcall *find_fn)(void*, void*, const MenuName*);
    typedef MenuName* (__fastcall *current_fn)(void*, void*, MenuName*);
    typedef void (__fastcall *activate_fn)(void*, void*, const MenuName*, const MenuName*, unsigned, const float*);
    static bool names_ready;
    static MenuName daemon, startup, first, loading, main, extras, previous;
    if (!names_ready) {
        name_fn name = (name_fn)(exe + benchmark_build->hash_name);
        name(&daemon, NULL, "MainMenu"); name(&startup, NULL, "Startup");
        name(&first, NULL, "StartupFirst"); name(&loading, NULL, "LoadingProfile");
        name(&main, NULL, "MainMenu"); name(&extras, NULL, "Extras");
        names_ready = true;
    }
    unsigned char* layer = (unsigned char*)((find_fn)(exe + benchmark_build->find_layer))(gui, NULL, &daemon);
    if (!layer || IsBadReadPtr(layer, 0x24)) return false;
    void* controller = *(void**)(layer + 0x20);
    if (!controller || IsBadReadPtr(controller, 0x30)) return false;
    MenuName current = {};
    ((current_fn)(exe + benchmark_build->current_screen))(controller, NULL, &current);
    if (!same_name(current, previous)) {
        logf_("par/mafia: startup menu state %08X%08X%s", current.hi, current.lo,
            same_name(current, main) ? " MainMenu" : same_name(current, first) ? " StartupFirst" :
            same_name(current, startup) ? " Startup" : same_name(current, loading) ? " LoadingProfile" : "");
        previous = current;
    }
    if (!benchmark_profile_requested && (same_name(current, first) || same_name(current, startup))) {
        const float fade[3] = {0, 0, 0};
        benchmark_profile_requested = true;
        logf_("par/mafia: entering native LoadingProfile before automatic scene");
        ((activate_fn)(exe + benchmark_build->activate_screen))(gui, NULL, &daemon, &loading, 1, fade);
        return false;
    }
    // The Public Demo can stop at first-run brightness calibration even with
    // a Classic profile. Confirm the displayed value once, only on that screen.
    static DWORD calibrationStart;
    static bool calibrationDone;
    if (benchmark_build == &demo_benchmark && !calibrationDone) {
        if (current.hi == 0x3960EBB2u && current.lo == 0x25F67B0Eu) {
            if (!calibrationStart) calibrationStart = GetTickCount();
            DWORD elapsed = GetTickCount() - calibrationStart;
            if (elapsed < 1500) return false;
            if (elapsed < 2300 && demo_hook_controller(exe)) {
                demo_controller_set(ReplayPad | (elapsed >= 1900 && elapsed < 2100 ? ReplayConfirm : 0));
                return false;
            }
        }
        if (calibrationStart) {
            demo_controller_set(0);
            calibrationDone = true;
            logf_("par/mafia: demo brightness check finished");
        }
    }
    if (!same_name(current, main) && !same_name(current, extras)) {
        benchmark_menu_ready_since = 0;
        return false;
    }
    if (!benchmark_menu_ready_since) benchmark_menu_ready_since = GetTickCount();
    return GetTickCount() - benchmark_menu_ready_since >= 1000;
}

// Enabled only for a verified executable and core in par_cloth.c.
extern "C" void mafia_benchmark_enable(int demo)
{
    char flag[8];
    benchmark_requested = GetEnvironmentVariableA("PXPAR_MAFIA_BENCHMARK", flag, sizeof flag) && flag[0] == '1';
    demo_street_requested = demo && GetEnvironmentVariableA("PXPAR_MAFIA_DEMO_STREET", flag, sizeof flag) && flag[0] == '1';
    demo_yard_requested = demo && !demo_street_requested && GetEnvironmentVariableA("PXPAR_MAFIA_DEMO_YARD", flag, sizeof flag) && flag[0] == '1';
    if (demo_street_requested || demo_yard_requested) benchmark_requested = true;
    if (demo_street_requested) {
        DWORD length = GetEnvironmentVariableW(L"PXPAR_MAFIA_STREET_REPLAY", demo_replay_path, _countof(demo_replay_path));
        if (length >= _countof(demo_replay_path)) demo_replay_fail("The take path was too long.");
        GetEnvironmentVariableW(L"PXPAR_MAFIA_LIVE_AIM", demo_live_aim_path, _countof(demo_live_aim_path));
    }
    benchmark_build = demo ? &demo_benchmark : &classic_benchmark;
    benchmark_deadline = GetTickCount() + 6000;
    benchmark_thread = GetCurrentThreadId();
}

// ---- Mouse recorder (diagnostic): F10 toggles. While recording, each sample logs the cursor position and the mouse
// movement and buttons read from a separate DirectInput mouse device, so the game's own device is not touched.
// Output: mouse_record.txt in the game folder. Lines: "ms cursorX cursorY dx dy buttons" (dx/dy are since last sample).
static IDirectInput8W* rec_di;
static IDirectInputDevice8W* rec_mouse;
static bool rec_mouse_failed;
static bool rec_on;
static bool rec_key_prev;
static FILE* rec_file;
static DWORD rec_t0;

static bool demo_record_init(HWND window)
{
    typedef HRESULT (WINAPI *create_fn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    HMODULE module = LoadLibraryW(L"dinput8.dll");
    create_fn create = module ? (create_fn)GetProcAddress(module, "DirectInput8Create") : NULL;
    if (!create) return false;
    if (FAILED(create(GetModuleHandleW(NULL), 0x0800, IID_IDirectInput8W, (LPVOID*)&rec_di, NULL))) return false;
    if (FAILED(rec_di->CreateDevice(GUID_SysMouse, &rec_mouse, NULL))) return false;
    if (FAILED(rec_mouse->SetDataFormat(&c_dfDIMouse))) return false;
    if (FAILED(rec_mouse->SetCooperativeLevel(window, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND))) return false;
    rec_mouse->Acquire();
    return true;
}

static void demo_record_tick(HWND window)
{
    if (rec_mouse_failed) return;
    bool key = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    if (key && !rec_key_prev) {
        if (!rec_on) {
            if (!rec_mouse && !demo_record_init(window)) {
                rec_mouse_failed = true;
                logf_("par/mafia/record: the DirectInput mouse could not be opened");
                return;
            }
            rec_file = fopen("mouse_record.txt", "w");
            rec_t0 = GetTickCount();
            rec_on = rec_file != NULL;
            logf_("par/mafia/record: recording %s", rec_on ? "started" : "could not open mouse_record.txt");
            Beep(1200, 150);
        } else {
            rec_on = false;
            if (rec_file) fclose(rec_file);
            rec_file = NULL;
            logf_("par/mafia/record: recording stopped");
            Beep(500, 250);
        }
    }
    rec_key_prev = key;
    if (!rec_on || !rec_mouse || !rec_file) return;
    DIMOUSESTATE2 state = {};
    HRESULT hr = rec_mouse->GetDeviceState(sizeof state, &state);
    if (FAILED(hr)) {
        static bool logged;
        if (!logged) { logged = true; logf_("par/mafia/record: GetDeviceState failed with 0x%08lX; re-acquiring", (unsigned long)hr); }
        rec_mouse->Acquire();
        return;
    }
    POINT cursor = {};
    GetCursorPos(&cursor);
    unsigned buttons = 0;
    for (int b = 0; b < 3; ++b) if (state.rgbButtons[b] & 0x80) buttons |= 1u << b;
    fprintf(rec_file, "%lu %ld %ld %ld %ld %u\n", (unsigned long)(GetTickCount() - rec_t0), (long)cursor.x, (long)cursor.y,
        (long)state.lX, (long)state.lY, buttons);
}

static void CALLBACK benchmark_timer(HWND window, UINT, UINT_PTR timer, DWORD)
{
    if (GetCurrentThreadId() != benchmark_thread) return;
    unsigned char* exe = (unsigned char*)GetModuleHandleW(NULL);
    if (demo_street_inventory) {
        demo_record_tick(window);
        if (demo_player_inventory(exe) == demo_street_inventory) {
            unsigned shots = demo_refill_magazines(exe, (unsigned char*)demo_street_inventory);
            demo_replay_tick(exe, shots);
            demo_live_tick(exe);
        }
        else {
            if (demo_replay_path[0] && demo_replay != DemoReplay::finished && demo_replay != DemoReplay::failed)
                demo_replay_fail("Vito left the playing scene.");
            demo_street_inventory = NULL;
            KillTimer(window, timer);
        }
        return;
    }
    if (demo_street_queued) {
        bool expired = (LONG)(GetTickCount() - benchmark_deadline) > 90000;
        if (expired || demo_street_tick(exe)) {
            if (!demo_street_inventory) KillTimer(window, timer);
            benchmark_started = true;
            if (expired) logf_("par/mafia/street: street setup timed out");
        }
        return;
    }
    if ((LONG)(GetTickCount() - benchmark_deadline) > 90000) {
        if (benchmark_build == &demo_benchmark) demo_controller_set(0);
        KillTimer(window, timer);
        benchmark_started = true;
        logf_("par/mafia: automatic benchmark cancelled: game/profile/main menu not ready after 90 s");
        return;
    }
    // Captured native benchmark request: load type 0, mission 95, mode 1,
    // FirstCity namespace, checkpoint 98. Use the native mission controller.
    void* gui = *(void**)(exe + benchmark_build->gui);
    if (!gui || IsBadReadPtr(gui, 0xd0)) return;
    void* game = *(void**)((char*)gui + 0xcc);
    if (!game || IsBadReadPtr(game, 4)) return;
    void** methods = *(void***)game;
    if (!methods || IsBadReadPtr(methods, 0xa8) || methods[0xa4/4] != exe + benchmark_build->queue_action) return;
    if (!benchmark_menu_ready(exe, gui)) return;
    bool demo_scene = demo_street_requested || demo_yard_requested;
    if (demo_scene && !demo_prepare_street(exe)) {
        KillTimer(window, timer);
        benchmark_started = true;
        logf_("par/mafia/street: street hooks could not be installed");
        return;
    }
    // Match game.start/NewGame/saveId=98 in the shipped Extras menu. Its
    // native action owns the complete transition; directly configuring a
    // mission and opening it bypassed setup and could omit APEX effects.
    typedef void* (__cdecl *allocate_fn)(unsigned);
    typedef void* (__fastcall *construct_fn)(void*, void*, int, unsigned);
    typedef void (__fastcall *queue_fn)(void*, void*, void*);
    void* action = ((allocate_fn)(exe + benchmark_build->allocate))(0x20);
    if (!action) return;
    action = ((construct_fn)(exe + benchmark_build->construct_action))(action, NULL, 0, demo_scene ? 1 : 98);
    if (demo_scene) {
        demo_street_queued = true;
        ((queue_fn)methods[0xa4/4])(game, NULL, action);
        benchmark_deadline = GetTickCount();
        logf_("par/mafia/street: native Start Demo action queued");
        return;
    }
    KillTimer(window, timer);
    benchmark_started = true;
    logf_("par/mafia: requesting native benchmark: profile/main menu ready; NewGame action, saveId 98");
    // The queue takes ownership, just as it does in the native menu handler.
    ((queue_fn)methods[0xa4/4])(game, NULL, action);
    logf_("par/mafia: native benchmark menu action queued (scene/effects readiness not yet confirmed)");
}

static BOOL CALLBACK benchmark_window(HWND window, LPARAM)
{
    DWORD process;
    DWORD thread = GetWindowThreadProcessId(window, &process);
    if (process == GetCurrentProcessId() && thread == benchmark_thread && IsWindowVisible(window) && !GetWindow(window, GW_OWNER)) {
        // Render Present runs on a separate thread. Dispatch native mission
        // commands through the window's message pump on the SDK/game thread.
        benchmark_timer_pending = SetTimer(window, (UINT_PTR)&benchmark_timer, demo_replay_path[0] ? 25 : 100, benchmark_timer) != 0;
        if (benchmark_timer_pending) return FALSE;
    }
    return TRUE;
}

extern "C" void mafia_benchmark_frame(void)
{
    if (!benchmark_requested || benchmark_started || benchmark_timer_pending || (LONG)(GetTickCount()-benchmark_deadline)<0) return;
    EnumWindows(benchmark_window, 0);
}

extern "C" void mafia_particle_inventory(void* pointer, int index)
{
    void* scene = pointer;
    unsigned nf = call<unsigned>(scene, scene_nb_fluids);
    if (nf > 256) return;
    void** fluids = call<void**>(scene, scene_fluids);
    unsigned actors = call<unsigned>(scene, scene_nb_actors), dynamic = 0, sleeping = 0;
    if (actors <= 100000) {
        void** list = call<void**>(scene, scene_actors);
        for (unsigned i = 0; i < actors; ++i) if (call<bool>(list[i], actor_is_dynamic)) {
            ++dynamic; if (call<bool>(list[i], actor_is_sleeping)) ++sleeping;
        }
    }
    logf_("par/mafia/inventory: scene#%d: %u fluids, %u rigid actors, %u dynamic, %u sleeping rigid actors", index, nf, actors, dynamic, sleeping);
    for (unsigned f = 0; f < nf; ++f) {
        void* fluid = fluids[f];
        ParticleWriteData data = write_data(fluid);
        unsigned n = data.count ? *data.count : 0;
        unsigned capacity = call<unsigned>(fluid, fluid_max_particles), sampled = 0, slow = 0, contact = 0, slow_contact = 0;
        if (n > capacity || capacity > 1000000) continue;
        unsigned stride = n > 512 ? (n + 511) / 512 : 1;
        if (data.vel && data.vel_stride >= 12 && data.vel_stride <= 4096) {
            for (unsigned i = 0; i < n; i += stride) {
                const float* v = (const float*)((const char*)data.vel + (size_t)i * data.vel_stride);
                float speed2 = v[0]*v[0] + v[1]*v[1] + v[2]*v[2];
                bool low = speed2 >= 0 && speed2 < 0.0025f; // 0.05 native distance units/s
                unsigned flags = data.flags && data.flags_stride >= 4 && data.flags_stride <= 4096
                    ? *(const unsigned*)((const char*)data.flags + (size_t)i * data.flags_stride) : 0;
                bool hit = (flags & (FP_COLLISION_WITH_STATIC | FP_COLLISION_WITH_DYNAMIC)) != 0;
                ++sampled; if (low) ++slow; if (hit) ++contact; if (low && hit) ++slow_contact;
            }
        }
        logf_("par/mafia/particles: scene#%d fluid %p: writeback %u/capacity %u, method %u, collision %u; sampled %u velocities, slow %u, contact %u, slow+contact %u; velocities %s, contact flags %s (writeback may be consumed/reset by APEX; slow is not proof of sleep)",
            index, fluid, n, capacity, call<unsigned>(fluid, fluid_simulation_method), call<unsigned>(fluid, fluid_collision_method), sampled, slow, contact, slow_contact,
            data.vel ? "available" : "unavailable", data.flags ? "available" : "unavailable");
    }
}
