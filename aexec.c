/* aexec.c — ACS-Lua VM core (Agent D).
 * Dispatch loop, frames, coroutines, metamethod engine, table engine.
 *
 * ===================== REPRESENTATION / CONVENTIONS =====================
 * (documented per task contract; deviations from real Lua 5.4 are marked)
 *
 * CLOSURES: a C function is a GCClosure with proto == NULL and the Cfn
 * packed in the reserved `fn` Value field as V_PTR(TAG_CLO, f) (the boxed
 * word is never GC-marked: agc.c's OT_CLO traversal ignores `fn`; only
 * a_cclo_fnv reads it). Helpers: a_cclo_new / a_cclo_fnv (exported for
 * alib.c). Lua closures have proto != NULL; upvalues are the Value tail
 * ((Value *)((uint8_t *)clo + sizeof(GCClosure)))[i].
 *
 * UPVALUES: while OPEN, upvals[i] = V_PTR(TAG_UPV, upv) with upv->stacki =
 * absolute stack index and F_UPV_OPEN set; reads/writes go through the
 * stack slot. On frame pop the upvalue CLOSES: upv->v takes the slot's
 * value, F_UPV_OPEN clears. Closures then self-heal lazily: the first
 * read after close replaces the boxed word with the plain value
 * (equivalent to the eager "upvals[i] = upv->v" switch, but needs no
 * closure back-pointers; documented deviation).
 *
 * OPEN-UPVALUE REGISTRY: file-local singly-linked list ordered by stacki.
 * NOTE (contract problem, NOT worked around): agc.c does not mark open
 * upvalues as GC roots the way Lua's lgc.c does; instead the coro stack
 * high-water mark (co->top, see below) keeps every slot an open upvalue
 * can point at inside the marked region. A dead closure's open upvalue
 * may still be swept by the GC while listed; upvals_close() validates
 * every entry (type/color/flag) before touching it and silently drops
 * dead ones. A proper fix needs a root-registration API in agc.c.
 *
 * FRAME LAYOUT: registers R[0..] of a frame live at stack[fbase .. ].
 * The callee value of a call sits at R[A] of the CALLER (stack[fbase +
 * A]); the callee frame starts at fbase' = fbase + A + 1 (its R[0] is
 * the first argument), so caller registers above the call slot are, by
 * the Lua register-allocation contract, dead across the call.
 *
 * retreg PACKING (WANT_ALL convention): frame->retreg = dst<<16 | want.
 * dst is an ABSOLUTE stack index (caller base + A). want = C-1 results
 * (fixed) or 0xFFFF = all results.
 *
 * TOP TRACKING: Frame.top is the frame-logical floating top (frame
 * relative), = proto->maxstack normally, extended by want-all result
 * deliveries, VARARG C=0 and used by open instructions (CALL/RETURN/
 * SETLIST with B==0). co->top is the GC mark high-water: it never
 * shrinks while a coroutine runs (stale slots always hold valid Values,
 * so over-marking is safe) and is set exactly at coroutine completion.
 * This is what keeps open-upvalue targets and caller locals live across
 * nested calls without barriers on every register move.
 *
 * VARARGS: the extra arguments are moved by OP_VARARGPREP to
 * [fbase+maxstack, fbase+maxstack+varn) and recorded in a file-local
 * LIFO side stack of (frame index, varbase, varn) tuples, pushed on
 * VARARGPREP, popped on frame pop (single-state assumption; Frame has
 * no vararg fields — documented choice per task).
 *
 * YIELD MECHANISM: a_yield copies the values to a file-local buffer and
 * longjmps to a resume point (static jmp_buf armed by a_resume; nested
 * resumes save/restore it — innermost wins). A static "C-call context"
 * records the pending inline C call site (dst/want or the C frame);
 * a_resume's landing code delivers the yielded values as that call's
 * results, so the yielding C function never returns. Yields from
 * metamethod C functions (no call site to deliver to) error out.
 *
 * INSTRUCTION ENCODING (aopcodes.h): OP>>25, A>>17 (8 bits), B>>9,
 * C&0xFF. Rk encoding applies to the C field: 9 bits (8-bit index +
 * k flag in word bit 8). The nominal Rk-in-B bit (word bit 17)
 * collides with A's bit 0, so the VM reads every B operand as a plain
 * register; constants reach arithmetic through the *K opcodes
 * (documented contract problem). iABx: Bx = i & 0x1FFFF;
 * sBx = Bx - 0x10000.
 *
 * TABLE ENGINE: 0-based array part is a documented deviation from Lua's
 * 1-based internals (keys 1..ause at apart[0..ause-1]); linear-probe
 * hash part, power-of-two hsize >= A_TBLH0, hused includes tombstones;
 * growth check (hused+1)*4 > hsize*3 rehashes (dropping tombs, migrating
 * int key ause+1 into the array part). The GCTable header never moves
 * (parts are separate allocations; aobj.h identity stability).
 *
 * MMBIN* event ids (C operand): 0 __add 1 __sub 2 __mul 3 __mod 4 __pow
 * 5 __div 6 __idiv 7 __band 8 __bor 9 __bxor 10 __shl 11 __shr.
 *
 * TFOR layout: R[A]=iterator R[A+1]=state R[A+2]=control(loop var),
 * results from R[A+3]; TFORPREP jumps to the loop-end TFORCALL (the
 * first iteration check calls the iterator before the body), TFORLOOP
 * copies R[A+3] -> R[A+2] and jumps back.
 *
 * LOADF A Bx: R[A] := consts[Bx] (the constant must be a float Value;
 * LOADI is the raw sBx literal). See opcode site.
 *
 * SETLIST A B C: values R[A+1..A+B]; B==0 -> up to Frame.top; keys
 * base+1.. with base = C*50 (50-value blocks, Lua batching); if bit 8
 * of the C field is set, the following EXTRAARG extends the block
 * number: base = (Bx(EXTRAARG) * 256 + C) * 50.
 * ==================================================================== */

#include "astate.h"
#include "aopcodes.h"
#include "aops.h"
#include "agc_int.h"
#include <math.h>

/* ================================================================== */
/* 0. Small shared helpers                                             */
/* ================================================================== */

#define WANT_ALL   0xFFFFu          /* retreg want field: all results  */
#define RETWANT    0xFFFFu
#define MAXCHAIN   100u             /* __index/__newindex/__call limit */

/* sBx: signed offset embedded in the 17-bit Bx field. */
static inline int32_t sBx_get(Instruction i) {
  return (int32_t)Bx_GET(i) - 0x10000;
}

/* Rk field reader for C (9-bit: index + k flag in bit 8 of the word). */
static inline uint32_t kCfld(Instruction i) {
  return (uint32_t)i & 0x1FFu;
}
/* condition bit of comparisons/tests: bit 8 of the word (C field bit 8) */
static inline uint32_t kbit(Instruction i) {
  return ((uint32_t)i >> 8) & 1u;
}

static const char *typename_(Value v) {
  switch (V_TAG(v)) {
  case TAG_NIL:   return "nil";
  case TAG_FALSE: case TAG_TRUE: return "boolean";
  case TAG_INT:   return "number";
  case TAG_STR:   return "string";
  case TAG_TBL:   return "table";
  case TAG_CLO:   return "function";
  case TAG_CORO:  return "coroutine";
  default:        return "userdata";
  }
}

/* GCProto tail layout (aobj.h comment; mirrors agc.c gray_step):
 * code[ncodes] | consts[nconsts] | subprotos[nproto] | lines[ncodes] |
 * updesc[nups*2] (instack,idx pairs). */
static inline Instruction *proto_code(GCProto *p) {
  return (Instruction *)((uint8_t *)p + sizeof(GCProto));
}
static inline Value *proto_consts(GCProto *p) {
  return (Value *)(proto_code(p) + p->ncodes);
}
static inline GCProto **proto_subs(GCProto *p) {
  return (GCProto **)(proto_consts(p) + p->nconsts);
}
static inline uint8_t *proto_updesc(GCProto *p) {
  /* lines[ncodes] sits between subprotos and updesc (aobj.h comment) */
  return (uint8_t *)((uint16_t *)(proto_subs(p) + p->nproto) + p->ncodes);
}

static inline Value *clo_upvals(GCClosure *cl) {
  return (Value *)((uint8_t *)cl + sizeof(GCClosure));
}
static inline Cfn clo_cfn(GCClosure *cl) {
  return (Cfn)(uintptr_t)V_UNPTR(cl->fn);
}

/* ================================================================== */
/* 1. Interned metamethod event keys (§61.2 store-once)                */
/* ================================================================== */

/* Event-name table; index doubles as MMBIN* event id for the binops. */
enum {
  EV_ADD, EV_SUB, EV_MUL, EV_MOD, EV_POW, EV_DIV, EV_IDIV,
  EV_BAND, EV_BOR, EV_BXOR, EV_SHL, EV_SHR,
  EV_UNM, EV_BNOT, EV_LEN, EV_CONCAT, EV_EQ, EV_LT, EV_LE,
  EV_INDEX, EV_NEWINDEX, EV_CALL, EV_TOSTRING,
  EV__COUNT
};
static const char *const evname[EV__COUNT] = {
  "__add", "__sub", "__mul", "__mod", "__pow", "__div", "__idiv",
  "__band", "__bor", "__bxor", "__shl", "__shr",
  "__unm", "__bnot", "__len", "__concat", "__eq", "__lt", "__le",
  "__index", "__newindex", "__call", "__tostring"
};
/* bit set for the bitwise events (error message wording) */
static const bool evbitwise[EV__COUNT] = {
  [EV_BAND]=1,[EV_BOR]=1,[EV_BXOR]=1,[EV_SHL]=1,[EV_SHR]=1,[EV_BNOT]=1
};

/* Cached interned keys. Static storage: one live state per process is
 * assumed throughout (single-state assumption; a_newstate reuses the
 * cache, which keeps working because interning is idempotent per
 * state and the values are only compared via raw equality inside one
 * state's tables — documented limitation). */
static Value evkeys[EV__COUNT];

static Value ev_key(a_State *S, unsigned e) {
  if (evkeys[e] == 0)
    evkeys[e] = V_PTR(TAG_STR,
                      a_intern(S, evname[e], (uint32_t)strlen(evname[e])));
  return evkeys[e];
}

/* Interned key for an arbitrary (non-table) event name: uncached path,
 * used only by external callers of a_trymeta. */
static Value event_key(a_State *S, const char *event) {
  for (unsigned e = 0; e < EV__COUNT; e++)
    if (strcmp(event, evname[e]) == 0)
      return ev_key(S, e);
  return V_PTR(TAG_STR, a_intern(S, event, (uint32_t)strlen(event)));
}

