// par_cpu.h - which processor instructions may be used
#ifndef PAR_CPU_H
#define PAR_CPU_H
#include <intrin.h>
#include <immintrin.h>
#if defined(__clang__) || defined(__GNUC__)
#define TARGET(x) __attribute__((target(x)))                               // only these functions may use the newer instructions
#else
#define TARGET(x)
#endif
static TARGET("xsave") int have_avx2(void)                                 // the processor has it and the system saves the wide registers
{
    int r[4]; __cpuid(r, 0); if (r[0] < 7) return 0;
    __cpuid(r, 1); if ((r[2] & 0x18000000) != 0x18000000 || (_xgetbv(0) & 6) != 6) return 0;
    __cpuidex(r, 7, 0); return (r[1] & 0x20) != 0;
}
#endif
