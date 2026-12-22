/* astate.c — interpreter state lifecycle, error machinery, protected calls.
 * ACS-Lua wave 1, Agent B (plan.md §1 module map).
 *
 * Storage doctrine (ACS §51.1, §63.1): this module performs exactly ONE
 * direct heap operation pair — the calloc in a_newstate and its mate free
 * in a_close, for the a_State struct itself. §63.1 exception: the state
 * IS the whole-program storage owner, so its own root object must exist
 * before the subsystem it owns (agc.c) can serve any request. Every other
 * allocation goes through a_partnew (approved raw-part path, astate.h).
 *
 * Workspaces owned here (ACS §55):
 *   S->errmsg — one A_SMBUF message buffer for the whole state: a single
 *     simultaneous error domain (§55.1), never one per module (§51.2).
 *   S->cframe — the single caller-owned C-frame scratch shared by every
 *     library call (§55.2); a_pcall resets its count on exit (§55.4).
 *
 * Armed-recovery invariant: S->errstat != 0 iff S->errjmp holds the setjmp
 * context of a live a_pcall activation. errjmp is an array member (jmp_buf
 * is an array typedef), so "armed" cannot be tested by pointer comparison
 * and jmp_buf content cannot be inspected portably; the status byte is
 * the flag (predictable branch, ACS §26.1). Every a_pcall exit path
 * restores the saved triple (errjmp bytes, errstat, inerr), which keeps
 * the invariant closed over arbitrary nesting.
 */

#include "astate.h"

#include <stdarg.h>

/* ------------------------------------------------------------------ */
/* Terminal report: an error that can never reach a recovery point.     */
/* Prints head + formatted message to stderr and aborts. Cold path only */
/* (ACS §27.5: diagnostics off the hot path).                          */
/* ------------------------------------------------------------------ */
static void fatal_report(const char *head, const char *fmt, va_list ap) {
  fprintf(stderr, "%s", head);
  (void)vfprintf(stderr, fmt, ap);
  fputc('\n', stderr);
  abort();
}

/* ------------------------------------------------------------------ */
/* a_newstate — bootstrap the state, its parts and the main coroutine.  */
/* ------------------------------------------------------------------ */
a_State *a_newstate(void) {
  /* The single documented direct allocation (ACS §63.1 exception): the
   * storage owner's own root object cannot come out of the storage
   * subsystem it owns. calloc zero-initializes every field — ACS §22.4,
   * objects are initialized before being read — so pool, coreg, errjmp
   * and friends all start NULL/zeroed. */
  a_State *S = calloc(1, sizeof(a_State));
  if (S == NULL)
    return NULL;                    /* bootstrap OOM: nothing owned yet */

  /* agc.c: zero + bootstrap the pool/strtab/gray subsystem. From here on,
   * every allocation goes through a_partnew / a_alloc (§63.1). */
  a_gcinit(S);

  /* One shared error-message buffer, A_SMBUF bytes (the contract's bound;
   * A_SMBUF = 512 <= A_LGBUF, no second buffer for this module, §51.2).
   * errmsg must be writable, so it is part storage, never a string
   * literal. A zeroed first byte is the "" sentinel (ACS §58.4 sentinel
   * with disjoint domain: an empty message is unambiguous); the rest is
   * left as-is because it is only ever read up to its NUL — no redundant
   * clearing (ACS §22.4). */
  S->errmsg = a_partnew(S, A_SMBUF);
  if (S->errmsg == NULL) {
    a_close(S);
    return NULL;
  }
  S->errmsg[0] = '\0';

  /* The single caller-owned C-frame scratch (§55.2): the argument bound
   * A_MAXARGS plus the C-frame extension, in Values. One scratch shared
   * by all library calls — the simultaneous requirement is one C call. */
  S->cframe = a_partnew(S,
      (size_t)(A_MAXARGS + A_CFRAME_EXT) * sizeof(Value));
  if (S->cframe == NULL) {
    a_close(S);
    return NULL;
  }
  S->ctop = 0;

  /* Main coroutine (§55.1: one workspace per simultaneous execution; the
   * main thread's stack IS the main-thread workspace). a_coro_new
   * (aexec.c) registers it in S->coreg; astate.c only wires the two
   * state pointers and never touches the registry itself. */
  S->main = a_coro_new(S, V_NIL);
  if (S->main == NULL) {
    a_close(S);
    return NULL;
  }
  S->curr = S->main;

  /* Error state: no recovery point armed, not inside error handling, no
   * error value; errmsg already holds the "" sentinel. calloc zeroed the
   * fields — restated here for the invariant record only. */
  S->errstat = 0;
  S->inerr = 0;
  S->errv = V_NIL;

  return S;
}

/* ------------------------------------------------------------------ */
/* a_close — release every region the state owns, then the state itself. */
/* ------------------------------------------------------------------ */
void a_close(a_State *S) {
  if (S == NULL)                    /* defensive: close(NULL) is a no-op */
    return;
  a_gcshutdown(S);   /* agc.c: full GC, release pool/bigs/parts/strtab */
  free(S);           /* mate of the single calloc in a_newstate (§63.1) */
}

