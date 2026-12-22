/* agc.c — ACS-Lua storage subsystem (Agent A).
 * Owner of EVERY dynamic allocation in the program (ACS §63.1): all
 * malloc/realloc/free calls live in this file and nowhere else.
 *
 * Stores provided (astate.h contract):
 *   - slot pool    : chunk-grown bump region + intrusive per-class free
 *                    lists (§38.1, §57.1) for objects < A_BIGMIN.
 *   - big list     : exact-size mallocs for objects >= A_BIGMIN (§63.2).
 *   - parts registry: raw grown arrays (table parts, coro stacks/frames,
 *                    state arrays) tracked so shutdown is total (§52.3).
 *   - strtab       : open-addressing intern table (§59.3).
 *   - incremental tri-color GC: PAUSE->PROPAGATE->SWEEPPOOL->SWEEPBIG
 *                    (§38), with a_mark/a_gc_barrier for other modules
 *                    via agc_int.h.
 *
 * All C23; -Wall -Wextra -Werror clean.
 */
#include "astate.h"
#include "aopcodes.h"      /* Instruction (proto traversal) */
#include "aops.h"         /* a_strhash (implemented by Agent C) */
#include "agc_int.h"

/* ================================================================== */
/* 1. Size classes (§38.3)                                            */
/* ================================================================== */

static const uint16_t a_class[A_NCLASS] = {
  16u, 24u, 32u, 48u, 64u, 96u, 128u, 192u, 256u, 384u,
  512u, 768u, 1024u, 1536u, 2048u
};

/* class index for sz bytes (sz < A_BIGMIN); A_NCLASS if none fits. */
static unsigned class_of(uint32_t sz) {
  for (unsigned i = 0; i < A_NCLASS; i++)
    if (sz <= a_class[i]) return i;
  return A_NCLASS;   /* not reached: A_BIGMIN == a_class[A_NCLASS-1] */
}

/* GCProto in-allocation layout (§18.2): after the struct follow
 * code[ncodes], then consts (Value, 8-aligned), then subprotos. The
 * struct size must keep the tail 8-aligned so casting works. */
static_assert(sizeof(GCProto) % 8 == 0, "GCProto tail must be 8-aligned");
static_assert(sizeof(GCString) == 16, "header+hash+len slot prefix");
static_assert(sizeof(GCHdr) == 8, "GCHdr is the 8-byte slot prefix");

/* ================================================================== */
/* 2. Chunk headers + file-local chunk list                            */
/* ================================================================== */

/* Each pool chunk starts with this header; the bump pointer starts
 * after it. Chunks are singly chained for shutdown and for the pool
 * sweep walk (chunk headers are skipped by the sweeper; `used` bounds
 * the walk so it never reads past a chunk's bump point).
 * Alignment: 8 (payload max_align needed is 8: GCHdr is 4-byte items +
 * u32s + Value/pointers; 8 covers both; chunks come from malloc so
 * max_align is already guaranteed; we round sizes up to 8 anyway). */
typedef struct Chunk {
  struct Chunk *next;
  size_t        cap;     /* usable payload bytes after this header     */
  size_t        used;    /* bump high-water in THIS chunk              */
} Chunk;

#define CHUNKHDR  sizeof(Chunk)
#define ALIGN8(x) (((x) + 7u) & ~(size_t)7u)

/* File-local registry of live chunks (shutdown safety, §52.3 transitive
 * ownership: a_State has no field for a chunk list, so agc.c owns one;
 * this is not a header change — it is allowed file-local state).
 * Assumes one live a_State per process (a_gcinit resets the list). */
static Chunk *a_chunks;      /* global list of live pool chunks */
static Chunk *a_cur;         /* chunk S->pool currently bumps into     */
static size_t a_nextcap;     /* next chunk size (doubling schedule)   */
static bool   a_gc_live;      /* a_gcinit ran and shutdown not yet run */
static bool   a_pool_done;   /* current pool sweep walk completed       */

/* Fatal init-phase error (§10 of task contract): a_error longjmps
 * through S->errjmp which is not set during init, so fatal internal
 * errors here print and abort. Documented in the report. */
static void a_fatal(const char *msg) {
  fprintf(stderr, "agc: fatal: %s\n", msg);
  abort();
}

/* ================================================================== */
/* 3. Pool bump allocation + free lists (§38.1, §57.1)                 */
/* ================================================================== */

