/* test_aexec.c — VM core tests for ACS-Lua aexec.c (Agent D).
 * Hand-assembled protos driving the dispatch loop end-to-end through
 * the real agc.c + astate.c + aops_stub.c.
 *
 * Build (repo root):
 *   gcc -std=c2x -I. aexec.c agc.c astate.c aops_stub.c \
 *       scripts/test_aexec.c -lm && ./a.out
 *
 * Proto tail layout (aobj.h): code[ncodes] | consts[nconsts] |
 * subprotos[nproto] | lines[ncodes] | updesc[nups*2]. ncodes is kept
 * even so the consts stay 8-byte aligned.
 */
#include "astate.h"
#include "aopcodes.h"
#include <stdio.h>
#include <string.h>

/* exported by aexec.c (no public header yet) */
extern Value a_cclo_new(a_State *S, Cfn f);
extern Cfn a_cclo_fnv(Value v);

/* --- check helpers ------------------------------------------------- */
static int nfail, npass;
static void chkint(const char *what, Value v, int32_t want) {
  if (is_int(v) && V_UNINT(v) == want) { npass++; printf("ok   %s == %d\n", what, want); }
  else { nfail++; printf("FAIL %s: want int %d, got tag %u\n", what, want, V_TAG(v)); }
}
static void chkflt(const char *what, Value v, double want) {
  if (is_flt(v) && V_UNFLT(v) == want) { npass++; printf("ok   %s == %g\n", what, want); }
  else { nfail++; printf("FAIL %s: want flt %g, got tag %u\n", what, want, V_TAG(v)); }
}
static void chkstr(const char *what, Value v, const char *want) {
  if (is_strv(v)) {
    GCString *s = (GCString *)V_UNPTR(v);
    if (strlen(want) == s->len && memcmp(str_data(s), want, s->len) == 0) {
      npass++; printf("ok   %s == \"%s\"\n", what, want);
      return;
    }
  }
  nfail++; printf("FAIL %s: want string \"%s\"\n", what, want);
}
static void chknil(const char *what, Value v) {
  if (is_nil(v)) { npass++; printf("ok   %s == nil\n", what); }
  else { nfail++; printf("FAIL %s: want nil, got tag %u\n", what, V_TAG(v)); }
}
static void chkcount(const char *what, int got, int want) {
  if (got == want) { npass++; printf("ok   %s == %d\n", what, want); }
  else { nfail++; printf("FAIL %s: want %d, got %d\n", what, want, got); }
}

/* --- proto / closure builders -------------------------------------- */
static GCProto *mkproto(a_State *S, uint32_t ncodes, const Instruction *code,
                        uint32_t nconsts, const Value *consts,
                        uint16_t nsubs, GCProto **subs,
                        uint16_t nups, const uint8_t *updesc,
                        uint16_t nfix, uint16_t maxstack, uint16_t flags) {
  /* (ncodes + nconsts + nsubs) must keep consts 8-aligned: ncodes even */
  size_t sz = sizeof(GCProto) + (size_t)ncodes * 4 + (size_t)nconsts * 8 +
              (size_t)nsubs * 8 + (size_t)ncodes * 2 + (size_t)nups * 2;
  GCProto *p = (GCProto *)a_alloc(S, (uint32_t)sz, OT_PROTO);
  p->parent = NULL;
  p->ncodes = ncodes; p->nconsts = nconsts; p->line = 0;
  p->nups = nups; p->nproto = nsubs; p->nfixargs = nfix;
  p->flags = flags; p->maxstack = maxstack; p->varargs = 0;
  p->namex = 0xFFFF;
  Instruction *cd = (Instruction *)((uint8_t *)p + sizeof(GCProto));
  Value *cs = (Value *)(cd + ncodes);
  GCProto **sb = (GCProto **)(cs + nconsts);
  uint16_t *ln = (uint16_t *)(sb + nsubs);
  uint8_t *ud = (uint8_t *)(ln + ncodes);
  if (code) memcpy(cd, code, (size_t)ncodes * 4); else memset(cd, 0, (size_t)ncodes * 4);
  if (consts) memcpy(cs, consts, (size_t)nconsts * 8);
  if (subs) memcpy(sb, subs, (size_t)nsubs * 8); else memset(sb, 0, (size_t)nsubs * 8);
  memset(ln, 0, (size_t)ncodes * 2);
  if (updesc) memcpy(ud, updesc, (size_t)nups * 2);
  return p;
}

static Value mkclosure(a_State *S, GCProto *p) {
  GCClosure *cl = (GCClosure *)a_alloc(S, (uint32_t)sizeof(GCClosure), OT_CLO);
  cl->proto = p; cl->nup = 0; cl->pad = 0; cl->fn = V_NIL;
  return V_PTR(TAG_CLO, cl);
}

