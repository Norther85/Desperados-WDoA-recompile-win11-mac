/*
 * eh.c - the frames lifted code with C++ catch blocks keeps (RECOMP_EH_ENTER):
 * a setjmp landing pad per function that installs a handler, pushed at entry
 * and popped at exit (recomp_types.h, recomp_ehframe_t).
 *
 * The dispatch that would use them, a guest `throw` walked through the guest's
 * own fs:[0] chain to the catch that takes it (native32/eh32.c), is not here
 * yet: a throw reaches RaiseException(0xE06D7363), which ends the run naming
 * it (kernel32_crt.c). The frames are kept so that porting eh32's dispatch is
 * the only step left when a title throws in play.
 */
#include "win32hle.h"

static __thread recomp_ehframe_t *t_frames;   /* newest first */

void recomp_eh_push(recomp_ehframe_t *f) { f->prev = t_frames; t_frames = f; }

void recomp_eh_pop(recomp_ehframe_t *f) {
    for (recomp_ehframe_t *p = t_frames; p; p = p->prev)   /* a longjmp past this frame already dropped it */
        if (p == f) { t_frames = f->prev; return; }
}