/* Carve a fresh chunk, chain it, and make it the bump target.
 * Chunk sizes grow CUMULATIVELY: first A_CHUNK0 bytes, each subsequent
 * chunk doubles (capped at A_CHUNKMAX) so chunk count stays ~log of the
 * pool size; a chunk larger than A_CHUNKMAX is carved only when a single
 * request needs it. Chunks chain in creation order; the sweeper walks
 * the same order. */
static void chunk_new(a_State *S, size_t need) {
  size_t cap;
  if (a_nextcap < (size_t)A_CHUNK0) a_nextcap = (size_t)A_CHUNK0;
  cap = a_nextcap;
  a_nextcap = cap * 2u < (size_t)A_CHUNKMAX ? cap * 2u : (size_t)A_CHUNKMAX;
  if (cap < need) {                       /* single oversize request   */
    cap = ALIGN8(need);
    /* growth schedule unaffected: keep doubling from A_CHUNKMAX    */
  }
  Chunk *c = malloc(CHUNKHDR + cap);
  if (c == NULL) a_fatal("out of memory growing pool chunk");
  c->cap  = cap;
  c->used = 0;
  c->next = NULL;
  if (a_cur != NULL) a_cur->next = c;       /* append: order preserved */
  else a_chunks = c;
  a_cur = c;
  /* S->pool/poolsize/poolused mirror the CURRENT chunk (astate.h
   * fields); the full walk uses the chunk list (§52.1 inventory). */
  S->pool     = (uint8_t *)c + CHUNKHDR;
  S->poolsize = cap;
  S->poolused = 0;
}

/* Take one class slot: prefer the intrusive free list (§57.1: bytes
 * 8..15 of a free slot hold the next pointer; bytes 0..3 keep the
 * slot's size so the linear pool sweep stays on the rails), else bump
 * from the current chunk. */
static GCHdr *pool_take(a_State *S, unsigned ci) {
  GCHdr *o = S->freels[ci];
  if (o != NULL) {                         /* reuse a freed slot first   */
    GCHdr **nxt = (GCHdr **)((uint8_t *)o + 8);   /* §38.1 overlaid link */
    S->freels[ci] = *nxt;
    return o;                              /* size/type stay valid      */
  }
  size_t sz = a_class[ci];
  if (a_cur == NULL || a_cur->cap - a_cur->used < sz)
    chunk_new(S, sz);                      /* new chunk; resets bump     */
  GCHdr *o2 = (GCHdr *)(void *)(S->pool + S->poolused);
  S->poolused += sz;
  a_cur->used = S->poolused;               /* chunk high-water          */
  return o2;
}

/* Push a slot back onto its class free list (§38.4: the slot becomes a
 * free-list node BEFORE any object field is touched again; the linkage
 * is placed at offset 8 so the 4-byte size header survives for the
 * sweeper — §38.1 metadata inside unused slots).
 * The slot is marked C_DEAD: the pool sweep walks free slots too (the
 * pool is walked linearly) and must NOT treat them as dead objects a
 * second time — C_DEAD identifies "already free, on a class list".
 * a_alloc re-initializes the header when the slot is taken again.    */
static void pool_give(a_State *S, unsigned ci, GCHdr *o) {
  GCHdr **nxt = (GCHdr **)((uint8_t *)o + 8);
  *nxt = S->freels[ci];
  S->freels[ci] = o;
  o->color = C_DEAD;
}

/* ================================================================== */
/* 4. BIG store (§63.2 bounded variable region)                        */
/* ================================================================== */

static void big_add(a_State *S, GCHdr *o) {
  if (S->nbigs == S->bigcap) {
    uint32_t ncap = S->bigcap ? S->bigcap * 2u : 8u;
    if (ncap < S->bigcap || ncap > UINT32_MAX / 2u) a_fatal("big list overflow");
    GCHdr **nb = realloc(S->bigs, (size_t)ncap * sizeof *nb);
    if (nb == NULL) a_fatal("out of memory growing big list");
    S->bigs = nb;
    S->bigcap = ncap;
  }
  S->bigs[S->nbigs++] = o;
}

/* Swap-with-last removal: O(1) (§57.4 dense-array compaction). */
static bool big_del(a_State *S, GCHdr *o) {
  for (uint32_t i = 0; i < S->nbigs; i++)
    if (S->bigs[i] == o) {
      S->bigs[i] = S->bigs[--S->nbigs];
      return true;
    }
  return false;
}