/* Run a proto as a fresh coroutine to completion; results in rets. */
static int runproto(a_State *S, GCProto *p, Value *rets, int cap) {
  GCCoro *co = a_coro_new(S, mkclosure(S, p));
  int n = cap;
  int rc = a_resume(S, co, rets, &n);
  if (rc < 0) printf("  (resume error: %s)\n", S->errmsg);
  return rc;
}

/* --- C functions used from bytecode --------------------------------- */
static int cf_yield(a_State *S) {         /* coroutine.yield(...) */
  return a_yield(S, S->cframe, S->ctop);
}
static int cf_iter(a_State *S) {          /* iterator: (state, ctrl) -> next */
  Value c = S->cframe[1];
  int32_t v = is_nil(c) ? 0 : V_UNINT(c);
  if (v >= 3) { S->cframe[0] = V_NIL; return 1; }
  S->cframe[0] = V_INT(v + 1);
  return 1;
}
static int cf_add(a_State *S) {           /* __add: (t, n) -> 1000+n */
  S->cframe[0] = V_INT(1000 + V_UNINT(S->cframe[1]));
  return 1;
}

/* pcall wrapper to test error paths */
struct ErrUd { a_State *S; GCCoro *co; Value rets[4]; int n; int rc; };
static void tryresume(a_State *S, void *ud) {
  struct ErrUd *u = (struct ErrUd *)ud;
  (void)S;
  u->n = 4;
  u->rc = a_resume(u->S, u->co, u->rets, &u->n);
}

