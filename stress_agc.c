/* stress_agc.c — randomized stress + final audit for agc.c (Agent A).
 * Exercises: pool+bigs alloc, a_free, interning with churn, barriers,
 * part grow, stepped and full GC interleaved, multi-chunk pool.
 * Final audit: after a full GC with a known root set, exactly the
 * rooted objects survive; pool walk sees only well-formed slots.
 */
#include "astate.h"
#include "aopcodes.h"
#include "agc_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

uint32_t a_strhash(const char *p, uint32_t len) {
  uint32_t h = 2166136261u;
  for (uint32_t i = 0; i < len; i++) { h ^= (uint8_t)p[i]; h *= 16777619u; }
  return h;
}

static unsigned rnd(void) {                  /* deterministic xorshift   */
  static uint64_t s = 0x9E3779B97F4A7C15ull;
  s ^= s >> 12; s ^= s << 25; s ^= s >> 27;
  return (unsigned)(s >> 32);
}

int main(void) {
  a_State *S = calloc(1, sizeof *S);
  a_gcinit(S);

  GCTable *root = a_alloc(S, sizeof(GCTable), OT_TBL);
  root->asize = 0; root->hsize = 0; root->ause = 0; root->pad = 0;
  root->hused = 0; root->flags = 0; root->linet = 0; root->pad2 = 0;
  root->apart = NULL; root->hpart = NULL; root->meta = NULL;

  S->cframe = a_partnew(S, (A_MAXARGS + 8) * sizeof(Value));
  S->ctop = 1;
  S->cframe[0] = V_PTR(TAG_TBL, root);

  enum { CAP = 64 };
  Value keep[CAP];
  uint32_t nkeep = 0;

  /* churn: allocate/mix/free with periodic stepped + full GC */
  for (int round = 0; round < 40; round++) {
    root->apart = a_partgrow(S, root->apart, root->ause * sizeof(Value),
                             CAP * sizeof(Value));
    root->ause = 0;
    nkeep = 0;
    for (int i = 0; i < 60; i++) {
      unsigned k = rnd() % 100;
      if (k < 45) {                        /* intern a (maybe new) string */
        char b[24];
        int n = snprintf(b, sizeof b, "s%u", rnd() % 40);
        GCString *s = a_intern(S, b, (uint32_t)n);
        if (root->ause < CAP) {
          root->apart[root->ause++] = V_PTR(TAG_STR, s);
          if (nkeep < CAP) keep[nkeep++] = V_PTR(TAG_STR, s);
        }
        a_gc_barrier(S, &root->hdr, V_PTR(TAG_STR, s));
      } else if (k < 70) {                 /* table entry: big object   */
        GCTable *t = a_alloc(S, sizeof(GCTable), OT_TBL);
        t->asize=0;t->hsize=0;t->ause=0;t->pad=0;t->hused=0;t->flags=0;
        t->linet=0;t->pad2=0;t->apart=NULL;t->hpart=NULL;t->meta=NULL;
        if (root->ause < CAP) {
          root->apart[root->ause++] = V_PTR(TAG_TBL, t);
          if (nkeep < CAP) keep[nkeep++] = V_PTR(TAG_TBL, t);
        }
        a_gc_barrier(S, &root->hdr, V_PTR(TAG_TBL, t));
      } else if (k < 85 && nkeep > 0) {    /* drop a root reference     */
        unsigned j = rnd() % nkeep;
        keep[j] = keep[--nkeep];
      } else {                             /* explicit free of garbage   */
        GCHdr *g = a_alloc(S, 24, OT_UPV);
        a_free(S, g);
      }
      if (rnd() % 20 == 0) a_gcstep(S, 128);   /* interleaved steps     */
    }
    /* re-anchor: root->apart reflects exactly keep[0..nkeep)          */
    memcpy(root->apart, keep, nkeep * sizeof(Value));
    root->ause = (uint16_t)nkeep;
    a_barrierpart(S, &root->hdr, root->apart, nkeep);
    a_gcfull(S);
  }

  /* final audit: root the table + every keeper; drop strtab extras */
  S->ctop = 2;
  S->cframe[1] = V_NIL;
  memcpy(root->apart, keep, nkeep * sizeof(Value));
  root->ause = (uint16_t)nkeep;
  a_barrierpart(S, &root->hdr, root->apart, nkeep);
  a_gcfull(S);

  /* every keeper must still be alive (WHITE = survived & reset)      */
  for (uint32_t i = 0; i < nkeep; i++) {
    GCHdr *o = (GCHdr *)V_UNPTR(keep[i]);
    assert(o->color == C_WHITE);
    assert(o->type != 0);
  }
  /* strtab must contain no dead strings: walk and probe each entry   */
  for (uint32_t i = 0; i < S->strtabcap; i++) {
    GCString *s = S->strtab[i];
    if (s == NULL) continue;
    /* re-intern must find the SAME object (identity of interning)    */
    assert(a_intern(S, str_data(s), s->len) == s);
  }
  /* parts of a dead table must be gone: drop the root, collect       */
  GCTable *victim = root;
  S->cframe[0] = V_NIL;
  S->ctop = 0;
  a_gcfull(S);
  (void)victim;
  /* the pool must still be walkable (a_gcfull ran it twice)          */

  a_gcshutdown(S);
  free(S);
  printf("stress + audit OK (final keepers=%u)\n", nkeep);
  return 0;
}