/* ================================================================== */
/* 5. a_alloc / a_free (contract §63.1 approved path)                 */
/* ================================================================== */

void *a_alloc(a_State *S, uint32_t sz, uint8_t type) {
  GCHdr *o;
  if (sz < A_BIGMIN) {
    unsigned ci = class_of(sz);
    if (ci == A_NCLASS) a_fatal("impossible class lookup");
    o = pool_take(S, ci);
    o->size = a_class[ci];                /* slot size, not request     */
  } else {
    o = malloc(sz);                        /* exact big size             */
    if (o == NULL) a_fatal("out of memory (big alloc)");
    o->size = sz;
    big_add(S, o);
  }
  /* §44.1: initialize exactly the invariant fields.
   * Birth color: WHITE while idle. While a cycle is running, the new
   * object cannot be proven dead before propagation completes, so it is
   * born GRAY and queued: propagation traverses it; the sweep treats
   * non-WHITE as "survive this cycle" and resets it to WHITE. It dies
   * in the NEXT cycle if still unreachable (§38 incremental rule). */
  o->type  = type;
  o->flags = 0;
  o->aux   = 0;
  if (S->gcrunning && S->gcphase != GC_SWEEPPOOL && S->gcphase != GC_SWEEPBIG) {
    o->color = C_GRAY;
    a_grayen(S, o);
  } else {
    o->color = C_WHITE;
  }
  S->gcdebt += sz;                         /* debt drives step sizing   */
  /* Debt-driven stepping (§38, A_GCPAUSE=2): when debt exceeds the live
   * estimate scaled by the pause multiplier, pay it off inline — but
   * ONLY by advancing an already-running cycle. A fresh cycle is never
   * started here: the object just allocated is not yet anchored by the
   * caller, and a cycle that sweeps it now would return a dangling
   * pointer; cycles begin at caller safe points (a_gcstep/a_gcfull).
   * Reentrancy is impossible: a_gcstep never calls a_alloc.         */
  if (S->gcrunning &&
      S->gcdebt > (S->gclive ? S->gclive * (size_t)A_GCPAUSE : (size_t)A_CHUNK0 * 4))
    a_gcstep(S, (size_t)sz * (size_t)A_GCPAUSE);
  return o;
}

void a_free(a_State *S, GCHdr *o) {
  if (o == NULL) return;
  if (o->size < A_BIGMIN) {
    unsigned ci = class_of(o->size);
    if (ci == A_NCLASS) a_fatal("free of unclassed slot");
    pool_give(S, ci, o);
  } else {
    big_del(S, o);
    free(o);
  }
}

/* ================================================================== */
/* 6. Parts registry (§63.4; tracked for total shutdown)               */
/* ================================================================== */

/* Fixed-size registry: if it fills, further parts are untracked but
 * counted (panic-free; documented). Shutdown frees tracked parts, and
 * anything untracked is expected to be freed by its owner (aexec frees
 * coro parts on coro death); worst case the process reclaims it. */
enum { A_PARTREG = 4096 };
static void *a_partreg[A_PARTREG];
static uint32_t a_partn;    /* tracked entries          */
static uint32_t a_partovf;  /* untracked (registry full) */

static bool part_track(void *p) {
  if (a_partn < A_PARTREG) { a_partreg[a_partn++] = p; return true; }
  a_partovf++;
  return false;
}

/* Registry slot of p, or SIZE_MAX if untracked. Looked up BEFORE any
 * realloc frees the old block (use-after-free hygiene). */
static size_t part_index(void *p) {
  for (uint32_t i = a_partn; i-- > 0;)
    if (a_partreg[i] == p) return i;
  return SIZE_MAX;
}

static bool part_untrack(void *p) {
  size_t i = part_index(p);
  if (i == SIZE_MAX) return false;             /* untracked part */
  a_partreg[i] = a_partreg[--a_partn];  /* swap-remove, §57.4 */
  return true;
}

void *a_partnew(a_State *S, size_t sz) {
  (void)S;                                   /* registry is file-local   */
  if (sz == 0) sz = 1;                      /* distinct non-NULL handle */
  void *p = malloc(sz);
  if (p == NULL) a_fatal("out of memory (part)");
  part_track(p);
  return p;
}

void a_partfree(a_State *S, void *p) {
  (void)S;
  if (p == NULL) return;
  part_untrack(p);
  free(p);
}