/* ================================================================== */
/* 2. Stack + frame array growth                                       */
/* ================================================================== */

/* GCCoro.top/base/stackcap are u16 (aobj.h), so the effective stack cap
 * is 65535 values, not A_MAXSTKV (1M) — contract problem, reported. */
static void stk_grow(a_State *S, GCCoro *co, uint32_t need) {
  if (need <= co->stackcap) return;
  if (need > 0xFFFFu) a_error(S, "stack overflow");
  uint32_t ncap = co->stackcap ? (uint32_t)co->stackcap : (uint32_t)A_STK0;
  while (ncap < need) ncap *= 2;
  if (ncap > 0xFFFFu) ncap = need;
  Value *ns = a_partgrow(S, co->stack,
                         (size_t)co->stackcap * sizeof(Value),
                         (size_t)ncap * sizeof(Value));
  /* init only the new region (§38.4): every slot must hold a valid
   * Value because stale slots above the live area stay GC-marked. */
  for (uint32_t i = co->stackcap; i < ncap; i++) ns[i] = V_NIL;
  co->stack = ns;
  co->stackcap = (uint16_t)ncap;
}

/* GCCoro.frames/nframes are u16, so the real frame-depth bound is 65535
 * (A_FRAMESLIM = 200000 can never be reached; contract note in report). */
static void frames_reserve(a_State *S, GCCoro *co) {
  if (co->frames < co->nframes) return;
  if (co->frames >= 0xFFFEu) a_error(S, "stack overflow");
  uint32_t ncap = (uint32_t)co->nframes * 2u;
  if (ncap < (uint32_t)A_FRM0) ncap = (uint32_t)A_FRM0;
  Frame *nf = a_partgrow(S, co->frame,
                         (size_t)co->nframes * sizeof(Frame),
                         (size_t)ncap * sizeof(Frame));
  co->frame = nf;
  co->nframes = (uint16_t)ncap;
}

/* ================================================================== */
/* 3. Vararg side stack (frame index -> varbase/varn)                  */
/* ================================================================== */

typedef struct VTab { uint32_t fidx, varbase, varn; } VTab;
static VTab *vtab;              /* file-local LIFO, grown as a part */
static uint32_t vtabn, vtabcap;

static void vtab_push(a_State *S, uint32_t fidx, uint32_t varbase,
                      uint32_t varn) {
  if (vtabn == vtabcap) {
    vtabcap = vtabcap ? vtabcap * 2u : 16u;
    vtab = a_partgrow(S, vtab, (size_t)(vtabcap / 2u) * sizeof(VTab),
                      (size_t)vtabcap * sizeof(VTab));
  }
  vtab[vtabn].fidx = fidx;
  vtab[vtabn].varbase = varbase;
  vtab[vtabn].varn = varn;
  vtabn++;
}

/* drop entries for frames >= fidx (LIFO pop) */
static void vtab_pop_to(uint32_t fidx) {
  while (vtabn > 0 && vtab[vtabn - 1].fidx >= fidx) vtabn--;
}

static void vtab_find(uint32_t fidx, uint32_t *varbase, uint32_t *varn) {
  if (vtabn > 0 && vtab[vtabn - 1].fidx == fidx) {
    *varbase = vtab[vtabn - 1].varbase;
    *varn = vtab[vtabn - 1].varn;
  } else {
    *varbase = 0; *varn = 0;
  }
}

/* ================================================================== */
/* 4. Open upvalue registry + accessors                                */
/* ================================================================== */

/* Dense registry of open upvalues (aobj.h's GCUpval has no link field;
 * a file-local array with swap-remove replaces Lua's per-thread linked
 * list — order is not needed, only stacki search + bulk close). */
static GCUpval **upreg;
static uint32_t upregn, upregcap;

static GCUpval *upval_find(uint32_t stacki) {
  for (uint32_t i = 0; i < upregn; i++)
    if (upreg[i]->stacki == stacki) return upreg[i];
  return NULL;
}

/* Create (or reuse) an open upvalue over absolute stack slot stacki. */
static GCUpval *upval_open(a_State *S, GCCoro *co, uint32_t stacki) {
  GCUpval *u = upval_find(stacki);
  if (u != NULL) return u;
  if (upregn == upregcap) {
    upregcap = upregcap ? upregcap * 2u : 16u;
    upreg = a_partgrow(S, upreg,
                       (size_t)(upregcap / 2u) * sizeof(GCUpval *),
                       (size_t)upregcap * sizeof(GCUpval *));
  }
  u = (GCUpval *)a_alloc(S, (uint32_t)sizeof(GCUpval), OT_UPV);
  u->v = co->stack[stacki];       /* conservative anchor; live value is
                                   * covered by the co->top high-water */
  u->stacki = stacki;
  u->hdr.flags |= F_UPV_OPEN;
  upreg[upregn++] = u;
  return u;
}

/* Close every open upvalue with stacki >= fbase (frame pop). Entries
 * whose object died (dead closure swept it — agc.c does not root open
 * upvalues) are validated before touching and dropped silently. */
static void upvals_close(a_State *S, GCCoro *co, uint32_t fbase) {
  uint32_t i = 0;
  while (i < upregn) {
    GCUpval *u = upreg[i];
    bool live = (u->hdr.type == OT_UPV && u->hdr.color != C_DEAD &&
                 (u->hdr.flags & F_UPV_OPEN));
    if (!live || u->stacki < fbase) { i++; continue; }
    if (live) {
      u->v = co->stack[u->stacki];
      u->hdr.flags &= (uint8_t)~F_UPV_OPEN;
    }
    upreg[i] = upreg[--upregn];   /* swap-remove */
  }
  (void)S;
}

/* Read upvalue idx of closure cl (stack needed while open). */
static Value upv_read(GCClosure *cl, uint8_t idx, Value *stack) {
  Value v = clo_upvals(cl)[idx];
  if (V_TAG(v) == TAG_UPV) {
    GCUpval *u = (GCUpval *)V_UNPTR(v);
    if (u->hdr.flags & F_UPV_OPEN) return stack[u->stacki];
    Value r = u->v;
    clo_upvals(cl)[idx] = r;      /* lazy self-heal unbox (see header) */
    return r;
  }
  return v;
}

/* Write upvalue idx of closure cl. */
static void upv_write(a_State *S, GCCoro *co, GCClosure *cl, uint8_t idx,
                      Value val) {
  Value v = clo_upvals(cl)[idx];
  if (V_TAG(v) == TAG_UPV) {
    GCUpval *u = (GCUpval *)V_UNPTR(v);
    if (u->hdr.flags & F_UPV_OPEN) {
      co->stack[u->stacki] = val;
      a_gc_barrier(S, &co->hdr, val);
      return;
    }
    u->v = val;
    a_gc_barrier(S, &u->hdr, val);
    return;
  }
  clo_upvals(cl)[idx] = val;
  a_gc_barrier(S, &cl->hdr, val);
}

/* ================================================================== */
/* 5. Table engine (raw; linear probe, 0-based array part)             */
/* ================================================================== */

/* Raw get. A miss returns V_NIL; live keys never store nil (nil stores
 * delete the key), so a nil result is always a miss. */
static Value tbl_rawget(GCTable *t, Value k) {
  if (is_int(k)) {
    int32_t idx = V_UNINT(k);
    if (idx >= 1 && (uint32_t)idx <= t->ause)
      return t->apart[idx - 1];
  }
  if (t->hpart == NULL) return V_NIL;
  uint32_t mask = (uint32_t)t->hsize - 1u;
  uint32_t p = a_hash(k) & mask;
  for (;;) {
    Value sk = t->hpart[p].key;
    if (is_nil(sk)) return V_NIL;              /* empty: end of cluster */
    if (sk != V_TOMB && a_keyeq(k, &t->hpart[p]))
      return t->hpart[p].val;
    p = (p + 1u) & mask;
  }
}

/* Migrate int keys ause+1.. into the array part, then rebuild hpart
 * sized for live+extra entries (drops tombstones). Header stays put
 * (identity stability); parts are separate allocations (§63.4). */
static void tbl_rehash(a_State *S, GCTable *t, uint32_t extra) {
  /* count live entries */
  uint32_t live = 0;
  for (uint32_t i = 0; i < t->hsize; i++) {
    Value k = t->hpart[i].key;
    if (is_nil(k) || k == V_TOMB) continue;
    live++;
  }
  /* migrate ause+1, ause+2, ... while present (documented O(n^2) worst
   * case for adversarial insertion order; forward insertion — the
   * normal case — never reaches this path) */
  for (;;) {
    uint32_t want = (uint32_t)t->ause + 1u;
    uint32_t found = UINT32_MAX;
    for (uint32_t i = 0; i < t->hsize; i++) {
      Value k = t->hpart[i].key;
      if (k == V_TOMB || is_nil(k)) continue;
      if (is_int(k) && V_UNINT(k) >= 0 && (uint32_t)V_UNINT(k) == want) {
        found = i;
        break;
      }
    }
    if (found == UINT32_MAX) break;
    if (t->ause == t->asize) {           /* grow array part in place */
      uint32_t ncap = t->asize ? (uint32_t)t->asize * 2u : 4u;
      Value *nap = a_partgrow(S, t->apart,
                              (size_t)t->asize * sizeof(Value),
                              (size_t)ncap * sizeof(Value));
      for (uint32_t i = t->asize; i < ncap; i++) nap[i] = V_NIL;
      t->apart = nap;
      t->asize = (uint16_t)ncap;
    }
    t->apart[t->ause] = t->hpart[found].val;
    a_gc_barrier(S, &t->hdr, t->hpart[found].val);
    t->ause++;
    t->hpart[found].key = V_TOMB;        /* will be compacted below */
    t->hpart[found].val = V_NIL;
    live--;
  }
  uint32_t nh = (uint32_t)A_TBLH0;
  while (nh * 3u < (live + extra) * 4u) nh <<= 1;
  HashSlot *np = a_partnew(S, (size_t)nh * sizeof(HashSlot));
  for (uint32_t i = 0; i < nh; i++) { np[i].key = V_NIL; np[i].val = V_NIL; }
  uint32_t mask = nh - 1u;
  for (uint32_t i = 0; i < t->hsize; i++) {
    Value k = t->hpart[i].key;
    if (is_nil(k) || k == V_TOMB) continue;
    uint32_t p = a_hash(k) & mask;
    while (!is_nil(np[p].key)) p = (p + 1u) & mask;
    np[p].key = k;
    np[p].val = t->hpart[i].val;
  }
  a_partfree(S, t->hpart);
  t->hpart = np;
  t->hsize = (uint16_t)nh;
  t->hused = live;
}