/* ------------------------------------------------------------------ */
/* a_error — format an error into S->errmsg, then longjmp to the armed  */
/* recovery point, or die if none is armed.                            */
/* ------------------------------------------------------------------ */
void a_error(a_State *S, const char *fmt, ...) {
  va_list ap;

  /* Double-error guard: a_error raised while already inside error
   * handling means the recovery machinery itself failed. Formatting the
   * same buffer and jumping again risks a longjmp loop (a_error is not
   * reentrant through its own recovery point). Terminal path: print the
   * in-flight message and the new one, then abort (ACS §27.5: errors stay
   * explicitly handled — observably, never silently). */
  if (S->inerr) {
    fprintf(stderr, "acslua: error inside error handling, prior message: %s\n",
            S->errmsg);
    va_start(ap, fmt);
    fatal_report("acslua: second error: ", fmt, ap);
    va_end(ap);
  }

  /* Bootstrap window: errmsg not allocated yet — nowhere to store the
   * message and no recovery point to jump to. Report and die. */
  if (S->errmsg == NULL) {
    va_start(ap, fmt);
    fatal_report("acslua: bootstrap error: ", fmt, ap);
    va_end(ap);
  }

  va_start(ap, fmt);
  /* Bounded formatting (ACS §30.3): the A_SMBUF cap is enforced by
   * vsnprintf and truncation still NUL-terminates, so the buffer is
   * always a valid C string. This work sits on the error path only — the
   * successful path pays nothing (§27.5, §24.2). */
  (void)vsnprintf(S->errmsg, A_SMBUF, fmt, ap);
  va_end(ap);

  S->errv = V_NIL;    /* message-only error: no error value carried yet */
  S->inerr = 1;       /* inside error handling until the catch restores */

  if (S->errstat != 0)              /* a live recovery point is armed   */
    longjmp(S->errjmp, 1);           /* noreturn                         */

  /* Unarmed: the error is uncaught at top level — no setjmp point that
   * is still live, so longjmp would be undefined. Print and abort. */
  fprintf(stderr, "acslua: uncaught error: %s\n", S->errmsg);
  abort();
}

/* ------------------------------------------------------------------ */
/* a_pcall — run fn(S, ud) under an error recovery point.               */
/* Returns 0 on normal return, 1 if a_error longjmp'd here (message     */
/* stays in S->errmsg).                                                 */
/*                                                                      */
/* Nesting: a_pcall may be nested inside another a_pcall. The caller's   */
/* recovery context (errjmp bytes, errstat, inerr) and ctop are saved   */
/* and restored on BOTH exit paths, so an inner pcall never leaves a     */
/* dead setjmp context behind; after an inner catch, the outer recovery  */
/* point is catchable again (a rethrow longjmps to the outer pcall).     */
/* No outer pcall is needed to own restoration — a_pcall does it itself */
/* (at the outermost level it restores errstat = 0, so later errors are  */
/* uncaught and abort rather than jump into a dead frame).              */
/*                                                                      */
/* jmp_buf is an array type: the portable copy is memcpy (ACS §22.3);    */
/* struct assignment of an array is ill-formed. The saved locals are     */
/* written only before setjmp and never after, so their values are       */
/* preserved across the longjmp back into this frame (C setjmp rule).    */
/* ------------------------------------------------------------------ */
int a_pcall(a_State *S, void (*fn)(a_State *, void *), void *ud) {
  jmp_buf  savedjmp;
  uint8_t  savedstat, savedinerr;
  uint16_t savedctop;

  /* Save the caller's recovery context and the caller-owned cframe count
   * (§55.2): a library error inside a call must not leave a stale count
   * in the shared scratch. */
  memcpy(savedjmp, S->errjmp, sizeof(jmp_buf));
  savedstat  = S->errstat;
  savedinerr = S->inerr;
  savedctop  = S->ctop;

  /* Arm this recovery point (errstat is the armed flag — file head) and
   * clear inerr: inside the protected call a fresh error is first-class,
   * not a double error. */
  S->errstat = 1;
  S->inerr = 0;

  if (setjmp(S->errjmp) == 0) {
    fn(S, ud);

    /* Normal exit: restore the caller's context and counts (§55.4 reset
     * of the shared cframe workspace). errmsg is left untouched — the
     * next a_error overwrites it, no redundant clearing (§22.4). */
    memcpy(S->errjmp, savedjmp, sizeof(jmp_buf));
    S->errstat = savedstat;
    S->inerr   = savedinerr;
    S->ctop    = savedctop;
    return 0;
  }

  /* Error exit: a_error left the message in S->errmsg (kept — that is the
   * whole point of the catch) and jumped here. Restore the caller's ctop
   * and recovery context so the armed invariant holds again. */
  memcpy(S->errjmp, savedjmp, sizeof(jmp_buf));
  S->errstat = savedstat;
  S->inerr   = savedinerr;
  S->ctop    = savedctop;
  return 1;
}