/* §63.4: realloc leaves old and new blocks briefly coexisting; this is
 * accounted for and accepted because parts need address stability for
 * in-place growth (old pointers inside the part are invalidated by the
 * owner contract — astate.h marks parts "marked through their owners"). */
void *a_partgrow(a_State *S, void *p, size_t oldsz, size_t newsz) {
  (void)oldsz;
  if (newsz == 0) newsz = 1;
  if (p == NULL) return a_partnew(S, newsz);
  size_t idx = part_index(p);                 /* find BEFORE realloc    */
  void *q = realloc(p, newsz);
  if (q == NULL) a_fatal("out of memory (part grow)");
  if (q != p && idx != SIZE_MAX)              /* block moved: fix registry */
    a_partreg[idx] = q;
  return q;
}

/* ================================================================== */
/* 7. String interning (§59.3; open addressing, power-of-two)          */
/* ================================================================== */

/* Insert position for hash h (linear probing). */
static uint32_t str_find(GCString **t, uint32_t cap, uint32_t h) {
  uint32_t i = h & (cap - 1u);
  for (;;) {                                /* cap is power of two */
    if (t[i] == NULL) return i;
    i = (i + 1u) & (cap - 1u);
  }
}

/* Grow strtab when load > 2/3; rehash into part storage (§59.3). */
static void strtab_grow(a_State *S) {
  uint32_t ncap = S->strtabcap ? S->strtabcap * 2u : (uint32_t)A_STRH0;
  if (ncap < S->strtabcap || ncap > UINT32_MAX / sizeof(GCString *))
    a_fatal("string table overflow");
  GCString **nt = a_partnew(S, (size_t)ncap * sizeof(GCString *));
  memset(nt, 0, (size_t)ncap * sizeof(GCString *));
  for (uint32_t i = 0; i < S->strtabcap; i++) {
    GCString *s = S->strtab[i];
    if (s != NULL)
      nt[str_find(nt, ncap, s->hash)] = s;
  }
  if (S->strtab != NULL) a_partfree(S, S->strtab);
  S->strtab    = nt;
  S->strtabcap = ncap;
}

GCString *a_intern(a_State *S, const char *p, uint32_t len) {
  if (len > A_STRMAX) a_fatal("string too long");
  uint32_t h = a_strhash(p, len);
  uint32_t i = h & (S->strtabcap - 1u);
  for (;;) {                                 /* full byte-compare        */
    GCString *s = S->strtab[i];
    if (s == NULL) break;
    if (s->hash == h && s->len == len &&
        memcmp(str_data(s), p, len) == 0)
      return s;                              /* already interned          */
    i = (i + 1u) & (S->strtabcap - 1u);
  }
  /* New string: header + hash + len + bytes + NUL in ONE pool slot
   * (§59.1 no separate char arrays; §59.5 NUL for C interop). */
  uint32_t sz = (uint32_t)sizeof(GCString) + len + 1u;
  if (sz < (uint32_t)sizeof(GCString)) a_fatal("string size overflow");
  GCString *s = a_alloc(S, sz, OT_STR);
  s->hash = h;                                /* cached, long or short  */
  s->len  = len;
  memcpy(str_data(s), p, len);
  str_data(s)[len] = '\0';
  /* Insert at the first hole found (which is where the probe stopped). */
  S->strtab[i] = s;
  S->strtabn++;
  if (S->strtabn * 3u > S->strtabcap * 2u) strtab_grow(S);
  return s;
}

/* Remove a dead string from strtab (re-inserting the cluster after it,
 * classic linear-probe deletion). Called only from the sweep, so the
 * string object is about to become a free slot. */
static void strtab_del(a_State *S, GCString *s) {
  uint32_t cap = S->strtabcap;
  uint32_t i = s->hash & (cap - 1u);
  while (S->strtab[i] != s) {
    i = (i + 1u) & (cap - 1u);
    if (S->strtab[i] == NULL) return;        /* not present: defensive */
  }
  S->strtab[i] = NULL;
  S->strtabn--;
  uint32_t j = i;                             /* rehash the cluster     */
  for (;;) {
    j = (j + 1u) & (cap - 1u);
    GCString *m = S->strtab[j];
    if (m == NULL) break;
    S->strtab[j] = NULL;
    S->strtabn--;
    S->strtab[str_find(S->strtab, cap, m->hash)] = m;
    S->strtabn++;
  }
}

