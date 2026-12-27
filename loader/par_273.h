// par_273.h - the PhysX 2.7.3 core builds the Cryostasis hook supports, and the address translation between them.
//
// The hook (par_273*.c, the 2.7.3 entry of par_280.c) is written against the 2.7.3.50 core (PhysX System Software 9.10.0513). The 2.7.3.28 core that the
// Cryostasis demo's bundled PhysX 8.11.18 installs is the same code at other addresses: whole regions moved by a constant (tools/map_273_28.py compares
// them byte for byte, relocated addresses and call displacements aside). Every address in the hook is a 2.7.3.50 RVA and goes through R273(), which gives
// the address in the core that was identified; an address outside the compared regions gives 0, so the signature checks fail and nothing is patched.
//
// The 2.7.3.57 core of PhysX 9.23.1019 (what current NVIDIA drivers install) is the same source recompiled with frame pointers: its functions are found one
// by one (docs/CRYOSTASIS_AUDIT.md), R273() looks each address up in a table, and where the code itself differs (entry bytes, stack slots, the order of some
// x87 operations) the files check and patch the 2.7.3.57 form in their own branch (par_273_build() == PAR_273_57).
#ifndef PAR_273_H
#define PAR_273_H

#define PAR_273_50 0                // 3,724,640 bytes, CRC32 B46092B4
#define PAR_273_28 1                // 4,146,456 bytes, CRC32 528B2226
#define PAR_273_57 2                // 5,315,112 bytes, CRC32 5C746EF9
#define PAR_280_ME 3                // Mirror's Edge's bundled 2.8.0.7 (2,976,848 bytes): the cell hash, neighbour search and reorder are the 2.7.3.50 code, moved

void par_273_set_build(int build);  // par.c, once the core file is identified, before anything below is installed
int par_273_build(void);
unsigned par_273_rva(unsigned rva_50);
#define R273(rva) par_273_rva(rva)

#endif
