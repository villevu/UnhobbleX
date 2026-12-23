// par_273.h - the PhysX 2.7.3 core builds the Cryostasis hook supports, and the address translation between them.
//
// The hook (par_273*.c, the 2.7.3 entry of par_280.c) is written against the 2.7.3.50 core (PhysX System Software 9.10.0513). The 2.7.3.28 core that the
// Cryostasis demo's bundled PhysX 8.11.18 installs is the same code at other addresses: whole regions moved by a constant (tools/map_273_28.py compares
// them byte for byte, relocated addresses and call displacements aside). Every address in the hook is a 2.7.3.50 RVA and goes through R273(), which gives
// the address in the core that was identified; an address outside the compared regions gives 0, so the signature checks fail and nothing is patched.
//
// The 2.7.3.57 core of PhysX 9.23.1019 (what current NVIDIA drivers install) is the same source recompiled with frame pointers: its functions are found one
// by one (docs/CRYOSTASIS_AUDIT.md), R273() looks each address up in a table, and where the code itself differs (entry bytes, stack slots, the order of some
// x87 operations) the files check and patch the 2.7.3.57 form in their own branch (par_273_fp()).
//
// The 2.8.1.58 core of the same PhysX 9.23.1019 (Darkest of Days; 2.8.1.57 of 9.19.0218 has the same code at the same addresses) carries the software
// fluid pipeline of 2.7.3.57 unchanged: cell-hash CRC, packet lookup, reorder, cell-hash build, neighbour search and the density / force / integration
// passes match 2.7.3.57 instruction for instruction at other addresses, so it uses the 2.7.3.57 code paths through its own address table (PAR_273_281).
// On it these files add the cell-hash build, the reorder, the SPH passes and the shape-list skips; the CRCs and the neighbour search are par_281_*.c's.
// The Cryostasis-only parts (Mode 3, its particle budget) stay off on it.
#ifndef PAR_273_H
#define PAR_273_H

#define PAR_273_50 0                // 3,724,640 bytes, CRC32 B46092B4
#define PAR_273_28 1                // 4,146,456 bytes, CRC32 528B2226
#define PAR_273_57 2                // 5,315,112 bytes, CRC32 5C746EF9
#define PAR_273_281 3               // 2.8.1.58 (5,827,112 bytes, CRC32 C20196E2) or 2.8.1.57 (5,833,784 bytes, CRC32 DB4C211D), in Darkest of Days

void par_273_set_build(int build);  // par.c, once the core file is identified, before anything below is installed
int par_273_build(void);
int par_273_fp(void);               // a frame-pointer build (2.7.3.57 or 2.8.1): the 2.7.3.57 forms of the code apply
unsigned par_273_rva(unsigned rva_50);
#define R273(rva) par_273_rva(rva)

#endif