/* ================================================================== */
/* 8. Lifecycle: a_gcinit / a_gcshutdown                              */
/* ================================================================== */

void a_gcinit(a_State *S) {
  /* Pool chunk list is file-local; reset it (fresh state). */
  a_chunks = NULL;
  a_cur    = NULL;
  a_nextcap = 0;                         /* chunk doubling restarts   */
  a_gc_live = true;
  a_pool_done = false;
  a_partn   = 0;
  a_partovf = 0;

  S->pool = NULL; S->poolsize = 0; S->poolused = 0; S->poolhwm = 0;
  memset(S->freels, 0, sizeof S->freels);

  S->bigs = NULL; S->nbigs = 0; S->bigcap = 0;

  S->strtab = NULL; S->strtabcap = 0; S->strtabn = 0;
  strtab_grow(S);                            /* bootstrap capacity A_STRH0 */

  S->gcphase   = GC_PAUSE;
  S->gcrunning = 0;
  S->gray      = NULL;
  S->grayn     = 0; S->graycap = 0;
  S->gcdebt    = 0; S->gclive  = 0;
  S->sweeppos  = NULL;
  S->sweepbig  = 0;
}

void a_gcshutdown(a_State *S) {
  if (!a_gc_live) return;
  a_gc_live = false;
  /* Release the big list first (objects), then pool chunks, then parts. */
  for (uint32_t i = 0; i < S->nbigs; i++)
    free(S->bigs[i]);
  free(S->bigs);
  S->bigs = NULL; S->nbigs = 0; S->bigcap = 0;

  Chunk *c = a_chunks;                        /* free every chunk       */
  while (c != NULL) {
    Chunk *n = c->next;
    free(c);
    c = n;
  }
  a_chunks = NULL;
  a_cur = NULL;
  S->pool = NULL; S->poolsize = 0; S->poolused = 0;
  S->poolhwm = 0;                             /* chunks gone: reset       */

  if (S->gray != NULL) { a_partfree(S, S->gray); S->gray = NULL; }
  S->grayn = 0; S->graycap = 0;

  if (S->strtab != NULL) { a_partfree(S, S->strtab); S->strtab = NULL; }
  S->strtabcap = 0; S->strtabn = 0;

  /* Parts registry: everything tracked gets freed so silent owner death
   * still releases memory (§52.3 transitive ownership). */
  for (uint32_t i = 0; i < a_partn; i++)
    free(a_partreg[i]);
  a_partn = 0;
}

/* ================================================================== */
/* 9. Gray worklist (§38; queue helper grows via a_partgrow)            */
/* ================================================================== */

bool a_grayen(a_State *S, GCHdr *o) {
  if (o == NULL) return false;
  if (o->color != C_GRAY) return false;      /* not in gray state      */
  if (o->aux & 1u) return false;             /* already queued (§61.3) */
  if (S->grayn == S->graycap) {
    uint32_t ncap = S->graycap ? S->graycap * 2u : (uint32_t)A_GCGRAY;
    if (ncap < S->graycap || ncap > UINT32_MAX / sizeof(GCHdr *))
      a_fatal("gray worklist overflow");
    S->gray = a_partgrow(S, S->gray, S->graycap * sizeof *S->gray,
                         (size_t)ncap * sizeof *S->gray);
    S->graycap = ncap;
  }
  o->aux |= 1u;
  S->gray[S->grayn++] = o;
  return true;
}

/* ================================================================== */
/* 10. Marking traversal (generic over aobj.h layouts)                 */
/* ================================================================== */

void a_markhdr(a_State *S, GCHdr *o) {
  if (o == NULL) return;
  if (o->color != C_WHITE) return;           /* gray/black: done        */
  o->color = C_GRAY;
  a_grayen(S, o);
}

void a_mark(a_State *S, Value v) {
  if (!is_obj(v)) return;
  a_markhdr(S, (GCHdr *)V_UNPTR(v));
}

/* Mark n values in a row (stack slots, table parts, consts). */
static void mark_vals(a_State *S, const Value *v, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) a_mark(S, v[i]);
}

/* One gray -> black step: traverse children per type (§38 marking).
 * A C_DEAD entry means the object was freed (a_free or sweep) while it
 * sat in the worklist, and its slot may already be recycled: drop it
 * without touching its memory (§45.1: released pointers are invalid). */
