// par_alice_rate.c - Alice: Madness Returns' own frame rate limit, lifted while a frame rate policy is in force (UnhobbleX+, or every mode if the player chose that).
//
// The engine sleeps to keep below MaxSmoothedFrameRate (31 in AliceEngine.ini), a float in the live engine object that it reads every frame. This raises it to
// PAR_ALICE_LIMIT and puts it back in the other modes. Only the stock value is touched: with MadnessPatch or an edited ini the limit is theirs.
// The loading screen stays up for a number of frames after a map has loaded ([FullScreenMovie] DelayCountAfterMapLoaded, 60), so the stock limit holds until
// that count is through; the loading movie before it runs at 30 fps by itself. That high frame rates need care in loading was pointed out by Wemino's
// MadnessPatch; the addresses below were found in the running game and no code is shared. Above 30 fps Alice's hair and dress shake, which MadnessPatch fixes (docs/ALICE_MADNESS_RETURNS_AUDIT.md).
// par_nofpsunlock.txt next to the loader leaves the game's limit alone.
#include "par_ctl.h"
#include <stdio.h>

#define EXE_TIMESTAMP  0x4DAC7482u     // the Steam build of 2011-04-18; any other exe keeps its limit
#define EXE_IMAGE      0x1292000u
#define ENGINE_POINTER 0x107F744u      // the one static pointer to the live AliceGameEngine
#define ENGINE_VTABLE  0x0F09E90u
#define ENGINE_LIMIT   0x4A8           // MaxSmoothedFrameRate
#define LOAD_COUNT     0x1081E3Cu      // starts again from 0 once a map is in, then counts frames
#define LOAD_COUNT_MAX 0x0FA5CE8u      // DelayCountAfterMapLoaded: the loading screen goes when the count is above it

extern void logf_(const char* fmt, ...);

void par_alice_rate_tick(void)                                                  // once per shown frame, on the thread that shows it
{
    static unsigned char* image; static int state;                             // state: 0 not looked at, 1 known exe, -1 leave alone
    static float saved; static int told;
    if (state < 0) return;
    __try {
        if (!state) {
            char flag[MAX_PATH * 2]; IMAGE_NT_HEADERS* nt;
            state = -1; image = (unsigned char*)GetModuleHandleW(NULL);
            nt = (IMAGE_NT_HEADERS*)(image + ((IMAGE_DOS_HEADER*)image)->e_lfanew);
            if (nt->FileHeader.TimeDateStamp != EXE_TIMESTAMP || nt->OptionalHeader.SizeOfImage != EXE_IMAGE) { logf_("par/alice: unknown game exe - its frame rate limit stays"); return; }
            snprintf(flag, sizeof flag, "%spar_nofpsunlock.txt", g_ctl->dir);
            if (GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES) { logf_("par/alice: frame rate unlock off (par_nofpsunlock.txt)"); return; }
            state = 1;
        }
        unsigned char* engine = *(unsigned char**)(image + ENGINE_POINTER);
        if (!engine || *(unsigned char**)engine != image + ENGINE_VTABLE) return;   // not created yet
        par_limit_set(g_ctl, &saved, (volatile float*)(engine + ENGINE_LIMIT), *(int*)(image + LOAD_COUNT) <= *(int*)(image + LOAD_COUNT_MAX));
        if (saved && !told) { told = 1; logf_("par/alice: the game's frame rate limit of %.0f lifted to %.0f (it returns in other modes and while a map loads)", saved, PAR_ALICE_LIMIT); }
    } __except (EXCEPTION_EXECUTE_HANDLER) { state = -1; g_ctl->rate_engine = 2; logf_("par/alice: frame rate unlock stopped after exception %08lx", GetExceptionCode()); }
}
