/* astate.h — interpreter state, storage subsystem API, error handling.
 * Contract file: owned by the integrator; implementation agents MUST NOT edit.
 *
 * a_State is the single whole-program storage owner (ACS §51.2, §55.1):
 *   - one pool region for slot objects (intrusive free lists, §57.1);
 *   - one tracked malloc list for BIG objects (>= A_BIGMIN);
 *   - one string intern table (§59.3);
 *   - one gray worklist for incremental GC;
 *   - the main coroutine's stack is the single main-thread workspace.
 */
#ifndef ACSLUA_ASTATE_H
#define ACSLUA_ASTATE_H

#include "aobj.h"
#include <setjmp.h>

/* pool size classes between A_MIN_SLOT (16) and A_BIGMIN (2048).
 * Index = class - 1; class sizes: 16,24,32,48,64,96,128,192,256,384,
 * 512,768,1024,1536,2048  →  A_NCLASS entries. */
#define A_NCLASS 15
static_assert(A_NCLASS == 15, "class table below must match");

/* GC phase (incremental tricolor, three-phase cycle — ACS §38.2) */
enum { GC_PAUSE = 0, GC_PROPAGATE, GC_SWEEPPOOL, GC_SWEEPBIG };

struct a_State {
  /* --- slot pool store ------------------------------------------- */
  uint8_t *pool;         /* backing region (grown by chunks)            */
  size_t   poolsize;     /* bytes committed                            */
  size_t   poolused;     /* bump pointer (region allocator, §57.1)      */
  size_t   poolhwm;      /* high-water mark (peak live, §46 reports)     */
  GCHdr   *freels[A_NCLASS]; /* intrusive free lists, one per class     */

  /* --- BIG object store (objects >= A_BIGMIN; separate mallocs) --- */
  GCHdr  **bigs;         /* malloc list (sweep-in-place)                */
  uint32_t nbigs;
  uint32_t bigcap;

  /* --- string intern table (§59.3) -------------------------------- */
  GCString **strtab;
  uint32_t  strtabcap;   /* power of two                               */
  uint32_t  strtabn;

  /* --- incremental GC state (§38) --------------------------------- */
  uint8_t  gcphase;      /* GC_*                                      */
  uint8_t  gcrunning;    /* cycle active                              */
  uint16_t gcpad;
  GCHdr  **gray;         /* gray worklist                             */
  uint32_t grayn, graycap;
  size_t   gcdebt;       /* allocation debt (step = 2x, A_GCPAUSE)     */
  size_t   gclive;       /* live byte estimate (tunes step size)       */
  uint8_t *sweeppos;     /* pool sweep cursor                         */
  uint32_t sweepbig;     /* big-list sweep index                       */

  /* --- coroutines (§55.1: workspace per simultaneous execution) --- */
  GCCoro  *main, *curr;
  GCCoro **coreg;         /* all live coroutines (weak for sweep)      */
  uint32_t  ncoro, ncoreg;

  /* --- C-frame scratch (caller-owned, §55.2) ---------------------- */
  Value   *cframe;        /* argument passing area, cap A_MAXARGS+8     */
  uint16_t ctop;          /* args in cframe this call                  */

  /* --- error state ------------------------------------------------- */
  jmp_buf  errjmp;        /* recovery point (set by a_try/a_pcall)     */
  char    *errmsg;        /* message buffer, A_SMBUF bytes             */
  Value    errv;          /* error value (or nil)                      */
  uint8_t  errstat;       /* status of last protected call             */
  uint8_t  inerr;         /* inside error handling                     */
};

/* --- state lifecycle (astate.c) ----------------------------------- */
a_State *a_newstate(void);
void     a_close(a_State *S);

/* --- storage subsystem (agc.c) — the ONLY allocation path (§63.1) - */
/* Allocate a GC object of exact byte size `sz` (>= A_MIN_SLOT, header
 * first). Chooses pool class if sz < A_BIGMIN else the big list. */
void   *a_alloc(a_State *S, uint32_t sz, uint8_t type);
void    a_free(a_State *S, GCHdr *o);         /* back to its class list */
void    a_gcstep(a_State *S, size_t demand);  /* incremental step       */
void    a_gcfull(a_State *S);                /* full collection        */

/* --- string interning (agc.c, §59.3) ------------------------------- */
GCString *a_intern(a_State *S, const char *p, uint32_t len);

/* --- raw part storage (§63.1 approved subsystem) -------------------
 * For address-stable grown parts owned by GC objects: table apart/hpart,
 * coroutine stack/frame arrays, and state-internal arrays. NOT GC objects;
 * marked through their owners; freed by the sweep when the owner dies. */
void *a_partnew(a_State *S, size_t sz);
void  a_partfree(a_State *S, void *p);
void *a_partgrow(a_State *S, void *p, size_t oldsz, size_t newsz);

/* --- subsystem lifecycle (agc.c) ----------------------------------- */
void a_gcinit(a_State *S);      /* zero + bootstrap strtab/gray/etc    */
void a_gcshutdown(a_State *S);  /* full GC then release every region  */

/* --- protected calls (astate.c) ------------------------------------- */
/* Run fn(S,ud) with an error recovery point. Returns 0 on normal return,
 * nonzero if a_error longjmp'd (message in S->errmsg).                   */
int a_pcall(a_State *S, void (*fn)(a_State *, void *), void *ud);

/* --- errors (astate.c) ---------------------------------------------- */
void a_error(a_State *S, const char *fmt, ...);   /* noreturn via longjmp */

/* --- coroutine + frame API (aexec.c) ------------------------------- */
GCCoro *a_coro_new(a_State *S, Value fn);
int     a_resume(a_State *S, GCCoro *co, Value *rets, int *nret);
int     a_yield(a_State *S, Value *args, uint16_t n);
void    a_frame_pushlua(a_State *S, GCCoro *co, GCClosure *cl,
                        uint16_t nargs);

/* --- metamethod engine (aexec.c) ------------------------------------ */
/* Look up __<event> on obj's metatable; if found, call it with (a,b)
 * and store the single result in *res. Returns true if it ran.       */
bool a_trymeta(a_State *S, Value obj, const char *event,
               Value a, Value b, Value *res);

/* --- C function call convention ------------------------------------- */
/* A C function (Cfn) is called with its arguments in S->cframe[0 ..
 * S->ctop-1]. It writes its results to S->cframe[0..n-1], sets
 * S->ctop = n, and returns n >= 0. On error it calls a_error() (which
 * longjmps). Only aexec.c sets up/restores cframe around the call.     */

/* --- standard libraries (alib.c) ------------------------------------ */
void a_openlibs(a_State *S);   /* registers base/math/string/table/coro */

#endif /* ACSLUA_ASTATE_H */