static void gray_step(a_State *S, GCHdr *o) {
  if (o->color == C_DEAD) return;             /* freed while queued      */
  o->color = C_BLACK;
  o->aux   = 0;                              /* clear queued flag        */
  switch (o->type) {
  case OT_STR:
  case OT_I64:
  case OT_USERDATA:                          /* no GC children           */
    break;
  case OT_UPV: {
    GCUpval *u = (GCUpval *)o;
    a_mark(S, u->v);
    break;
  }
  case OT_TBL: {
    GCTable *t = (GCTable *)o;
    if (t->hdr.flags & F_TBL_META) a_markhdr(S, (GCHdr *)t->meta);
    if (t->apart != NULL) mark_vals(S, t->apart, t->ause);
    if (t->hpart != NULL) {
      for (uint32_t i = 0; i < t->hsize; i++) {
        Value k = t->hpart[i].key;
        if (is_nil(k)) continue;             /* empty or V_TOMB slot     */
        a_mark(S, k);
        a_mark(S, t->hpart[i].val);
      }
    }
    break;
  }
  case OT_CLO: {
    GCClosure *c = (GCClosure *)o;
    if (c->proto != NULL) a_markhdr(S, (GCHdr *)c->proto);
    Value *uv = (Value *)((uint8_t *)c + sizeof *c);
    mark_vals(S, uv, c->nup);
    break;
  }
  case OT_PROTO: {
    /* Layout after the GCProto struct (aobj.h comment): code[ncodes]
     * (u32 each), consts[nconsts] (Value), subprotos (GCProto *).
     * Alignment: code is u32 at offset multiple of 4 — OK; consts need
     * 8-byte alignment, so the compiler-visible struct is padded so
     * that sizeof(GCProto) keeps the tail 8-aligned (static_assert on
     * sizeof below guards this; protos are always >= A_BIGMIN anyway).
     */
    GCProto *p = (GCProto *)o;
    Instruction *code = (Instruction *)((uint8_t *)p + sizeof *p);
    Value *consts = (Value *)((uint8_t *)code +
                    (size_t)p->ncodes * sizeof(Instruction));
    mark_vals(S, consts, p->nconsts);
    GCProto **subs = (GCProto **)((uint8_t *)consts +
                     (size_t)p->nconsts * sizeof(Value));
    for (uint32_t i = 0; i < p->nproto; i++)
      a_markhdr(S, (GCHdr *)subs[i]);
    break;
  }
  case OT_CORO: {
    GCCoro *co = (GCCoro *)o;
    if (co->stack != NULL) mark_vals(S, co->stack, co->top);
    for (uint32_t i = 0; i < co->frames; i++)
      a_markhdr(S, (GCHdr *)co->frame[i].clo);
    break;
  }
  default:
    break;                                   /* unknown type: no kids   */
  }
}

/* ================================================================== */
/* 11. Write barriers (§38 invariant: no black -> white edge)          */
/* ================================================================== */

void a_gc_barrier(a_State *S, GCHdr *parent, Value child) {
  if (parent == NULL || parent->color != C_BLACK) return;
  if (!is_obj(child)) return;
  a_mark(S, child);
}

void a_barrierptr(a_State *S, GCHdr *parent, GCHdr *child) {
  if (parent == NULL || parent->color != C_BLACK) return;
  a_markhdr(S, child);
}

void a_barrierpart(a_State *S, GCHdr *parent, const Value *vals, uint32_t n) {
  if (parent == NULL || parent->color != C_BLACK) return;
  mark_vals(S, vals, n);
}

/* ================================================================== */
/* 12. Roots + cycle start                                             */
/* ================================================================== */

/* Mark every root: coroutines, C-frame scratch, error value.
 * strtab is NOT a root marking source: strings die by whiteness like
 * every other object (the sweep unlinks dead strings from strtab via
 * strtab_del). Interning is the only thing that keeps a string strtab-
 * resident; reachability decides life. Documented choice (task §7). */
static void mark_roots(a_State *S) {
  for (uint32_t i = 0; i < S->ncoro; i++)
    a_markhdr(S, (GCHdr *)S->coreg[i]);
  if (S->curr != NULL) a_markhdr(S, (GCHdr *)S->curr);
  if (S->main != NULL) a_markhdr(S, (GCHdr *)S->main);
  if (S->cframe != NULL) mark_vals(S, S->cframe, S->ctop);
  a_mark(S, S->errv);
}