/* Raw set (nil v deletes). Float keys with integral value normalize to
 * int keys (Lua 5.4 semantics); NaN keys are an error. */
static void tbl_rawset(a_State *S, GCTable *t, Value k, Value v) {
  if (is_flt(k)) {
    double d = V_UNFLT(k);
    if (d != d) a_error(S, "table index is NaN");
    if (d >= -2147483648.0 && d < 2147483648.0) {
      int32_t ii = (int32_t)d;
      if ((double)ii == d) k = V_INT(ii);  /* integral float -> int key */
    }
    /* out-of-range or non-integral floats stay hash keys */
  }
  if (is_int(k)) {
    int32_t idx = V_UNINT(k);
    if (idx >= 1 && (uint32_t)idx <= t->ause) {
      t->apart[idx - 1] = v;
      a_gc_barrier(S, &t->hdr, v);
      if (is_nil(v) && (uint32_t)idx == t->ause) {
        /* keep the ause prefix free of trailing nils (holes inside
         * stay — matches Lua's array limit semantics) */
        while (t->ause > 0 && is_nil(t->apart[t->ause - 1])) t->ause--;
      }
      return;
    }
    if (!is_nil(v) && (uint32_t)idx == (uint32_t)t->ause + 1u) {
      if (t->ause == t->asize) {              /* append: grow apart */
        uint32_t ncap = t->asize ? (uint32_t)t->asize * 2u : 4u;
        Value *nap = a_partgrow(S, t->apart,
                                (size_t)t->asize * sizeof(Value),
                                (size_t)ncap * sizeof(Value));
        for (uint32_t i = t->asize; i < ncap; i++) nap[i] = V_NIL;
        t->apart = nap;
        t->asize = (uint16_t)ncap;
      }
      t->apart[t->ause] = v;
      a_gc_barrier(S, &t->hdr, v);
      t->ause++;
      return;
    }
    /* out-of-prefix int keys live in the hash part */
  }
  if (is_nil(k)) a_error(S, "table index is nil");
  if (t->hpart == NULL) {                     /* lazily create hpart */
    t->hpart = a_partnew(S, (size_t)A_TBLH0 * sizeof(HashSlot));
    for (int i = 0; i < A_TBLH0; i++) {
      t->hpart[i].key = V_NIL; t->hpart[i].val = V_NIL;
    }
    t->hsize = A_TBLH0;
    t->hused = 0;
  }
  uint32_t mask = (uint32_t)t->hsize - 1u;
  uint32_t p = a_hash(k) & mask;
  uint32_t freep = UINT32_MAX;
  for (;;) {
    Value sk = t->hpart[p].key;
    if (is_nil(sk)) break;                    /* empty: absent */
    if (sk == V_TOMB) {
      if (freep == UINT32_MAX) freep = p;      /* reusable tombstone */
    } else if (a_keyeq(k, &t->hpart[p])) {
      if (is_nil(v)) {                         /* delete */
        t->hpart[p].key = V_TOMB;
        t->hpart[p].val = V_NIL;
      } else {
        t->hpart[p].val = v;
        a_gc_barrier(S, &t->hdr, v);
      }
      return;
    }
    p = (p + 1u) & mask;
  }
  if (is_nil(v)) return;                       /* delete of absent key */
  if ((uint32_t)(t->hused + 1u) * 4u > (uint32_t)t->hsize * 3u) {
    tbl_rehash(S, t, 1u);                      /* grow, then retry */
    tbl_rawset(S, t, k, v);
    return;
  }
  uint32_t slot = (freep != UINT32_MAX) ? freep : p;
  t->hpart[slot].key = k;
  t->hpart[slot].val = v;
  t->hused++;
  a_gc_barrier(S, &t->hdr, k);
  a_gc_barrier(S, &t->hdr, v);
}

/* #t for LEN: array prefix + live hash entries. */
static uint32_t tbl_count(GCTable *t) {
  uint32_t n = t->ause;
  for (uint32_t i = 0; i < t->hsize; i++) {
    Value k = t->hpart[i].key;
    if (!is_nil(k) && k != V_TOMB) n++;
  }
  return n;
}

/* Metatable of a value (only tables carry metatables in wave 1). */
static GCTable *get_meta(Value obj) {
  if (!is_tblv(obj)) return NULL;
  GCTable *t = (GCTable *)V_UNPTR(obj);
  if (!(t->hdr.flags & F_TBL_META)) return NULL;
  return t->meta;
}

/* ================================================================== */
/* 6. Metamethod engine + protected call helpers                       */
/* ================================================================== */

/* pending C-call context for yield delivery (see header note) */
enum { YK_NONE = 0, YK_INLINE, YK_FRAME, YK_META };
static struct CYCtx {
  uint8_t  kind;
  GCCoro  *co;
  uint32_t dst, want;
} cyctx;

static Value yieldbuf[A_MAXARGS];    /* static yield buffer (documented) */
static uint32_t yieldn;

/* Pending yield call site, one per yielded coroutine: a_yield records
 * where the suspended C call's results must go when the coroutine is
 * resumed (a_resume delivers the resumer's rets[0..*nret) there — the
 * frozen a_resume signature has no separate input channel, so rets is
 * in-mode for a yielding coro and out-mode otherwise; documented). */
typedef struct Pend { GCCoro *co; uint8_t kind; uint32_t dst, want; } Pend;
static Pend *pend;
static uint32_t pendn, pendcap;

static void pend_set(a_State *S, GCCoro *co, uint8_t kind,
                     uint32_t dst, uint32_t want) {
  for (uint32_t j = 0; j < pendn; j++)
    if (pend[j].co == co) {           /* overwrite (same coro yields again) */
      pend[j].kind = kind; pend[j].dst = dst; pend[j].want = want;
      return;
    }
  if (pendn == pendcap) {
    pendcap = pendcap ? pendcap * 2u : 16u;
    pend = a_partgrow(S, pend, (size_t)(pendcap / 2u) * sizeof(Pend),
                      (size_t)pendcap * sizeof(Pend));
  }
  pend[pendn].co = co; pend[pendn].kind = kind;
  pend[pendn].dst = dst; pend[pendn].want = want;
  pendn++;
}

static Pend *pend_get(GCCoro *co) {
  for (uint32_t j = 0; j < pendn; j++)
    if (pend[j].co == co) return &pend[j];
  return NULL;
}

static void pend_del(GCCoro *co) {
  for (uint32_t j = 0; j < pendn; j++)
    if (pend[j].co == co) {
      pend[j] = pend[--pendn];
      return;
    }
}

static void a_exec(a_State *S, GCCoro *co, uint32_t entry);
static void frame_pushlua_at(a_State *S, GCCoro *co, GCClosure *cl,
                             uint32_t nargs, uint32_t fbase);
static void frame_pop(a_State *S, GCCoro *co);
static void deliver_core(a_State *S, GCCoro *co, uint32_t dst,
                         uint32_t want, uint32_t nres, bool from_stack,
                         const Value *srcp, uint32_t srcidx);

/* Call C function f with args[0..n-1] in the cframe, 1 result.
 * Result is read from cframe[0]; returns V_NIL for 0 results. */
static Value ccall1(a_State *S, Value fnv, const Value *args, uint32_t n) {
  if (n > A_MAXARGS) a_error(S, "too many arguments");
  GCClosure *cl = (GCClosure *)V_UNPTR(fnv);
  for (uint32_t i = 0; i < n; i++) S->cframe[i] = args[i];
  S->ctop = (uint16_t)n;
  struct CYCtx save = cyctx;
  cyctx.kind = YK_META; cyctx.co = S->curr;   /* yields here are an error */
  int r = clo_cfn(cl)(S);
  cyctx = save;
  return r > 0 ? S->cframe[0] : V_NIL;
}

/* Call mm (function value) with args[0..n-1]; 1 result; returns it.
 * *res pointers passed by callers must never point into a coroutine
 * stack: the nested a_exec may realloc it. This function returns by
 * value and callers store to a refreshed stack pointer. */
static Value mmcall(a_State *S, Value mm, const Value *args, uint32_t n) {
  if (!is_clov(mm))
    a_error(S, "attempt to call a %s value", typename_(mm));
  GCCoro *co = S->curr;
  GCClosure *cl = (GCClosure *)V_UNPTR(mm);
  if (cl->proto == NULL)                       /* C metamethod */
    return ccall1(S, mm, args, n);
  uint32_t base = co->top;                     /* above everything live */
  stk_grow(S, co, base + 1u + n + cl->proto->maxstack);
  Value *st = co->stack;
  st[base] = mm;
  for (uint32_t i = 0; i < n; i++) st[base + 1u + i] = args[i];
  frame_pushlua_at(S, co, cl, n, base + 1u);   /* pads fixed params */
  co->frame[co->frames - 1].retreg = (base << 16) | 1u;  /* dst, want 1 */
  a_exec(S, co, co->frames);                   /* nested: run to return */
  return co->stack[base];
}

/* bool a_trymeta — contract in astate.h: look up __<event> on obj's
 * metatable; if found call it with (a, b) and store 1 result in *res.
 * *res must not point into a coroutine stack (may realloc; internal
 * callers use a local Value and store afterwards). */
bool a_trymeta(a_State *S, Value obj, const char *event,
               Value a, Value b, Value *res) {
  GCTable *mt = get_meta(obj);
  if (mt == NULL) return false;
  Value mm = tbl_rawget(mt, event_key(S, event));
  if (is_nil(mm)) return false;
  Value args[2] = { a, b };
  *res = mmcall(S, mm, args, 2);
  return true;
}

/* finishget: t[k] with __index walking (depth limit, Lua messages). */
static void finishget(a_State *S, GCCoro *co, Value t, Value k,
                      uint32_t dstidx) {
  for (uint32_t depth = 0; depth < MAXCHAIN; depth++) {
    if (!is_tblv(t))
      a_error(S, "attempt to index a %s value", typename_(t));
    GCTable *tb = (GCTable *)V_UNPTR(t);
    Value v = tbl_rawget(tb, k);
    if (!is_nil(v)) { co->stack[dstidx] = v; return; }
    GCTable *mt = get_meta(t);
    if (mt == NULL) { co->stack[dstidx] = V_NIL; return; }
    Value h = tbl_rawget(mt, ev_key(S, EV_INDEX));
    if (is_nil(h)) { co->stack[dstidx] = V_NIL; return; }
    if (is_tblv(h)) { t = h; continue; }
    if (is_clov(h)) {
      Value args[2] = { t, k };
      co->stack[dstidx] = mmcall(S, h, args, 2);
      return;
    }
    a_error(S, "attempt to index a %s value", typename_(t));
  }
  a_error(S, "'__index' chain too long; possible loop");
}

