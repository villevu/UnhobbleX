#!/bin/sh
# build.sh - cross-builds PhysXLoader.dll (32-bit, MSVC ABI) on Linux with clang-cl + lld-link, the same sources and switches as build.bat.
#
#   build.sh                 -> PhysXLoader.dll, development version resource
#   build.sh 0.0.1           -> same, with that version in the resource (as tools/release.py does)
#
# Needs clang-cl, lld-link and llvm-rc (LLVM 18 or newer) and Microsoft's CRT + Windows SDK as laid out by xwin:
#   cargo install xwin --locked
#   xwin --accept-license --arch x86 splat --copy --output ~/.xwin
# XWIN overrides that location.
set -eu
cd "$(dirname "$0")"
XWIN=${XWIN:-$HOME/.xwin}
LLVM_BIN=${LLVM_BIN:-$(dirname "$(readlink -f "$(command -v clang-cl)")")}
[ -d "$XWIN/crt/include" ] || { echo "No CRT/SDK at $XWIN (see the top of this script)." >&2; exit 1; }

INC="/imsvc $XWIN/crt/include /imsvc $XWIN/sdk/include/ucrt /imsvc $XWIN/sdk/include/um /imsvc $XWIN/sdk/include/shared"
LIB="/libpath:$XWIN/crt/lib/x86 /libpath:$XWIN/sdk/lib/um/x86 /libpath:$XWIN/sdk/lib/ucrt/x86"

RCF=""
if [ $# -ge 1 ]; then
    v=$1; n=$(echo "$v" | sed 's/[^0-9.].*//'); while [ "$(echo "$n" | tr -cd . | wc -c)" -lt 3 ]; do n="$n.0"; done
    printf '#define UX_VERSION %s\n#define UX_VERSION_TEXT "%s"\n' "$(echo "$n" | tr . ,)" "$v" > par_release_version.h
    RCF="-D UX_RELEASE"
fi
# shellcheck disable=SC2086
"$LLVM_BIN/llvm-rc" /nologo $RCF -I "$XWIN/sdk/include/um" -I "$XWIN/sdk/include/shared" -I "$XWIN/sdk/include/ucrt" -I "$XWIN/crt/include" /fo par_sound.res par_sound.rc

SRC="physx_loader.c par.c par_bl2.c par_bl2_sph.c par_bl2_sph_pairs.c par_bl2_contact.c par_city_field.c par_apex_jet.c par_apex_particles.c par_bl2_liquid.cpp par_bl2_ownfluid.cpp par_bl2_ue3.c par_bl2_live.c par_bl2_live_liquid.c par_bl2_live_sparks.c par_bl2_live_embers.c par_bl2_live_player.c par_bl2_scene.c par_me_effects.cpp par_280.c par_aa_pairs.c par_aa_fast.c par_aa_profev.c par_281_hash.c par_281_conv.c par_281_nbr.c par_wine_math.c par_273.c par_273_nbr.c par_273_dyn.c par_273_coll.c par_zones.c par_283_tri.c par_bg.c par_ctl.c par_calls.c par_sound.c par_fps.c par_prof.c mafia_particle_inventory.cpp mafia_debris_sleep.cpp par_metro_take.c par_cloth.c par_bench.c par_overlay.c par_overlay_state.c par_overlay_gfx.c par_overlay_dxgi.c"
# shellcheck disable=SC2086
"$LLVM_BIN/clang-cl" --target=i686-pc-windows-msvc -fuse-ld=lld /nologo /O2 /arch:SSE2 -msse2 /MT /EHsc /LD /W3 -Wno-everything $INC $SRC /Fe:PhysXLoader.dll \
    /link /DLL $LIB advapi32.lib user32.lib winmm.lib dinput8.lib dxguid.lib par_sound.res
rm -f ./*.obj
echo "Built $(pwd)/PhysXLoader.dll"