/* ================================================================== */
/* 13. Sweeps                                                          */
/* ================================================================== */

/* Release a dying object's parts and registry presence (both pool and
 * big deaths route here; §52.3 transitive ownership, §64.5 stale
 * handles invalidated). */
static void release_dead(a_State *S, GCHdr *o) {
  if (o->type == OT_STR) {
    strtab_del(S, (GCString *)o);              /* unhook interned string  */
  } else if (o->type == OT_TBL) {
    GCTable *t = (GCTable *)o;
    a_partfree(S, t->apart);                   /* owner dead: parts die   */
    a_partfree(S, t->hpart);
  } else if (o->type == OT_CORO) {
    GCCoro *co = (GCCoro *)o;
    a_partfree(S, co->stack);                  /* coro workspaces (§55.1) */
    a_partfree(S, co->frame);
    if (S->coreg != NULL) {                    /* drop from coro registry  */
      for (uint32_t i = 0; i < S->ncoro; i++)
        if (S->coreg[i] == co) {
          S->coreg[i] = S->coreg[--S->ncoro];
          break;
        }
    }
    if (S->main == co) S->main = NULL;
    if (S->curr == co) S->curr = NULL;
  }
}

/* Pool sweep: walk chunk memory in creation order; one object per call
 * (bounded work per step). WHITE (dead) -> class free list (and dead
 * parts are released first); BLACK -> reset WHITE for the next cycle.
 * The walk stops at each chunk's `used` high-water mark — bytes past it
 * were never objects — and skips chunk headers. Termination is given
 * by the total number of slots below the high-water marks. */
static bool sweep_pool_step(a_State *S) {
  if (a_pool_done) return false;               /* walk finished            */
  if (a_chunks == NULL) { a_pool_done = true; return false; }
  Chunk *cur;
  if (S->sweeppos != NULL) {                   /* resume: find the chunk   */
    /* Chunks are separate mallocs — list order is creation order, NOT
     * address order — so the cursor's chunk is the one whose data
     * region actually CONTAINS the cursor address.                       */
    for (cur = a_chunks; cur != NULL; cur = cur->next) {
      uint8_t *base = (uint8_t *)cur + CHUNKHDR;
      if (S->sweeppos >= base && S->sweeppos < base + cur->cap) break;
    }
    if (cur == NULL) {                        /* not in any chunk: done   */
      a_pool_done  = true;
      S->sweeppos  = NULL;
      return false;
    }
  } else {
    cur = a_chunks;                            /* start of the first chunk */
    S->sweeppos = (uint8_t *)cur + CHUNKHDR;
  }
  uint8_t *base = (uint8_t *)cur + CHUNKHDR;
  uint8_t *lim  = base + cur->used;
  if (S->sweeppos >= lim) {                    /* chunk exhausted          */
    Chunk *n = cur->next;
    S->sweeppos = (n != NULL) ? (uint8_t *)n + CHUNKHDR : NULL;
    if (n == NULL) a_pool_done = true;
    return true;                               /* progressed               */
  }
  if (S->sweeppos < base) {                     /* defensive: realign       */
    S->sweeppos = base;
    return true;
  }
  GCHdr *o = (GCHdr *)(void *)S->sweeppos;
  uint32_t sz = o->size;
  unsigned ci = class_of(sz);
  if (sz < A_MIN_SLOT || ci == A_NCLASS || a_class[ci] != sz) {
    /* unclassifiable word: cannot happen while every free slot keeps
     * its size header; skip 8 bytes defensively so the walk always
     * terminates even if a slot header is ever corrupted.             */
    S->sweeppos += 8;
    return true;
  }
  if (o->color == C_DEAD) {                      /* free slot on a class  */
    S->sweeppos += ALIGN8(sz);                  /* list: skip, stays dead  */
    return true;
  }
  if (o->color == C_WHITE) {                    /* dead: release            */
    release_dead(S, o);
    pool_give(S, ci, o);                        /* to class free list       */
  } else {
    o->color = C_WHITE;                         /* survived: reset          */
  }
  S->sweeppos += ALIGN8(sz);
  return true;
}

/* Big sweep: WHITE (dead) -> release parts, free, swap-remove;
 * BLACK -> WHITE for the next cycle. */