/* finishset: t[k]=v with __newindex walking. */
static void finishset(a_State *S, Value t, Value k, Value v) {
  for (uint32_t depth = 0; depth < MAXCHAIN; depth++) {
    if (!is_tblv(t))
      a_error(S, "attempt to index a %s value", typename_(t));
    GCTable *tb = (GCTable *)V_UNPTR(t);
    if (!is_nil(tbl_rawget(tb, k))) {         /* live slot: raw write */
      tbl_rawset(S, tb, k, v);
      return;
    }
    GCTable *mt = get_meta(t);
    if (mt == NULL) { tbl_rawset(S, tb, k, v); return; }
    Value h = tbl_rawget(mt, ev_key(S, EV_NEWINDEX));
    if (is_nil(h)) { tbl_rawset(S, tb, k, v); return; }
    if (is_tblv(h)) { t = h; continue; }
    if (is_clov(h)) {
      Value args[3] = { t, k, v };
      Value dummy;                             /* result discarded */
      dummy = mmcall(S, h, args, 3);
      (void)dummy;
      return;
    }
    a_error(S, "attempt to index a %s value", typename_(t));
  }
  a_error(S, "'__newindex' chain too long; possible loop");
}

/* --- comparisons (meta fallbacks are aexec's job; a_eq owns __eq) --- */
static bool v_lt(a_State *S, Value a, Value b) {
  if ((is_num(a) && is_num(b)) || (is_strv(a) && is_strv(b)))
    return a_cmp(a, b) < 0;
  Value r = V_NIL;
  if (a_trymeta(S, a, "__lt", a, b, &r)) return is_truthy(r);
  if (a_trymeta(S, b, "__lt", a, b, &r)) return is_truthy(r);
  a_error(S, "attempt to compare %s with %s", typename_(a), typename_(b));
  return false;
}

static bool v_le(a_State *S, Value a, Value b) {
  if ((is_num(a) && is_num(b)) || (is_strv(a) && is_strv(b)))
    return a_cmp(a, b) <= 0;
  Value r = V_NIL;
  if (a_trymeta(S, a, "__le", a, b, &r)) return is_truthy(r);
  if (a_trymeta(S, b, "__le", a, b, &r)) return is_truthy(r);
  /* Lua 5.4 fallback: a <= b  <=>  not (b < a) */
  if (a_trymeta(S, b, "__lt", b, a, &r)) return !is_truthy(r);
  if (a_trymeta(S, a, "__lt", b, a, &r)) return !is_truthy(r);
  a_error(S, "attempt to compare %s with %s", typename_(a), typename_(b));
  return false;
}

/* ================================================================== */
/* 7. Result delivery + frame push/pop                                */
/* ================================================================== */

/* Deliver nres results from src (cframe/yieldbuf — stable) or from
 * stack slot srcidx (from_stack), to dst.. with want semantics; fixes
 * the caller frame's floating top. Runs before/independent of pops. */
static void deliver_core(a_State *S, GCCoro *co, uint32_t dst,
                         uint32_t want, uint32_t nres, bool from_stack,
                         const Value *srcp, uint32_t srcidx) {
  uint32_t all = (want == WANT_ALL);
  uint32_t n = all ? nres : (nres < want ? nres : want);
  uint32_t padto = all ? nres : want;
  stk_grow(S, co, dst + padto);
  Value *st = co->stack;
  const Value *src = from_stack ? st + srcidx : srcp;
  for (uint32_t i = 0; i < n; i++) st[dst + i] = src[i];
  for (uint32_t i = n; i < padto; i++) st[dst + i] = V_NIL;
  a_barrierpart(S, &co->hdr, st + dst, padto);
  if (co->frames > 0) {
    Frame *cf = &co->frame[co->frames - 1];
    if (all) {
      /* want-all: the floating top IS the last result slot + 1 (Lua's
       * L->top = res + nres), even when below maxstack */
      cf->top = (uint16_t)(dst + nres - cf->fbase);
      if (dst + nres > co->top) co->top = dst + nres;   /* high-water */
    } else if (cf->clo != NULL && cf->clo->proto != NULL) {
      cf->top = cf->clo->proto->maxstack;               /* normal reset */
    }
  } else {
    co->top = dst + nres;         /* coroutine finished: results at 0.. */
  }
}

/* Pop the top frame: close its open upvalues, drop its vararg record. */
static void frame_pop(a_State *S, GCCoro *co) {
  Frame *fr = &co->frame[co->frames - 1];
  upvals_close(S, co, fr->fbase);
  vtab_pop_to(co->frames - 1u);
  co->frames--;
  co->base = co->frames > 0 ? co->frame[co->frames - 1].fbase : 0;
}

/* Return from the top frame: results are at stack[fbase+src..]. */
static void frame_return(a_State *S, GCCoro *co, uint32_t src,
                         uint32_t nres) {
  Frame *fr = &co->frame[co->frames - 1];
  uint32_t dst = fr->retreg >> 16;
  uint32_t want = fr->retreg & RETWANT;
  frame_pop(S, co);
  deliver_core(S, co, dst, want, nres, true, NULL, src);
}

/* Push a Lua frame whose R[0] is at absolute index fbase; the nargs
 * arguments are already at [fbase, fbase+nargs); missing fixed params
 * are nil-padded (both vararg and fixed-arity functions, like Lua). */
static void frame_pushlua_at(a_State *S, GCCoro *co, GCClosure *cl,
                             uint32_t nargs, uint32_t fbase) {
  GCProto *p = cl->proto;
  frames_reserve(S, co);
  stk_grow(S, co, fbase + p->maxstack);
  Frame *fr = &co->frame[co->frames++];
  fr->pc = 0;
  fr->clo = cl;
  fr->fbase = fbase;
  fr->top = p->maxstack;
  fr->retreg = (0u << 16) | WANT_ALL;   /* entry default; caller fixes */
  fr->nargs = (uint16_t)nargs;
  fr->cf = NULL;
  fr->pad = 0;
  for (uint32_t i = nargs; i < p->nfixargs; i++)
    co->stack[fbase + i] = V_NIL;
  co->base = (uint16_t)fbase;
  if (co->top < fbase + p->maxstack)   /* GC high-water */
    co->top = (uint16_t)(fbase + p->maxstack);
  a_barrierptr(S, &co->hdr, &cl->hdr);
}

/* Public (astate.h): args are the topmost live slots; the frame's R[0]
 * starts at the current co->top. */
void a_frame_pushlua(a_State *S, GCCoro *co, GCClosure *cl,
                     uint16_t nargs) {
  frame_pushlua_at(S, co, cl, nargs, co->top);
}

/* Execute the top frame's C function (entry frames; results delivered
 * through its retreg, frame popped). */
static void exec_cframe(a_State *S, GCCoro *co, Frame *fr) {
  uint32_t n = fr->nargs;
  if (n > A_MAXARGS) a_error(S, "too many arguments");
  for (uint32_t i = 0; i < n; i++) S->cframe[i] = co->stack[fr->fbase + i];
  S->ctop = (uint16_t)n;
  struct CYCtx save = cyctx;
  cyctx.kind = YK_FRAME; cyctx.co = co; cyctx.dst = 0; cyctx.want = 0;
  int r = fr->cf(S);
  cyctx = save;
  uint32_t nres = r > 0 ? (uint32_t)r : 0;
  /* deliver through retreg and pop */
  Frame *f2 = &co->frame[co->frames - 1];
  uint32_t dst = f2->retreg >> 16, want = f2->retreg & RETWANT;
  frame_pop(S, co);
  deliver_core(S, co, dst, want, nres, false, S->cframe, 0);
}

/* docall: call stack[ra] with args at stack[ra+1..ra+nargs]; want is
 * C-1 or WANT_ALL. Returns true if a Lua frame was pushed (caller must
 * reload the frame); false if a C function completed inline (stack
 * may still have been reallocated — caller must refresh its pointer). */
static bool docall(a_State *S, GCCoro *co, uint32_t ra, uint32_t nargs,
                   uint32_t want) {
  Value f = co->stack[ra];
  for (uint32_t depth = 0; ; depth++) {
    if (depth >= MAXCHAIN)
      a_error(S, "'__call' chain too long; possible loop");
    if (is_clov(f)) {
      GCClosure *cl = (GCClosure *)V_UNPTR(f);
      if (cl->proto != NULL) {                 /* Lua closure */
        frame_pushlua_at(S, co, cl, nargs, ra + 1u);
        co->frame[co->frames - 1].retreg = (ra << 16) | want;
        return true;
      }
      /* C function: cframe convention */
      if (nargs > A_MAXARGS) a_error(S, "too many arguments");
      for (uint32_t i = 0; i < nargs; i++)
        S->cframe[i] = co->stack[ra + 1u + i];
      S->ctop = (uint16_t)nargs;
      struct CYCtx save = cyctx;
      cyctx.kind = YK_INLINE; cyctx.co = co; cyctx.dst = ra; cyctx.want = want;
      int r = clo_cfn(cl)(S);
      cyctx = save;
      uint32_t nres = r > 0 ? (uint32_t)r : 0;
      deliver_core(S, co, ra, want, nres, false, S->cframe, 0);
      return false;
    }
    /* not callable: __call metamethod, obj becomes the first argument */
    GCTable *mt = get_meta(f);
    Value mm = V_NIL;
    if (mt != NULL) mm = tbl_rawget(mt, ev_key(S, EV_CALL));
    if (is_nil(mm))
      a_error(S, "attempt to call a %s value", typename_(f));
    stk_grow(S, co, ra + nargs + 2u);
    Value *st = co->stack;
    for (uint32_t i = nargs + 1u; i-- > 1u; )   /* shift args up one */
      st[ra + 1u + i] = st[ra + i];
    st[ra + 1u] = f;
    nargs++;
    f = mm;
  }
}

/* ================================================================== */
/* 8. Public: C-closure helpers                                        */
/* ================================================================== */

Value a_cclo_new(a_State *S, Cfn f) {
  GCClosure *cl = (GCClosure *)a_alloc(S, (uint32_t)sizeof(GCClosure),
                                       OT_CLO);
  cl->proto = NULL;
  cl->nup = 0;
  cl->pad = 0;
  cl->fn = V_PTR(TAG_CLO, f);   /* boxed Cfn; never GC-marked (header) */
  return V_PTR(TAG_CLO, cl);
}

Cfn a_cclo_fnv(Value v) {
  GCClosure *cl = (GCClosure *)V_UNPTR(v);
  return clo_cfn(cl);
}

/* ================================================================== */
/* 9. The dispatch loop                                                */
/* ================================================================== */