int main(void) {
  a_State *S = a_newstate();
  if (S == NULL) { printf("FAIL newstate\n"); return 1; }

  /* ============ T1: MOVE/LOADK/LOADI/LOADF/arith/CONCAT/RETURN ===== */
  {
    GCString *s0 = a_intern(S, "hello, ", 7);
    GCString *s1 = a_intern(S, "world", 5);
    Value consts[4] = {
      V_PTR(TAG_STR, s0), V_PTR(TAG_STR, s1), V_INT(100), V_INT(5)
    };
    Instruction code[18] = {
      Bx_MAKE(OP_LOADI, 0, (uint32_t)(10 + 0x10000)),   /* R0=10       */
      Bx_MAKE(OP_LOADI, 1, (uint32_t)(32 + 0x10000)),   /* R1=32       */
      OP_MAKE(OP_ADD, 2, 0, 1),                         /* R2=42       */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),                     /* mmbin filler*/
      OP_MAKE(OP_ADDK, 3, 0, 2),                         /* R3=10+100   */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_ADDI, 4, 0, (uint32_t)(uint8_t)-3),     /* R4=10-3     */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_ADD, 5, 0, RKC_K(3)),                  /* R5=10+K3=15 */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_MOVE, 6, 2, 0),
      OP_MAKE(OP_MOVE, 7, 3, 0),
      OP_MAKE(OP_MOVE, 8, 4, 0),
      OP_MAKE(OP_MOVE, 9, 5, 0),
      Bx_MAKE(OP_LOADK, 10, 0),                          /* R10="hello, "*/
      Bx_MAKE(OP_LOADK, 11, 1),                           /* R11="world"  */
      OP_MAKE(OP_CONCAT, 12, 10, 2),                     /* R12=concat   */
      OP_MAKE(OP_RETURN, 6, 8, 0)                        /* R6..R12 (7)  */
    };
    GCProto *p = mkproto(S, 18, code, 4, consts, 0, NULL, 0, NULL,
                         0, 13, 0);
    Value r[16];
    int rc = runproto(S, p, r, 16);
    chkcount("T1 result count", rc, 7);
    if (rc >= 0) {
      chkint("T1 ADD",        r[0], 42);
      chkint("T1 ADDK",       r[1], 110);
      chkint("T1 ADDI",       r[2], 7);
      chkint("T1 ADD (K in C)", r[3], 15);
      chkstr("T1 const 0",    r[4], "hello, ");
      chkstr("T1 const 1",    r[5], "world");
      chkstr("T1 CONCAT",      r[6], "hello, world");
    }
    a_gcfull(S);
  }

  /* ============ T2: table set/get, growth, int + string + float keys = */
  {
    GCString *k1 = a_intern(S, "k1", 2);
    Value consts[3] = {
      V_PTR(TAG_STR, k1), V_FLT(2.5), V_FLT(3.0)
    };
    Instruction code[68];
    uint32_t n = 0;
    code[n++] = Bx_MAKE(OP_NEWTABLE, 0, 4);          /* array hint 4   */
    code[n++] = Bx_MAKE(OP_LOADI, 1, (uint32_t)(139 + 0x10000));
    for (uint32_t key = 1; key <= 40; key++)         /* t[1..40]=139   */
      code[n++] = OP_MAKE(OP_SETI, 0, (uint32_t)key, 1);
    code[n++] = OP_MAKE(OP_GETI, 2, 0, 1);           /* t[1]           */
    code[n++] = OP_MAKE(OP_GETI, 3, 0, 40);          /* t[40]          */
    code[n++] = Bx_MAKE(OP_LOADK, 4, 0);            /* "k1"           */
    code[n++] = Bx_MAKE(OP_LOADI, 5, (uint32_t)(777 + 0x10000));
    code[n++] = OP_MAKE(OP_SETFIELD, 0, 5, 0);      /* t.k1 = 777     */
    code[n++] = OP_MAKE(OP_GETFIELD, 6, 0, 0);      /* t.k1           */
    code[n++] = Bx_MAKE(OP_LOADI, 7, (uint32_t)(12345 + 0x10000));
    code[n++] = OP_MAKE(OP_SETTABLE, 0, 4, 7);      /* t[R4]=12345    */
    code[n++] = OP_MAKE(OP_GETTABLE, 8, 0, 4);      /* t[R4]          */
    code[n++] = OP_MAKE(OP_LEN, 9, 0, 0);           /* #t             */
    code[n++] = Bx_MAKE(OP_LOADI, 10, (uint32_t)(999 + 0x10000));
    code[n++] = OP_MAKE(OP_SETI, 0, 50, 10);        /* t[50] (hash)   */
    code[n++] = OP_MAKE(OP_GETI, 11, 0, 50);        /* t[50]          */
    code[n++] = Bx_MAKE(OP_LOADK, 12, 1);           /* 2.5            */
    code[n++] = Bx_MAKE(OP_LOADI, 13, (uint32_t)(555 + 0x10000));
    code[n++] = OP_MAKE(OP_SETTABLE, 0, 12, 13);    /* t[2.5]=555     */
    code[n++] = OP_MAKE(OP_GETTABLE, 14, 0, 12);    /* t[2.5]         */
    code[n++] = Bx_MAKE(OP_LOADK, 15, 2);           /* 3.0            */
    code[n++] = Bx_MAKE(OP_LOADI, 16, (uint32_t)(333 + 0x10000));
    code[n++] = OP_MAKE(OP_SETTABLE, 0, 15, 16);    /* t[3.0]=333     */
    code[n++] = OP_MAKE(OP_GETI, 17, 0, 3);         /* t[3] (== t[3.0])*/
    code[n++] = OP_MAKE(OP_LOADNIL, 18, 1, 0);      /* R18 = nil      */
    code[n++] = OP_MAKE(OP_SETFIELD, 0, 18, 0);    /* t.k1 = nil     */
    code[n++] = OP_MAKE(OP_LEN, 19, 0, 0);          /* #t after del   */
    code[n++] = OP_MAKE(OP_GETFIELD, 20, 0, 0);    /* t.k1 -> nil    */
    code[n++] = OP_MAKE(OP_RETURN, 2, 20, 0);       /* R2..R20 (19)   */
    while (n < 68) code[n++] = OP_MAKE(OP_EXTRAARG, 0, 0, 0);
    GCProto *p = mkproto(S, 68, code, 3, consts, 0, NULL, 0, NULL,
                         0, 21, 0);
    Value r[24];
    int rc = runproto(S, p, r, 24);
    chkcount("T2 result count", rc, 19);
    if (rc >= 19) {
      chkint("T2 GETI t[1]",       r[0], 139);
      chkint("T2 GETI t[40]",      r[1], 139);
      chkstr("T2 k1 string",       r[2], "k1");
      chkint("T2 SETFIELD value",  r[3], 777);
      chkint("T2 GETFIELD",        r[4], 777);
      chkint("T2 SETTABLE val",    r[5], 12345);
      chkint("T2 GETTABLE",        r[6], 12345);
      chkint("T2 LEN (40+1)",      r[7], 41);
      chkint("T2 t[50] value",     r[8], 999);
      chkint("T2 GETI t[50]",      r[9], 999);
      chkflt("T2 float key",       r[10], 2.5);
      chkint("T2 t[2.5] value",    r[11], 555);
      chkint("T2 GETTABLE t[2.5]", r[12], 555);
      chkflt("T2 3.0 const",       r[13], 3.0);
      chkint("T2 t[3.0] value",    r[14], 333);
      chkint("T2 GETI t[3]",       r[15], 333);
      chknil("T2 LOADNIL",         r[16]);
      chkint("T2 LEN after del",   r[17], 42);
      chknil("T2 t.k1 deleted",    r[18]);
    }
    a_gcfull(S);
  }

  /* ============ T2b: rehash + int-key migration to array ============ */
  {
    GCString *m1 = a_intern(S, "m1", 2);
    GCString *m2 = a_intern(S, "m2", 2);
    GCString *m3 = a_intern(S, "m3", 2);
    Value consts[3] = { V_PTR(TAG_STR, m1), V_PTR(TAG_STR, m2),
                        V_PTR(TAG_STR, m3) };
    Instruction code[18] = {
      Bx_MAKE(OP_NEWTABLE, 0, 0),
      Bx_MAKE(OP_LOADI, 1, (uint32_t)(55 + 0x10000)),
      OP_MAKE(OP_SETI, 0, 5, 1),          /* t[5]=55 in hash            */
      OP_MAKE(OP_SETI, 0, 1, 1),          /* t[1] -> array append       */
      OP_MAKE(OP_SETI, 0, 2, 1),
      OP_MAKE(OP_SETI, 0, 3, 1),
      OP_MAKE(OP_SETI, 0, 4, 1),          /* ause=4; hash holds 5       */
      Bx_MAKE(OP_LOADK, 2, 0),
      OP_MAKE(OP_SETFIELD, 0, 2, 0),      /* t.m1                       */
      Bx_MAKE(OP_LOADK, 2, 1),
      OP_MAKE(OP_SETFIELD, 0, 2, 1),      /* t.m2 (rehash)              */
      Bx_MAKE(OP_LOADK, 2, 2),
      OP_MAKE(OP_SETFIELD, 0, 2, 2),      /* t.m3                       */
      OP_MAKE(OP_GETI, 3, 0, 5),          /* t[5] after migration       */
      OP_MAKE(OP_LEN, 4, 0, 0),            /* 5 + 3                      */
      OP_MAKE(OP_RETURN, 3, 3, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0)
    };
    GCProto *p = mkproto(S, 18, code, 3, consts, 0, NULL, 0, NULL,
                         0, 5, 0);
    Value r[8];
    int rc = runproto(S, p, r, 8);
    chkcount("T2b result count", rc, 2);
    if (rc >= 2) {
      chkint("T2b migrated t[5]", r[0], 55);
      chkint("T2b LEN after migration", r[1], 8);
    }
    a_gcfull(S);
  }

  /* ============ T3: coroutine round-trip (yield via C fn) ========== */
  {
    Value consts[1] = { a_cclo_new(S, cf_yield) };
    Instruction code[8] = {
      Bx_MAKE(OP_LOADK, 0, 0),                    /* R0 = yield     */
      Bx_MAKE(OP_LOADI, 1, (uint32_t)(42 + 0x10000)),
      OP_MAKE(OP_CALL, 0, 2, 2),                 /* yield(42)      */
      Bx_MAKE(OP_LOADI, 2, (uint32_t)(1 + 0x10000)),
      OP_MAKE(OP_ADD, 3, 0, 2),                   /* R3 = arg + 1   */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_RETURN1, 3, 0, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0)
    };
    GCProto *p = mkproto(S, 8, code, 1, consts, 0, NULL, 0, NULL,
                         0, 4, 0);
    GCCoro *co = a_coro_new(S, mkclosure(S, p));
    Value r[8];
    int n = 8;
    int rc = a_resume(S, co, r, &n);             /* first: yields 42 */
    chkcount("T3 resume1 count", rc, 1);
    if (rc >= 1) chkint("T3 yield value", r[0], 42);
    chkcount("T3 status YIELD", co->status, CORO_YIELD);
    /* second resume: pass 7 in, expect 8 out */
    r[0] = V_INT(7);
    n = 1;
    rc = a_resume(S, co, r, &n);
    chkcount("T3 resume2 count", rc, 1);
    if (rc >= 1) chkint("T3 result", r[0], 8);
    chkcount("T3 status DONE", co->status, CORO_DONE);
    /* third resume must fail: dead coroutine */
    struct ErrUd ud = { S, co, {0}, 0, 0 };
    if (a_pcall(S, tryresume, &ud) != 0) {
      npass++;
      printf("ok   T3 dead-resume errors (%s)\n", S->errmsg);
    } else {
      nfail++;
      printf("FAIL T3 dead-resume did not error\n");
    }
    a_gcfull(S);
  }

  /* ============ T4: upvalue close across frame pop ================= */
  {
    uint8_t updesc[2] = { 1, 0 };                 /* instack, idx 0 */
    Instruction inner[6] = {
      OP_MAKE(OP_GETUPVAL, 0, 0, 0),              /* R0 = upval 0   */
      Bx_MAKE(OP_LOADI, 1, (uint32_t)(1 + 0x10000)),
      OP_MAKE(OP_ADD, 2, 0, 1),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_SETUPVAL, 2, 0, 0),              /* upval0 = R2    */
      OP_MAKE(OP_RETURN1, 2, 0, 0)
    };
    GCProto *sub = mkproto(S, 6, inner, 0, NULL, 0, NULL, 1, updesc,
                            0, 3, 0);
    GCProto *subs[1] = { sub };
    Instruction outer[4] = {
      Bx_MAKE(OP_LOADI, 0, (uint32_t)(100 + 0x10000)),
      Bx_MAKE(OP_CLOSURE, 1, 0),                 /* R1 = closure(sub) */
      OP_MAKE(OP_RETURN1, 1, 0, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0)
    };
    GCProto *p = mkproto(S, 4, outer, 0, NULL, 1, subs, 0, NULL,
                         0, 2, 0);
    Value r[4];
    int rc = runproto(S, p, r, 4);
    chkcount("T4 outer count", rc, 1);
    if (rc >= 1 && is_clov(r[0])) {
      npass++; printf("ok   T4 outer returned closure\n");
      /* run the SAME closure in two separate coroutines: the closed
       * upvalue must carry state across them (100 -> 101 -> 102) */
      Value clov = r[0];
      GCCoro *co1 = a_coro_new(S, clov);
      int n = 4;
      rc = a_resume(S, co1, r, &n);
      chkcount("T4 call1 count", rc, 1);
      if (rc >= 1) chkint("T4 closed upvalue read+write", r[0], 101);
      GCCoro *co2 = a_coro_new(S, clov);
      n = 4;
      rc = a_resume(S, co2, r, &n);
      chkcount("T4 call2 count", rc, 1);
      if (rc >= 1) chkint("T4 closed upvalue persists", r[0], 102);
    } else {
      nfail++; printf("FAIL T4 outer did not return a closure\n");
    }
    a_gcfull(S);
  }

  /* ============ T4c: open upvalue write-through ==================== */
  {
    uint8_t updesc[2] = { 1, 0 };
    Instruction inner[6] = {
      OP_MAKE(OP_GETUPVAL, 0, 0, 0),
      Bx_MAKE(OP_LOADI, 1, (uint32_t)(1 + 0x10000)),
      OP_MAKE(OP_ADD, 2, 0, 1),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_SETUPVAL, 2, 0, 0),
      OP_MAKE(OP_RETURN1, 2, 0, 0)
    };
    GCProto *sub = mkproto(S, 6, inner, 0, NULL, 0, NULL, 1, updesc,
                            0, 3, 0);
    GCProto *subs[1] = { sub };
    Instruction outer[10] = {
      Bx_MAKE(OP_LOADI, 0, (uint32_t)(10 + 0x10000)),
      Bx_MAKE(OP_CLOSURE, 1, 0),                 /* captures R0    */
      OP_MAKE(OP_MOVE, 2, 1, 0),
      OP_MAKE(OP_CALL, 2, 1, 2),                 /* f() -> R2      */
      OP_MAKE(OP_MOVE, 3, 1, 0),                 /* reload (window) */
      OP_MAKE(OP_CALL, 3, 1, 2),                 /* f() -> R3      */
      OP_MAKE(OP_MOVE, 4, 0, 0),                 /* R0 through upv */
      OP_MAKE(OP_RETURN, 2, 3, 0),               /* R2,R3,R4       */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0)
    };
    GCProto *p = mkproto(S, 10, outer, 0, NULL, 1, subs, 0, NULL,
                         0, 5, 0);
    Value r[8];
    int rc = runproto(S, p, r, 8);
    chkcount("T4c result count", rc, 3);
    if (rc >= 3) {
      chkint("T4c first call", r[0], 11);
      chkint("T4c second call", r[1], 12);
      chkint("T4c outer slot saw write", r[2], 12);
    }
    a_gcfull(S);
  }

  /* ============ T5: varargs ======================================== */
  {
    /* inner: function(a, ...) -> a + sum(...) */
    Instruction iv[8] = {
      OP_MAKE(OP_VARARGPREP, 1, 0, 0),           /* A = nfix = 1   */
      OP_MAKE(OP_VARARG, 1, 0, 0),                /* all -> R1..   */
      OP_MAKE(OP_ADD, 4, 1, 2),                   /* 2 + 3          */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_ADD, 4, 4, 0),                   /* + a (=1)       */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_RETURN1, 4, 0, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0)
    };
    GCProto *ivp = mkproto(S, 8, iv, 0, NULL, 0, NULL, 0, NULL,
                           1, 5, F_PROTO_VARG);
    Value consts[1] = { mkclosure(S, ivp) };
    Instruction main[6] = {
      Bx_MAKE(OP_LOADK, 0, 0),
      Bx_MAKE(OP_LOADI, 1, (uint32_t)(1 + 0x10000)),
      Bx_MAKE(OP_LOADI, 2, (uint32_t)(2 + 0x10000)),
      Bx_MAKE(OP_LOADI, 3, (uint32_t)(3 + 0x10000)),
      OP_MAKE(OP_CALL, 0, 4, 2),                  /* f(1,2,3)       */
      OP_MAKE(OP_RETURN1, 0, 0, 0)
    };
    GCProto *p = mkproto(S, 6, main, 1, consts, 0, NULL, 0, NULL,
                         0, 4, 0);
    Value r[8];
    int rc = runproto(S, p, r, 8);
    chkcount("T5 result count", rc, 1);
    if (rc >= 1) chkint("T5 vararg sum", r[0], 6);

    /* want-all call + fixed-count VARARG with nil padding */
    Instruction iv2[4] = {
      OP_MAKE(OP_VARARGPREP, 0, 0, 0),           /* nfix = 0       */
      OP_MAKE(OP_VARARG, 0, 0, 3),                /* 2 wanted        */
      OP_MAKE(OP_RETURN, 0, 3, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0)
    };
    GCProto *ivp2 = mkproto(S, 4, iv2, 0, NULL, 0, NULL, 0, NULL,
                            0, 3, F_PROTO_VARG);
    Value consts2[1] = { mkclosure(S, ivp2) };
    Instruction main2[4] = {
      Bx_MAKE(OP_LOADK, 0, 0),
      Bx_MAKE(OP_LOADI, 1, (uint32_t)(9 + 0x10000)),
      OP_MAKE(OP_CALL, 0, 2, 0),                 /* want ALL        */
      OP_MAKE(OP_RETURN, 0, 0, 0)                /* up to top       */
    };
    GCProto *p2 = mkproto(S, 4, main2, 1, consts2, 0, NULL, 0, NULL,
                          0, 2, 0);
    int rc2 = runproto(S, p2, r, 8);
    chkcount("T5b result count", rc2, 2);
    if (rc2 >= 2) {
      chkint("T5b vararg value", r[0], 9);
      chknil("T5b vararg pad", r[1]);
    }
    a_gcfull(S);
  }

  /* ============ T6: numeric for (int + float) ====================== */
  {
    Instruction code[10] = {
      Bx_MAKE(OP_LOADI, 0, (uint32_t)(0 + 0x10000)),/* sum = 0        */
      Bx_MAKE(OP_LOADI, 1, (uint32_t)(1 + 0x10000)),
      Bx_MAKE(OP_LOADI, 2, (uint32_t)(5 + 0x10000)),
      Bx_MAKE(OP_LOADI, 3, (uint32_t)(1 + 0x10000)),
      Bx_MAKE(OP_FORPREP, 1, 0),                 /* patched below  */
      OP_MAKE(OP_ADD, 0, 0, 4),                  /* sum += control  */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      Bx_MAKE(OP_FORLOOP, 1, 0),                 /* patched below  */
      OP_MAKE(OP_RETURN1, 0, 0, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0)
    };
    /* FORPREP at idx4 (pc after fetch = 5): skip -> idx8 => sBx = 2
     * FORLOOP at idx7 (pc after fetch = 8): back to idx5 => sBx = -3 */
    code[4] = Bx_MAKE(OP_FORPREP, 1, (uint32_t)(2 + 0x10000));
    code[7] = Bx_MAKE(OP_FORLOOP, 1,
                      (uint32_t)((-3 + 0x10000) & 0x1FFFF));
    GCProto *p = mkproto(S, 10, code, 0, NULL, 0, NULL, 0, NULL,
                         0, 5, 0);
    Value r[4];
    int rc = runproto(S, p, r, 4);
    chkcount("T6 result count", rc, 1);
    if (rc >= 1) chkint("T6 for 1..5 sum", r[0], 15);

    Value fconsts[3] = { V_FLT(0.5), V_FLT(2.5), V_FLT(1.0) };
    Instruction code2[10] = {
      Bx_MAKE(OP_LOADI, 0, (uint32_t)(0 + 0x10000)),
      Bx_MAKE(OP_LOADF, 1, 0),
      Bx_MAKE(OP_LOADF, 2, 1),
      Bx_MAKE(OP_LOADF, 3, 2),
      Bx_MAKE(OP_FORPREP, 1, (uint32_t)(2 + 0x10000)),
      OP_MAKE(OP_ADD, 0, 0, 4),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      Bx_MAKE(OP_FORLOOP, 1,
              (uint32_t)((-3 + 0x10000) & 0x1FFFF)),
      OP_MAKE(OP_RETURN1, 0, 0, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0)
    };
    GCProto *p2 = mkproto(S, 10, code2, 3, fconsts, 0, NULL, 0, NULL,
                           0, 5, 0);
    rc = runproto(S, p2, r, 4);
    chkcount("T6f result count", rc, 1);
    if (rc >= 1) chkflt("T6f for 0.5..2.5 sum", r[0], 4.5);
    a_gcfull(S);
  }

  /* ============ T7: generic for with C iterator ==================== */
  {
    Value consts[1] = { a_cclo_new(S, cf_iter) };
    Instruction code[10] = {
      Bx_MAKE(OP_LOADK, 0, 0),                   /* iterator        */
      OP_MAKE(OP_LOADNIL, 1, 1, 0),              /* state            */
      OP_MAKE(OP_LOADNIL, 2, 1, 0),              /* control          */
      Bx_MAKE(OP_LOADI, 6, (uint32_t)(0 + 0x10000)),/* sum = 0         */
      Bx_MAKE(OP_TFORPREP, 0, (uint32_t)(2 + 0x10000)), /* -> TFORCALL */
      OP_MAKE(OP_ADD, 6, 6, 2),                  /* sum += loop var  */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_TFORCALL, 0, 0, 1),             /* 1 result          */
      Bx_MAKE(OP_TFORLOOP, 0,
              (uint32_t)((-4 + 0x10000) & 0x1FFFF)),   /* back to body */
      OP_MAKE(OP_RETURN1, 6, 0, 0)
    };
    GCProto *p = mkproto(S, 10, code, 1, consts, 0, NULL, 0, NULL,
                         0, 7, 0);
    Value r[4];
    int rc = runproto(S, p, r, 4);
    chkcount("T7 result count", rc, 1);
    if (rc >= 1) chkint("T7 generic-for sum", r[0], 6);
    a_gcfull(S);
  }

  /* ============ T8: SETLIST ======================================== */
  {
    Instruction code[10] = {
      Bx_MAKE(OP_NEWTABLE, 0, 0),
      Bx_MAKE(OP_LOADI, 1, (uint32_t)(10 + 0x10000)),
      Bx_MAKE(OP_LOADI, 2, (uint32_t)(20 + 0x10000)),
      Bx_MAKE(OP_LOADI, 3, (uint32_t)(30 + 0x10000)),
      Bx_MAKE(OP_LOADI, 4, (uint32_t)(40 + 0x10000)),
      Bx_MAKE(OP_LOADI, 5, (uint32_t)(50 + 0x10000)),
      OP_MAKE(OP_SETLIST, 0, 5, 0),              /* t[1..5]         */
      OP_MAKE(OP_LEN, 6, 0, 0),
      OP_MAKE(OP_GETI, 7, 0, 3),
      OP_MAKE(OP_RETURN, 6, 3, 0)
    };
    GCProto *p = mkproto(S, 10, code, 0, NULL, 0, NULL, 0, NULL,
                         0, 8, 0);
    Value r[4];
    int rc = runproto(S, p, r, 4);
    chkcount("T8 result count", rc, 2);
    if (rc >= 2) {
      chkint("T8 SETLIST len", r[0], 5);
      chkint("T8 SETLIST t[3]", r[1], 30);
    }
    a_gcfull(S);
  }

  /* ============ T9: metamethods (__add, __index chains) ============ */
  {
    /* build mt = { __add = cf_add, __index = { x = 99 } } via bytecode */
    GCString *kadd = a_intern(S, "__add", 5);
    GCString *kindex = a_intern(S, "__index", 8);
    GCString *kx = a_intern(S, "x", 1);
    Value mconsts[4] = {
      a_cclo_new(S, cf_add), V_PTR(TAG_STR, kadd),
      V_PTR(TAG_STR, kindex), V_PTR(TAG_STR, kx)
    };
    Instruction mcode[12] = {
      Bx_MAKE(OP_NEWTABLE, 0, (uint32_t)(1u << 8)),   /* hash hint 1 */
      Bx_MAKE(OP_LOADK, 1, 0),
      OP_MAKE(OP_SETFIELD, 0, 1, 1),             /* mt.__add        */
      Bx_MAKE(OP_NEWTABLE, 2, (uint32_t)(1u << 8)),
      Bx_MAKE(OP_LOADK, 3, 3),                   /* "x"             */
      Bx_MAKE(OP_LOADI, 4, (uint32_t)(99 + 0x10000)),
      OP_MAKE(OP_SETFIELD, 2, 4, 3),             /* h.x = 99        */
      OP_MAKE(OP_MOVE, 3, 2, 0),
      OP_MAKE(OP_SETFIELD, 0, 3, 2),             /* mt.__index = h  */
      OP_MAKE(OP_MOVE, 1, 2, 0),                 /* R1 = h           */
      OP_MAKE(OP_RETURN, 0, 3, 0),               /* (mt, h)          */
      OP_MAKE(OP_EXTRAARG, 0, 0, 0),
      OP_MAKE(OP_EXTRAARG, 0, 0, 0)
    };
    GCProto *mp = mkproto(S, 12, mcode, 4, mconsts, 0, NULL, 0, NULL,
                          0, 5, 0);
    Value mr[4];
    int mrc = runproto(S, mp, mr, 4);
    chkcount("T9 mt build count", mrc, 2);
    if (mrc < 2 || !is_tblv(mr[0]) || !is_tblv(mr[1])) {
      nfail++; printf("FAIL T9 mt build\n");
    } else {
      npass++; printf("ok   T9 mt built\n");
      /* t: empty table with meta = mt, wired here in C */
      Instruction ncode[2] = {
        Bx_MAKE(OP_NEWTABLE, 0, 0),
        OP_MAKE(OP_RETURN1, 0, 0, 0)
      };
      GCProto *np2 = mkproto(S, 2, ncode, 0, NULL, 0, NULL, 0, NULL,
                             0, 1, 0);
      Value nr[4];
      if (runproto(S, np2, nr, 4) != 1 || !is_tblv(nr[0])) {
        nfail++; printf("FAIL T9 table build\n");
      } else {
        GCTable *t = (GCTable *)V_UNPTR(nr[0]);
        GCTable *mt = (GCTable *)V_UNPTR(mr[0]);
        t->meta = mt;
        t->hdr.flags |= F_TBL_META;
        t->flags |= F_TBL_META;

        GCString *knope = a_intern(S, "nope", 4);
        Value consts[3] = {
          V_PTR(TAG_TBL, t), V_PTR(TAG_STR, knope), V_PTR(TAG_STR, kx)
        };
        Instruction code[12] = {
          Bx_MAKE(OP_LOADK, 0, 0),               /* R0 = t           */
          Bx_MAKE(OP_LOADI, 1, (uint32_t)(5 + 0x10000)),
          OP_MAKE(OP_ADD, 2, 0, 1),               /* t + 5 (fails)    */
          OP_MAKE(OP_MMBIN, 0, 1, 0),             /* __add (ev id 0)  */
          OP_MAKE(OP_MOVE, 4, 0, 0),              /* R4 = t           */
          OP_MAKE(OP_GETFIELD, 5, 4, 2),          /* t.x -> 99        */
          Bx_MAKE(OP_LOADK, 6, 1),                /* "nope"           */
          OP_MAKE(OP_GETFIELD, 7, 4, 1),          /* t.nope -> nil    */
          OP_MAKE(OP_MOVE, 8, 5, 0),
          OP_MAKE(OP_MOVE, 9, 7, 0),
          OP_MAKE(OP_RETURN, 2, 9, 0),            /* R2..R9 (8 vals)  */
          OP_MAKE(OP_EXTRAARG, 0, 0, 0)
        };
        GCProto *p = mkproto(S, 12, code, 3, consts, 0, NULL, 0, NULL,
                             0, 10, 0);
        Value r[12];
        int rc = runproto(S, p, r, 12);
        chkcount("T9 result count", rc, 8);
        if (rc >= 8) {
          chkint("T9 __add result", r[0], 1005);
          chknil("T9 untouched register", r[1]);
          if (is_tblv(r[2])) { npass++; printf("ok   T9 table value\n"); }
          else { nfail++; printf("FAIL T9 table value\n"); }
          chkstr("T9 nope string", r[4], "nope");
          chkint("T9 __index table hit", r[3], 99);
          chknil("T9 __index miss", r[5]);
          chkint("T9 copied index hit", r[6], 99);
          chknil("T9 copied index miss", r[7]);
        }
      }
    }
    a_gcfull(S);
  }

  printf("---- %d passed, %d failed ----\n", npass, nfail);
  a_close(S);
  return nfail != 0;
}