static bool sweep_big_step(a_State *S) {
  while (S->sweepbig < S->nbigs) {
    GCHdr *o = S->bigs[S->sweepbig];
    if (o->color == C_WHITE) {
      release_dead(S, o);
      S->bigs[S->sweepbig] = S->bigs[--S->nbigs];  /* O(1) removal    */
      free(o);
    } else {
      o->color = C_WHITE;
      S->sweepbig++;
    }
  }
  return false;
}

/* ================================================================== */
/* 14. Incremental driver: a_gcstep / a_gcfull (§38)                    */
/* ================================================================== */

void a_gcstep(a_State *S, size_t demand) {
  /* One call does at most `demand` bytes of work and finishes at most
   * one cycle: entering PAUSE with no cycle running starts a new cycle
   * (mark roots); a cycle that COMPLETES mid-call ends the call — the
   * next call starts the next cycle if debt warrants it (§38).        */
  size_t work = 0;
  bool started = false;                        /* a cycle began this call  */
  while (work < demand) {
    switch (S->gcphase) {
    case GC_PAUSE:
      if (!S->gcrunning) {
        if (started) return;                  /* completed a cycle here   */
        if (S->gcdebt == 0) return;           /* no debt: stay idle (the
                                                * next allocation adds debt
                                                * and triggers the cycle) */
        S->gcrunning = 1;                      /* begin a new cycle        */
        started     = true;
        mark_roots(S);                          /* roots -> gray queue      */
        S->gcphase  = GC_PROPAGATE;
        break;
      }
      return;                                  /* idle, nothing to do      */
    case GC_PROPAGATE: {
      if (S->grayn == 0) {
        S->gcphase  = GC_SWEEPPOOL;
        S->sweeppos = NULL;                   /* pool sweep from start   */
        a_pool_done = false;
        break;
      }
      GCHdr *o = S->gray[--S->grayn];
      gray_step(S, o);                        /* gray -> black           */
      work += o->size;                        /* traversed bytes count   */
      break;
    }
    case GC_SWEEPPOOL:
      if (!sweep_pool_step(S)) {
        S->gcphase  = GC_SWEEPBIG;
        S->sweepbig = 0;
        break;
      }
      work += 64;                             /* one slot per step unit  */
      break;
    case GC_SWEEPBIG: {
      uint32_t before = S->nbigs;
      if (!sweep_big_step(S)) {               /* finished the whole list */
        S->gcphase   = GC_PAUSE;
        S->gcrunning = 0;
        S->gcdebt    = 0;
        break;
      }
      if (S->nbigs != before)
        work += 4096;                          /* freed a big: real work  */
      else
        work += 64;                            /* examined one entry      */
      break;
    }
    default:
      return;
    }
  }
}

void a_gcfull(a_State *S) {
  /* Run to completion regardless of debt: mark all, then sweep.
   * gclive afterwards = live byte estimate (§46.1 peak reports): the
   * count runs BETWEEN propagation and sweep, when colors still say
   * who is live (BLACK) — sweeping resets survivors to WHITE.        */
  size_t live = 0;
  S->gcrunning = 0;
  S->gcphase   = GC_PAUSE;
  mark_roots(S);
  while (S->grayn > 0)
    gray_step(S, S->gray[--S->grayn]);
  /* live bytes: BLACK pool slots + all still-listed bigs (dead bigs
   * are freed below by the sweep) */
  for (Chunk *c = a_chunks; c != NULL; c = c->next)
    for (size_t off = 0; off + A_MIN_SLOT <= c->used; ) {
      GCHdr *o = (GCHdr *)(void *)((uint8_t *)c + CHUNKHDR + off);
      unsigned ci = class_of(o->size);
      if (ci == A_NCLASS || a_class[ci] != o->size) { off += 8; continue; }
      if (o->color == C_BLACK) live += o->size;   /* survived this mark  */
      off += ALIGN8(o->size);
    }
  for (uint32_t i = 0; i < S->nbigs; i++)
    if (S->bigs[i]->color == C_BLACK)
      live += S->bigs[i]->size;                  /* big survivors       */
  S->gcphase = GC_SWEEPPOOL;
  S->sweeppos = NULL;
  a_pool_done = false;
  while (sweep_pool_step(S)) { }
  S->gcphase  = GC_SWEEPBIG;
  S->sweepbig = 0;
  while (sweep_big_step(S)) { }
  S->gcphase   = GC_PAUSE;
  S->gcrunning = 0;
  S->gcdebt    = 0;
  S->gclive    = live;
}