/* B operand: PLAIN REGISTER. aopcodes.h's Rk-in-B (bit 8 of the B field
 * = word bit 17) collides with A's bit 0 in this encoding, so the VM
 * reads B as a register everywhere and constants go through the *K
 * opcodes (contract problem, documented in the report). C is a true
 * 9-bit Rk field (its k bit is word bit 8, free). */
#define R(x)    st[base + (uint32_t)(x)]
#define RKB     (st[base + (uint32_t)B_GET(i)])
#define RKCV    (RKC_ISK(kCfld(i)) ? k[RKC_IDX(kCfld(i))] \
                                   : st[base + (uint32_t)RKC_IDX(kCfld(i))])

#if ACSLUA_COMPUTED_GOTO
#define VM_CASE(op) L_##op:
#define VM_DEFAULT  L_vm_bad:
#define NEXT       continue
#else
#define VM_CASE(op) case op:
#define VM_DEFAULT  default:
#define NEXT       continue
#endif

/* Run the coroutine's frames until frames < entry (nested metamethod
 * call completes) or frames == 0 (coroutine done). A yield longjmps out
 * without returning here. */
static void a_exec(a_State *S, GCCoro *co, uint32_t entry) {
reload:
  if (co->frames == 0) { co->status = CORO_DONE; return; }
  if (co->frames < entry) return;
  {
    Frame *fr = &co->frame[co->frames - 1];
    if (fr->cf != NULL) {                /* C frame on top (entry call) */
      exec_cframe(S, co, fr);
      goto reload;
    }
    GCClosure *cl = fr->clo;
    GCProto *pr = cl->proto;
    Instruction *code = proto_code(pr);
    Value *k = proto_consts(pr);
    Value *st = co->stack;
    uint32_t base = fr->fbase;

#if ACSLUA_COMPUTED_GOTO
#define HD(op) &&L_##op
    static const void *const disp[OP__COUNT + 1] = {
      HD(OP_MOVE), HD(OP_LOADK), HD(OP_LOADI), HD(OP_LOADF),
      HD(OP_LOADNIL), HD(OP_LOADTRUE), HD(OP_LOADFALSE), HD(OP_GETUPVAL),
      HD(OP_SETUPVAL), HD(OP_GETTABUP), HD(OP_GETTABLE), HD(OP_GETI),
      HD(OP_GETFIELD), HD(OP_SETTABUP), HD(OP_SETTABLE), HD(OP_SETI),
      HD(OP_SETFIELD), HD(OP_NEWTABLE), HD(OP_SELF), HD(OP_ADDI),
      HD(OP_ADDK), HD(OP_SUBK), HD(OP_MULK), HD(OP_MODK), HD(OP_POWK),
      HD(OP_DIVK), HD(OP_IDIVK), HD(OP_BANDK), HD(OP_BORK), HD(OP_BXORK),
      HD(OP_SHRI), HD(OP_SHLI), HD(OP_ADD), HD(OP_SUB), HD(OP_MUL),
      HD(OP_MOD), HD(OP_POW), HD(OP_DIV), HD(OP_IDIV), HD(OP_BAND),
      HD(OP_BOR), HD(OP_BXOR), HD(OP_SHL), HD(OP_SHR), HD(OP_MMBIN),
      HD(OP_MMBINI), HD(OP_MMBINK), HD(OP_UNM), HD(OP_BNOT), HD(OP_NOT),
      HD(OP_LEN), HD(OP_EQ), HD(OP_LT), HD(OP_LE), HD(OP_CONCAT),
      HD(OP_JMP), HD(OP_TEST), HD(OP_TESTSET), HD(OP_CALL),
      HD(OP_TAILCALL), HD(OP_RETURN), HD(OP_RETURN0), HD(OP_RETURN1),
      HD(OP_FORLOOP), HD(OP_FORPREP), HD(OP_TFORCALL), HD(OP_TFORPREP),
      HD(OP_TFORLOOP), HD(OP_SETLIST), HD(OP_CLOSURE), HD(OP_VARARG),
      HD(OP_VARARGPREP), HD(OP_EXTRAARG), HD(OP_JUMPX), HD(OP_LOADKX),
      &&L_vm_bad
    };
#undef HD
#endif

    for (;;) {
      Instruction i = code[fr->pc++];
#if ACSLUA_COMPUTED_GOTO
      { unsigned op_ = OP_GET(i);
        goto *disp[op_ < OP__COUNT ? op_ : OP__COUNT]; }
#else
      switch (OP_GET(i)) {
#endif

      VM_CASE(OP_MOVE)
        R(A_GET(i)) = R(B_GET(i));
      NEXT;

      VM_CASE(OP_LOADK)                    /* Bx = const index */
        R(A_GET(i)) = k[Bx_GET(i)];
      NEXT;

      VM_CASE(OP_LOADI)                    /* sBx = int32 literal */
        R(A_GET(i)) = V_INT(sBx_get(i));
      NEXT;

      VM_CASE(OP_LOADF)                    /* sBx = const index of a float
                                             * Value (documented at header) */
        R(A_GET(i)) = k[Bx_GET(i)];
      NEXT;

      VM_CASE(OP_LOADNIL) {                /* R[A..A+B-1] = nil */
        uint32_t A = A_GET(i), n = B_GET(i);
        for (uint32_t j = 0; j < n; j++) R(A + j) = V_NIL;
      } NEXT;

      VM_CASE(OP_LOADTRUE)  R(A_GET(i)) = V_TRUE;  NEXT;
      VM_CASE(OP_LOADFALSE) R(A_GET(i)) = V_FALSE; NEXT;

      VM_CASE(OP_GETUPVAL)
        R(A_GET(i)) = upv_read(cl, (uint8_t)B_GET(i), st);
      NEXT;

      VM_CASE(OP_SETUPVAL)                 /* UpValue[B] := R[A] */
        upv_write(S, co, cl, (uint8_t)B_GET(i), R(A_GET(i)));
      NEXT;

      VM_CASE(OP_GETTABUP) {               /* R[A] := Upval[B][K[C]] */
        uint32_t A = A_GET(i);
        Value t = upv_read(cl, (uint8_t)B_GET(i), st);
        Value key = k[C_GET(i)];
        bool hit = false;
        if (is_tblv(t)) {
          Value v = tbl_rawget((GCTable *)V_UNPTR(t), key);
          if (!is_nil(v)) { st[base + A] = v; hit = true; }
        }
        if (!hit) { finishget(S, co, t, key, base + A); goto reload; }
      } NEXT;

      VM_CASE(OP_GETTABLE) {               /* R[A] := R[B][R[C]] */
        uint32_t A = A_GET(i);
        Value t = R(B_GET(i));
        Value key = R(C_GET(i));
        bool hit = false;
        if (is_tblv(t)) {
          Value v = tbl_rawget((GCTable *)V_UNPTR(t), key);
          if (!is_nil(v)) { st[base + A] = v; hit = true; }
        }
        if (!hit) { finishget(S, co, t, key, base + A); goto reload; }
      } NEXT;

      VM_CASE(OP_GETI) {                   /* R[A] := R[B][C:int] */
        uint32_t A = A_GET(i);
        Value t = R(B_GET(i));
        Value key = V_INT((int32_t)C_GET(i));
        bool hit = false;
        if (is_tblv(t)) {
          Value v = tbl_rawget((GCTable *)V_UNPTR(t), key);
          if (!is_nil(v)) { st[base + A] = v; hit = true; }
        }
        if (!hit) { finishget(S, co, t, key, base + A); goto reload; }
      } NEXT;

      VM_CASE(OP_GETFIELD) {               /* R[A] := R[B][K[C]] */
        uint32_t A = A_GET(i);
        Value t = R(B_GET(i));
        Value key = k[C_GET(i)];
        bool hit = false;
        if (is_tblv(t)) {
          Value v = tbl_rawget((GCTable *)V_UNPTR(t), key);
          if (!is_nil(v)) { st[base + A] = v; hit = true; }
        }
        if (!hit) { finishget(S, co, t, key, base + A); goto reload; }
      } NEXT;

      VM_CASE(OP_SETTABUP) {               /* Upval[A][K[B]] := RKC(C) */
        Value t = upv_read(cl, (uint8_t)A_GET(i), st);
        Value key = k[B_GET(i)];
        Value v = RKCV;
        if (is_tblv(t)) {
          GCTable *tb = (GCTable *)V_UNPTR(t);
          if (!is_nil(tbl_rawget(tb, key))) { tbl_rawset(S, tb, key, v); NEXT; }
        }
        finishset(S, t, key, v);
      } goto reload;

      VM_CASE(OP_SETTABLE) {               /* R[A][R[B]] := R[C] */
        Value t = R(A_GET(i));
        Value key = R(B_GET(i));
        Value v = R(C_GET(i));
        if (is_tblv(t)) {
          GCTable *tb = (GCTable *)V_UNPTR(t);
          if (!is_nil(tbl_rawget(tb, key))) { tbl_rawset(S, tb, key, v); NEXT; }
        }
        finishset(S, t, key, v);
      } goto reload;

      VM_CASE(OP_SETI) {                   /* R[A][B:int] := R[C] */
        Value t = R(A_GET(i));
        Value key = V_INT((int32_t)B_GET(i));
        Value v = R(C_GET(i));
        if (is_tblv(t)) {
          GCTable *tb = (GCTable *)V_UNPTR(t);
          if (!is_nil(tbl_rawget(tb, key))) { tbl_rawset(S, tb, key, v); NEXT; }
        }
        finishset(S, t, key, v);
      } goto reload;

      VM_CASE(OP_SETFIELD) {               /* R[A][K[C]] := R[B] */
        Value t = R(A_GET(i));
        Value key = k[C_GET(i)];
        Value v = R(B_GET(i));
        if (is_tblv(t)) {
          GCTable *tb = (GCTable *)V_UNPTR(t);
          if (!is_nil(tbl_rawget(tb, key))) { tbl_rawset(S, tb, key, v); NEXT; }
        }
        finishset(S, t, key, v);
      } goto reload;

      VM_CASE(OP_NEWTABLE) {               /* Bx: array|hash<<8 hints */
        uint32_t Bx = Bx_GET(i);
        uint32_t ah = Bx & 0xFFu;
        uint32_t hh = (Bx >> 8) & 0x1FFu;
        GCTable *t = (GCTable *)a_alloc(S, (uint32_t)sizeof(GCTable),
                                        OT_TBL);
        t->asize = 0; t->hsize = 0; t->ause = 0; t->pad = 0;
        t->hused = 0; t->flags = 0; t->linet = 0; t->pad2 = 0;
        t->apart = NULL; t->hpart = NULL; t->meta = NULL;
        if (ah > 0) {
          t->apart = a_partnew(S, (size_t)ah * sizeof(Value));
          for (uint32_t j = 0; j < ah; j++) t->apart[j] = V_NIL;
          t->asize = (uint16_t)ah;
        }
        uint32_t hs = A_TBLH0;
        while (hs < hh) hs <<= 1;
        t->hpart = a_partnew(S, (size_t)hs * sizeof(HashSlot));
        for (uint32_t j = 0; j < hs; j++) {
          t->hpart[j].key = V_NIL; t->hpart[j].val = V_NIL;
        }
        t->hsize = (uint16_t)hs;
        Value tv = V_PTR(TAG_TBL, t);
        R(A_GET(i)) = tv;
        a_gc_barrier(S, &co->hdr, tv);
      } NEXT;

      VM_CASE(OP_SELF) {                   /* R[A+1]:=R[B]; R[A]:=R[B][K[C]] */
        uint32_t A = A_GET(i), B = B_GET(i);
        st[base + A + 1u] = st[base + B];
        Value t = st[base + B];
        Value key = k[C_GET(i)];
        bool hit = false;
        if (is_tblv(t)) {
          Value v = tbl_rawget((GCTable *)V_UNPTR(t), key);
          if (!is_nil(v)) { st[base + A] = v; hit = true; }
        }
        if (!hit) { finishget(S, co, t, key, base + A); goto reload; }
      } NEXT;

      /* --- arithmetic: success skips the following MMBIN* ------------- */

      VM_CASE(OP_ADDI) {                   /* R[A] := R[B] + sC */
        Value x = R(B_GET(i));
        if (is_num(x)) {
          R(A_GET(i)) = a_add(S, x, V_INT((int8_t)C_GET(i)));
          fr->pc++;
        }
      } NEXT;

      VM_CASE(OP_SHRI) {                   /* R[A] := R[B] >> sC */
        Value x = R(B_GET(i));
        if (is_num(x)) {
          R(A_GET(i)) = a_bshr(S, x, V_INT((int8_t)C_GET(i)));
          fr->pc++;
        }
      } NEXT;

      VM_CASE(OP_SHLI) {                   /* R[A] := sC << R[B] (flipped) */
        Value x = R(B_GET(i));
        if (is_num(x)) {
          R(A_GET(i)) = a_bshl(S, V_INT((int8_t)C_GET(i)), x);
          fr->pc++;
        }
      } NEXT;

      VM_CASE(OP_ADDK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_add(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_SUBK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_sub(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_MULK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_mul(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_MODK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_mod(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_POWK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_pow(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_DIVK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_div(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_IDIVK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_idiv(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_BANDK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_band(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_BORK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_bor(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_BXORK) { Value x = R(B_GET(i)), y = k[C_GET(i)];
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_bxor(S, x, y); fr->pc++; }
      } NEXT;

      VM_CASE(OP_ADD) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_add(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_SUB) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_sub(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_MUL) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_mul(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_MOD) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_mod(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_POW) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_pow(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_DIV) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_div(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_IDIV) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_idiv(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_BAND) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_band(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_BOR) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_bor(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_BXOR) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_bxor(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_SHL) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_bshl(S, x, y); fr->pc++; }
      } NEXT;
      VM_CASE(OP_SHR) { Value x = RKB, y = RKCV;
        if (is_num(x) && is_num(y)) { R(A_GET(i)) = a_bshr(S, x, y); fr->pc++; }
      } NEXT;

      VM_CASE(OP_MMBIN) {                  /* mm C over R[A], R[B] */
        unsigned ev = C_GET(i);
        if (ev > EV_SHR) a_error(S, "bad metamethod event");
        Value x = R(A_GET(i)), y = R(B_GET(i));
        Instruction pi = code[fr->pc - 2u];   /* the failed arith */
        uint32_t dst = base + A_GET(pi);
        Value r = V_NIL;
        if (!a_trymeta(S, x, evname[ev], x, y, &r) &&
            !a_trymeta(S, y, evname[ev], x, y, &r)) {
          Value bad = is_num(x) ? y : x;
          a_error(S, evbitwise[ev]
                    ? "attempt to perform bitwise operation on a %s value"
                    : "attempt to perform arithmetic on a %s value",
                  typename_(bad));
        }
        co->stack[dst] = r;
        a_gc_barrier(S, &co->hdr, r);
      } goto reload;

      VM_CASE(OP_MMBINI) {                 /* mm C over R[A], sB (k=flip) */
        unsigned ev = C_GET(i);
        if (ev > EV_SHR) a_error(S, "bad metamethod event");
        Value x = R(A_GET(i)), y = V_INT((int8_t)B_GET(i));
        if (kbit(i)) { Value tmp = x; x = y; y = tmp; }
        Instruction pi = code[fr->pc - 2u];
        uint32_t dst = base + A_GET(pi);
        Value r = V_NIL;
        if (!a_trymeta(S, x, evname[ev], x, y, &r) &&
            !a_trymeta(S, y, evname[ev], x, y, &r)) {
          Value bad = is_num(x) ? y : x;
          a_error(S, evbitwise[ev]
                    ? "attempt to perform bitwise operation on a %s value"
                    : "attempt to perform arithmetic on a %s value",
                  typename_(bad));
        }
        co->stack[dst] = r;
        a_gc_barrier(S, &co->hdr, r);
      } goto reload;

      VM_CASE(OP_MMBINK) {                 /* mm C over R[A], K[B] (k=flip) */
        unsigned ev = C_GET(i);
        if (ev > EV_SHR) a_error(S, "bad metamethod event");
        Value x = R(A_GET(i)), y = k[B_GET(i)];
        if (kbit(i)) { Value tmp = x; x = y; y = tmp; }
        Instruction pi = code[fr->pc - 2u];
        uint32_t dst = base + A_GET(pi);
        Value r = V_NIL;
        if (!a_trymeta(S, x, evname[ev], x, y, &r) &&
            !a_trymeta(S, y, evname[ev], x, y, &r)) {
          Value bad = is_num(x) ? y : x;
          a_error(S, evbitwise[ev]
                    ? "attempt to perform bitwise operation on a %s value"
                    : "attempt to perform arithmetic on a %s value",
                  typename_(bad));
        }
        co->stack[dst] = r;
        a_gc_barrier(S, &co->hdr, r);
      } goto reload;

      VM_CASE(OP_UNM) {
        uint32_t A = A_GET(i);
        Value b = R(B_GET(i));
        if (is_num(b)) { R(A) = a_unm(S, b); NEXT; }
        Value r = V_NIL;
        if (a_trymeta(S, b, "__unm", b, b, &r)) {
          co->stack[base + A] = r;
          goto reload;
        }
        a_error(S, "attempt to perform arithmetic on a %s value",
                typename_(b));
      } NEXT;

      VM_CASE(OP_BNOT) {
        uint32_t A = A_GET(i);
        Value b = R(B_GET(i));
        if (is_int(b)) { R(A) = a_bnot(S, b); NEXT; }
        Value r = V_NIL;
        if (a_trymeta(S, b, "__bnot", b, b, &r)) {
          co->stack[base + A] = r;
          goto reload;
        }
        a_error(S, "attempt to perform bitwise operation on a %s value",
                typename_(b));
      } NEXT;

      VM_CASE(OP_NOT)
        R(A_GET(i)) = is_truthy(R(B_GET(i))) ? V_FALSE : V_TRUE;
      NEXT;

      VM_CASE(OP_LEN) {
        uint32_t A = A_GET(i);
        Value b = R(B_GET(i));
        if (is_strv(b)) {
          R(A) = V_INT((int32_t)((GCString *)V_UNPTR(b))->len);
          NEXT;
        }
        if (is_tblv(b)) {
          GCTable *t = (GCTable *)V_UNPTR(b);
          GCTable *mt = get_meta(b);
          if (mt != NULL && !is_nil(tbl_rawget(mt, ev_key(S, EV_LEN)))) {
            Value r = V_NIL;
            if (a_trymeta(S, b, "__len", b, V_NIL, &r)) {
              co->stack[base + A] = r;
              goto reload;
            }
          }
          R(A) = V_INT((int32_t)tbl_count(t));
          NEXT;
        }
        a_error(S, "attempt to get length of a %s value", typename_(b));
      } NEXT;

      VM_CASE(OP_EQ) {                     /* (R[A]==R[B]) ~= k : skip jump */
        bool cond = a_eq(S, R(A_GET(i)), R(B_GET(i)));
        fr = &co->frame[co->frames - 1];   /* a_eq may nest via __eq */
        if ((cond ? 1u : 0u) != kbit(i)) fr->pc++;
      } NEXT;

      VM_CASE(OP_LT) {
        bool cond = v_lt(S, R(A_GET(i)), R(B_GET(i)));
        fr = &co->frame[co->frames - 1];
        if ((cond ? 1u : 0u) != kbit(i)) fr->pc++;
      } NEXT;

      VM_CASE(OP_LE) {
        bool cond = v_le(S, R(A_GET(i)), R(B_GET(i)));
        fr = &co->frame[co->frames - 1];
        if ((cond ? 1u : 0u) != kbit(i)) fr->pc++;
      } NEXT;

      VM_CASE(OP_CONCAT) {                /* R[A] := R[B]....R[B+C-1] */
        uint32_t A = A_GET(i), B = B_GET(i), Cn = C_GET(i);
        uint64_t total = 0;
        for (uint32_t j = 0; j < Cn; j++) {
          Value v = a_tostr(S, st[base + B + j]);
          st = co->stack;                  /* a_tostr may run __tostring */
          if (!is_strv(v))
            a_error(S, "attempt to concatenate a %s value",
                    typename_(v));
          st[base + B + j] = v;            /* in-place: no re-conversion */
          total += ((GCString *)V_UNPTR(v))->len;
        }
        if (total > (uint64_t)A_STRMAX) a_error(S, "string length overflow");
        char *buf = a_partnew(S, (size_t)total + 1u);
        uint64_t off = 0;
        for (uint32_t j = 0; j < Cn; j++) {
          GCString *s = (GCString *)V_UNPTR(st[base + B + j]);
          memcpy(buf + off, str_data(s), s->len);
          off += s->len;
        }
        GCString *ns = a_intern(S, buf, (uint32_t)total);
        a_partfree(S, buf);                /* one buffer, freed (§56.3) */
        Value sv = V_PTR(TAG_STR, ns);
        st = co->stack;
        st[base + A] = sv;
        a_gc_barrier(S, &co->hdr, sv);
      } goto reload;

      VM_CASE(OP_JMP)                      /* pc += sBx */
        fr->pc = (uint32_t)((int32_t)fr->pc + sBx_get(i));
      NEXT;

      VM_CASE(OP_TEST)                     /* truthy(R[A]) ~= k : skip jump */
        if ((is_truthy(R(A_GET(i))) ? 1u : 0u) != kbit(i)) fr->pc++;
      NEXT;

      VM_CASE(OP_TESTSET)                  /* truthy(R[B])==k ? R[A]:=R[B] */
        if (is_truthy(R(B_GET(i))) == (kbit(i) != 0))
          R(A_GET(i)) = R(B_GET(i));
        else
          fr->pc++;
      NEXT;

      VM_CASE(OP_CALL) {                   /* R[A](R[A+1..A+B-1]) -> C-1 */
        uint32_t A = A_GET(i), B = B_GET(i), C = C_GET(i);
        uint32_t nargs = B ? B - 1u
                           : (uint32_t)fr->top - A - 1u;
        uint32_t want = C ? C - 1u : WANT_ALL;
        if (docall(S, co, base + A, nargs, want)) goto reload;
        st = co->stack;                    /* C fn done inline */
        fr = &co->frame[co->frames - 1];
      } NEXT;

      VM_CASE(OP_TAILCALL) {               /* return R[A](args) */
        uint32_t A = A_GET(i), B = B_GET(i);
        uint32_t nargs = B ? B - 1u
                           : (uint32_t)fr->top - A - 1u;
        uint32_t ra = base + A;
        Value f = st[ra];
        for (uint32_t d = 0; !is_clov(f); d++) {  /* __call chains */
          if (d >= MAXCHAIN)
            a_error(S, "attempt to call a %s value", typename_(f));
          GCTable *mt = get_meta(f);
          Value mm = (mt != NULL)
                      ? tbl_rawget(mt, ev_key(S, EV_CALL)) : V_NIL;
          if (is_nil(mm))
            a_error(S, "attempt to call a %s value", typename_(f));
          stk_grow(S, co, ra + nargs + 2u);
          st = co->stack;
          for (uint32_t j = nargs + 1u; j-- > 1u; )
            st[ra + 1u + j] = st[ra + j];
          st[ra + 1u] = f;
          nargs++;
          f = mm;
        }
        uint32_t dst = fr->retreg >> 16;
        uint32_t want = fr->retreg & RETWANT;
        uint32_t fb = fr->fbase;
        frame_pop(S, co);                   /* close upvalues first */
        Value *st2 = co->stack;
        st2[fb] = f;
        for (uint32_t j = 0; j < nargs; j++)
          st2[fb + 1u + j] = st2[ra + 1u + j];
        GCClosure *cl2 = (GCClosure *)V_UNPTR(f);
        if (cl2->proto != NULL) {           /* replace with Lua frame */
          frame_pushlua_at(S, co, cl2, nargs, fb + 1u);
          co->frame[co->frames - 1].retreg = (dst << 16) | want;
        } else {                            /* C fn: deliver directly */
          if (nargs > A_MAXARGS) a_error(S, "too many arguments");
          for (uint32_t j = 0; j < nargs; j++)
            S->cframe[j] = co->stack[fb + 1u + j];
          S->ctop = (uint16_t)nargs;
          struct CYCtx save = cyctx;
          cyctx.kind = YK_INLINE; cyctx.co = co;
          cyctx.dst = dst; cyctx.want = want;
          int r = clo_cfn(cl2)(S);
          cyctx = save;
          uint32_t nres = r > 0 ? (uint32_t)r : 0;
          deliver_core(S, co, dst, want, nres, false, S->cframe, 0);
        }
      } goto reload;

      VM_CASE(OP_RETURN) {                 /* return R[A..A+B-2] */
        uint32_t A = A_GET(i), B = B_GET(i);
        uint32_t nres = B ? B - 1u : (uint32_t)fr->top - A;
        frame_return(S, co, base + A, nres);
      } goto reload;

      VM_CASE(OP_RETURN0)
        frame_return(S, co, base, 0);
      goto reload;

      VM_CASE(OP_RETURN1)
        frame_return(S, co, base + A_GET(i), 1);
      goto reload;

      VM_CASE(OP_FORLOOP) {                /* see FORPREP layout */
        uint32_t A = A_GET(i);
        int32_t sbx = sBx_get(i);
        if (is_int(R(A + 1u))) {           /* integer loop */
          Value cv = R(A);
          double cnt = is_int(cv) ? (double)V_UNINT(cv) : V_UNFLT(cv);
          if (cnt > 0) {
            int32_t step = V_UNINT(R(A + 1u));
            int32_t idx = V_UNINT(R(A + 2u));
            (void)ckd_add(&idx, idx, step);   /* wrap-safe; not reached */
            if (cnt - 1.0 <= 2147483647.0)
              R(A) = V_INT((int32_t)(cnt - 1.0));
            else
              R(A) = V_FLT(cnt - 1.0);
            R(A + 2u) = V_INT(idx);
            R(A + 3u) = V_INT(idx);
            fr->pc = (uint32_t)((int32_t)fr->pc + sbx);
          }
        } else {                           /* float loop */
          double step = V_UNFLT(R(A + 1u));
          double limit = V_UNFLT(R(A));
          double idx = V_UNFLT(R(A + 2u)) + step;
          if (step > 0 ? idx <= limit : idx >= limit) {
            Value nv = fixnan(V_FLT(idx));
            R(A + 2u) = nv;
            R(A + 3u) = nv;
            fr->pc = (uint32_t)((int32_t)fr->pc + sbx);
          }
        }
      } NEXT;

      VM_CASE(OP_FORPREP) {                /* R[A]=init R[A+1]=limit
                                             * R[A+2]=step R[A+3]=visible */
        uint32_t A = A_GET(i);
        int32_t sbx = sBx_get(i);
        Value vi = R(A), vl = R(A + 1u), vs = R(A + 2u);
        if (is_int(vi) && is_int(vs)) {
          int32_t init = V_UNINT(vi), step = V_UNINT(vs);
          int32_t limit;
          if (step == 0) a_error(S, "'for' step is zero");
          if (is_int(vl)) limit = V_UNINT(vl);
          else if (is_flt(vl)) {
            double dl = V_UNFLT(vl);
            if (dl != dl) {                /* NaN limit: skip the loop */
              fr->pc = (uint32_t)((int32_t)fr->pc + sbx + 1);
              NEXT;
            }
            double t = (step > 0) ? floor(dl) : ceil(dl);
            if (t >= 2147483647.0) limit = INT32_MAX;
            else if (t <= -2147483648.0) limit = INT32_MIN;
            else limit = (int32_t)t;
          } else a_error(S, "'for' limit must be a number");
          if (step > 0 ? init > limit : init < limit) {
            fr->pc = (uint32_t)((int32_t)fr->pc + sbx + 1);
            NEXT;
          }
          uint32_t count;                  /* overflow-safe unsigned math */
          if (step > 0) {
            count = (uint32_t)limit - (uint32_t)init;
            if (step != 1) count /= (uint32_t)step;
          } else {
            count = (uint32_t)init - (uint32_t)limit;
            count /= (uint32_t)(-(step + 1)) + 1u;
          }
          if (count <= (uint32_t)INT32_MAX) R(A) = V_INT((int32_t)count);
          else R(A) = V_FLT((double)count);
          R(A + 1u) = V_INT(step);
          R(A + 2u) = V_INT(init);
          R(A + 3u) = V_INT(init);
        } else {
          if (!is_num(vl)) a_error(S, "'for' limit must be a number");
          if (!is_num(vs)) a_error(S, "'for' step must be a number");
          if (!is_num(vi))
            a_error(S, "'for' initial value must be a number");
          double limit = is_int(vl) ? (double)V_UNINT(vl) : V_UNFLT(vl);
          double step = is_int(vs) ? (double)V_UNINT(vs) : V_UNFLT(vs);
          double init = is_int(vi) ? (double)V_UNINT(vi) : V_UNFLT(vi);
          if (step == 0) a_error(S, "'for' step is zero");
          if (step > 0 ? init > limit : init < limit) {
            fr->pc = (uint32_t)((int32_t)fr->pc + sbx + 1);
          } else {
            R(A) = V_FLT(limit);
            R(A + 1u) = V_FLT(step);
            R(A + 2u) = V_FLT(init);
            R(A + 3u) = V_FLT(init);
          }
        }
      } NEXT;

      VM_CASE(OP_TFORCALL) {               /* R[A+3..] := R[A](R[A+1],R[A+2]) */
        uint32_t A = A_GET(i);
        uint32_t want = C_GET(i);
        st[base + A + 3u] = st[base + A];        /* function */
        st[base + A + 4u] = st[base + A + 1u];   /* state */
        st[base + A + 5u] = st[base + A + 2u];   /* control */
        if (docall(S, co, base + A + 3u, 2u, want)) goto reload;
        st = co->stack;
        fr = &co->frame[co->frames - 1];
      } NEXT;

      VM_CASE(OP_TFORPREP)                 /* pc += sBx -> loop-end TFORCALL
                                             * (first check calls iterator) */
        fr->pc = (uint32_t)((int32_t)fr->pc + sBx_get(i));
      NEXT;

      VM_CASE(OP_TFORLOOP) {               /* R[A+3] != nil ? loop */
        uint32_t A = A_GET(i);
        if (!is_nil(st[base + A + 3u])) {
          st[base + A + 2u] = st[base + A + 3u];
          fr->pc = (uint32_t)((int32_t)fr->pc + sBx_get(i));
        }
      } NEXT;

      VM_CASE(OP_SETLIST) {                /* t[A][base+i] := R[A+i] */
        uint32_t A = A_GET(i), B = B_GET(i);
        uint32_t n = B ? B : (uint32_t)fr->top - A - 1u;
        uint32_t blk = C_GET(i);
        if (((uint32_t)i >> 8) & 1u) {     /* k flag: EXTRAARG extends */
          blk += (Bx_GET(code[fr->pc]) & 0xFFFFu) << 8;
          fr->pc++;
        }
        uint32_t first = blk * 50u;
        if (first + n > 0x3FFFFFFFu) a_error(S, "table overflow");
        Value tv = R(A);
        if (!is_tblv(tv))
          a_error(S, "attempt to index a %s value", typename_(tv));
        GCTable *t = (GCTable *)V_UNPTR(tv);
        for (uint32_t j = 1; j <= n; j++)
          tbl_rawset(S, t, V_INT((int32_t)(first + j)), R(A + j));
        if (B == 0) fr->top = fr->clo->proto->maxstack;
      } NEXT;

      VM_CASE(OP_CLOSURE) {                /* R[A] := closure(subprotos[Bx]) */
        uint32_t A = A_GET(i);
        GCProto *sub = proto_subs(pr)[Bx_GET(i)];
        if (sub->nups > A_MAXUPV) a_error(S, "too many upvalues");
        GCClosure *nc = (GCClosure *)a_alloc(
            S,
            (uint32_t)(sizeof(GCClosure) + (size_t)sub->nups * sizeof(Value)),
            OT_CLO);
        nc->proto = sub;
        nc->nup = (uint8_t)sub->nups;
        nc->pad = 0;
        nc->fn = V_NIL;
        Value *tail = clo_upvals(nc);
        const uint8_t *ud = proto_updesc(sub);
        for (uint32_t j = 0; j < sub->nups; j++) {
          if (ud[j * 2u])                   /* instack: open capture */
            tail[j] = V_PTR(TAG_UPV,
                            upval_open(S, co, base + ud[j * 2u + 1u]));
          else                              /* from enclosing closure */
            tail[j] = clo_upvals(cl)[ud[j * 2u + 1u]];
        }
        Value nv = V_PTR(TAG_CLO, nc);
        R(A) = nv;
        a_gc_barrier(S, &co->hdr, nv);
      } NEXT;

      VM_CASE(OP_VARARG) {                 /* R[A..A+C-2] := varargs */
        uint32_t A = A_GET(i);
        uint32_t vb, vn;
        vtab_find(co->frames - 1u, &vb, &vn);
        if (C_GET(i) == 0) {                /* all; extend top */
          for (uint32_t j = 0; j < vn; j++) R(A + j) = st[vb + j];
          fr->top = (uint16_t)(A + vn);
          if (co->top < base + A + vn)
            co->top = (uint16_t)(base + A + vn);
        } else {
          uint32_t want = C_GET(i) - 1u;
          uint32_t n = want < vn ? want : vn;
          for (uint32_t j = 0; j < n; j++) R(A + j) = st[vb + j];
          for (uint32_t j = n; j < want; j++) R(A + j) = V_NIL;
        }
      } NEXT;

      VM_CASE(OP_VARARGPREP) {             /* A = nfixed; move extras above
                                             * the register window */
        uint32_t nfix = A_GET(i);
        uint32_t nargs = fr->nargs;
        uint32_t nextra = nargs > nfix ? nargs - nfix : 0u;
        uint32_t vbase = base + fr->clo->proto->maxstack;
        stk_grow(S, co, vbase + nextra);
        st = co->stack;
        for (uint32_t j = 0; j < nextra; j++) st[vbase + j] = st[base + nfix + j];
        for (uint32_t j = 0; j < nextra; j++) st[base + nfix + j] = V_NIL;
        vtab_push(S, co->frames - 1u, vbase, nextra);
        if (co->top < vbase + nextra)
          co->top = (uint16_t)(vbase + nextra);
      } NEXT;

      VM_CASE(OP_EXTRAARG) ;                /* consumed by LOADKX/SETLIST */
      NEXT;

      VM_CASE(OP_JUMPX)                    /* long jump: pc += Bx (unsigned) */
        fr->pc += Bx_GET(i);
      NEXT;

      VM_CASE(OP_LOADKX) {                 /* const idx in next EXTRAARG */
        uint32_t idx = Bx_GET(code[fr->pc]);
        fr->pc++;
        R(A_GET(i)) = k[idx];
      } NEXT;

      VM_DEFAULT
        a_error(S, "invalid opcode");

#if !ACSLUA_COMPUTED_GOTO
      }
#endif
    }
#undef R
#undef RKB
#undef RKCV
#undef VM_CASE
#undef VM_DEFAULT
#undef NEXT
  }
}

/* ================================================================== */
/* 10. Public coroutine API                                            */
/* ================================================================== */

GCCoro *a_coro_new(a_State *S, Value fn) {
  if (S->ncoro >= A_MAXCORO) a_error(S, "too many coroutines");
  GCCoro *co = (GCCoro *)a_alloc(S, (uint32_t)sizeof(GCCoro), OT_CORO);
  co->top = 0; co->base = 0; co->frames = 0; co->nframes = 0;
  co->status = CORO_SUSPENDED;
  co->pad = 0; co->stackcap = 0; co->pad2 = 0;
  co->stack = NULL; co->frame = NULL;
  co->hdr.flags = 0;
  co->stack = a_partnew(S, (size_t)A_STK0 * sizeof(Value));
  co->frame = a_partnew(S, (size_t)A_FRM0 * sizeof(Frame));
  co->stackcap = A_STK0;
  co->nframes = A_FRM0;
  for (uint32_t j = 0; j < A_STK0; j++) co->stack[j] = V_NIL;
  /* register in S->coreg (grow via a_partgrow) */
  if (S->ncoro == S->ncoreg) {
    uint32_t oldcap = S->ncoreg;
    uint32_t ncap = oldcap ? oldcap * 2u : 8u;
    S->coreg = a_partgrow(S, S->coreg,
                          (size_t)oldcap * sizeof(GCCoro *),
                          (size_t)ncap * sizeof(GCCoro *));
    S->ncoreg = ncap;
  }
  S->coreg[S->ncoro++] = co;
  if (!is_clov(fn)) return co;             /* main-coroutine bootstrap */
  GCClosure *cl = (GCClosure *)V_UNPTR(fn);
  co->stack[0] = fn;                        /* callee at stack[0] */
  a_gc_barrier(S, &co->hdr, fn);
  co->top = 1;
  if (cl->proto != NULL) {                  /* Lua entry frame */
    frame_pushlua_at(S, co, cl, 0, 1u);
    co->frame[co->frames - 1].retreg = (0u << 16) | WANT_ALL;
  } else {                                  /* C entry frame */
    frames_reserve(S, co);
    Frame *fr = &co->frame[co->frames++];
    fr->pc = 0;
    fr->clo = cl;
    fr->fbase = 1;
    fr->top = 0;
    fr->retreg = (0u << 16) | WANT_ALL;
    fr->nargs = 0;
    fr->cf = clo_cfn(cl);
    fr->pad = 0;
    a_barrierptr(S, &co->hdr, &cl->hdr);
  }
  return co;
}

static jmp_buf a_yieldjmp;
static bool a_yield_armed;

int a_yield(a_State *S, Value *args, uint16_t n) {
  if (!a_yield_armed)
    a_error(S, "attempt to yield from outside a coroutine");
  if (cyctx.kind == YK_NONE || cyctx.co != S->curr)
    a_error(S, "attempt to yield across a C-call boundary");
  if (cyctx.kind == YK_META)
    a_error(S, "attempt to yield across a metamethod C boundary");
  if (n > A_MAXARGS) a_error(S, "too many results to yield");
  GCCoro *co = S->curr;
  /* record the pending call site for the next resume */
  if (cyctx.kind == YK_FRAME) {
    Frame *fr = &co->frame[co->frames - 1];
    pend_set(S, co, YK_FRAME, fr->retreg >> 16, fr->retreg & RETWANT);
  } else {
    pend_set(S, co, YK_INLINE, cyctx.dst, cyctx.want);
  }
  for (uint16_t j = 0; j < n; j++) yieldbuf[j] = args[j];
  yieldn = n;
  co->status = CORO_YIELD;
  co->hdr.flags |= F_CORO_YIELD;
  longjmp(a_yieldjmp, 1);
  return 0;                                 /* not reached (longjmp) */
}

static void run_once(a_State *S, void *ud) {
  (void)S;
  a_exec(S, (GCCoro *)ud, 1u);
}

int a_resume(a_State *S, GCCoro *co, Value *rets, int *nret) {
  if (co == NULL) a_error(S, "bad coroutine");
  if (co->status == CORO_RUNNING)
    a_error(S, "cannot resume running coroutine");
  if (co->status == CORO_DONE || co->status == CORO_ERROR)
    a_error(S, "cannot resume dead coroutine");

  /* Re-resume of a yielded coroutine: rets[0..*nret) are the values the
   * resumer passes in — deliver them to the pending yield call site. */
  if (co->status == CORO_YIELD) {
    Pend *p = pend_get(co);
    if (p != NULL) {
      uint32_t in = (nret != NULL && *nret > 0) ? (uint32_t)*nret : 0u;
      uint32_t dst = p->dst, want = p->want;
      uint8_t kind = p->kind;
      if (kind == YK_FRAME)
        frame_pop(S, co);               /* the yielded C frame retires */
      deliver_core(S, co, dst, want, in, false, rets, 0);
      pend_del(co);
    }
    co->status = CORO_SUSPENDED;       /* about to run again */
  }

  GCCoro *prev = S->curr;
  jmp_buf syjmp;
  memcpy(syjmp, a_yieldjmp, sizeof(jmp_buf));
  bool syarmed = a_yield_armed;
  /* error context: a yield bypasses a_pcall's restore, so save it here
   * (mirrors a_pcall's own save/restore) */
  jmp_buf sejmp;
  memcpy(sejmp, S->errjmp, sizeof(jmp_buf));
  uint8_t sestat = S->errstat, seinerr = S->inerr;
  uint16_t sctop = S->ctop;
  struct CYCtx scy = cyctx;

  S->curr = co;
  co->status = CORO_RUNNING;
  co->hdr.flags &= (uint8_t)~F_CORO_YIELD;

  uint32_t outn = 0;
  bool yielded = false;
  if (setjmp(a_yieldjmp) == 0) {
    a_yield_armed = true;
    if (a_pcall(S, run_once, co) == 0) {
      /* finished: results at stack[0..co->top-1] */
      if (co->status != CORO_DONE) co->status = CORO_DONE;
      outn = co->top;
    } else {
      co->status = CORO_ERROR;              /* message in S->errmsg */
      pend_del(co);
      memcpy(a_yieldjmp, syjmp, sizeof(jmp_buf));
      a_yield_armed = syarmed;
      cyctx = scy;
      S->curr = prev;
      if (nret != NULL) *nret = 0;
      return -1;
    }
  } else {
    /* yield landed: the values go out to the resumer; the pending call
     * site stays unresolved until the next resume (see above). */
    yielded = true;
    outn = yieldn;
    co->status = CORO_YIELD;
    co->hdr.flags |= F_CORO_YIELD;
    memcpy(S->errjmp, sejmp, sizeof(jmp_buf));
    S->errstat = sestat; S->inerr = seinerr; S->ctop = sctop;
  }
  memcpy(a_yieldjmp, syjmp, sizeof(jmp_buf));
  a_yield_armed = syarmed;
  cyctx = scy;
  S->curr = prev;

  int cap = (nret != NULL) ? *nret : 0;
  if (cap < 0) cap = 0;
  const Value *src = yielded ? yieldbuf : co->stack;
  uint32_t out = outn;
  if (rets != NULL && cap > 0) {
    uint32_t c = out < (uint32_t)cap ? out : (uint32_t)cap;
    for (uint32_t j = 0; j < c; j++) rets[j] = src[j];
  }
  if (nret != NULL) *nret = (int)out;
  return (int)out;
}

