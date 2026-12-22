// par_apex_jet.h - see par_apex_jet.c
#ifndef PAR_APEX_JET_H
#define PAR_APEX_JET_H
typedef struct JetDesc { unsigned count, stride, r8; const unsigned char* pos; unsigned r10, r14; float* out; } JetDesc;   // the fields the jet reads
void par_apex_jet_poll(void);               // hooks the modules once they are loaded; from the loader's timer thread

// The pool for APEX work (par_apex_jet.c), one job at a time.  Order of use: helpers = par_apex_pool_helpers(...), par_apex_pool_take(), any number of runs, par_apex_pool_give().
typedef void (*apex_fn)(void* arg, unsigned slot, unsigned first, unsigned n);             // items first .. first + n - 1; slot 0 .. 31 is this thread's own number during the run
int par_apex_pool_helpers(double pred_us, unsigned count, unsigned block);
int par_apex_pool_take(void);
int par_apex_pool_run(apex_fn run, void* arg, unsigned count, unsigned block, int helpers, double* work_us, double* longest_us);
void par_apex_pool_give(void);
double par_apex_now_us(void);
int par_apex_swap_slot(void** slot, void* from, void* to);
void par_apex_particles_poll(void);                                        // par_apex_particles.c: hooks the two steps when the game has loaded them
#endif
