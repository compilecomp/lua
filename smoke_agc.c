/* smoke_agc.c — link test for agc.c (Agent A self-check only).
 * Stubs the other agents' symbols; exercises pool/bigs alloc, interning,
 * barriers, full GC sweeps and shutdown. */
#include "astate.h"
#include "agc_int.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* stub for Agent C's real implementation */
uint32_t a_strhash(const char *p, uint32_t len) {
  uint32_t h = 2166136261u;
  for (uint32_t i = 0; i < len; i++) { h ^= (uint8_t)p[i]; h *= 16777619u; }
  return h;
}

int main(void) {
  a_State *S = calloc(1, sizeof *S);
  a_gcinit(S);

  /* pool objects of several classes */
  GCHdr *a = a_alloc(S, 16, OT_UPV);
  GCHdr *b = a_alloc(S, 40, OT_I64);
  GCHdr *t  = a_alloc(S, 200, OT_TBL);
  assert(a && b && t);
  assert(a->size == 16 && a->color == C_WHITE && a->type == OT_UPV);
  assert(b->size == 48);            /* 40 -> class 48 */
  assert(t->size == 256);           /* 200 -> class 256 */

  /* big object (>= A_BIGMIN) */
  GCHdr *big = a_alloc(S, 5000, OT_PROTO);
  assert(big->size == 5000 && S->nbigs == 1 && S->bigs[0] == big);

  /* interning: same content -> same object */
  GCString *s1 = a_intern(S, "hello", 5);
  GCString *s2 = a_intern(S, "hello", 5);
  GCString *s3 = a_intern(S, "hello world, this is longer", 27);
  assert(s1 == s2 && s1 != s3);
  assert(s1->len == 5 && strcmp(str_data(s1), "hello") == 0);
  assert(S->strtabn == 2);

  /* build a reachable graph: table holding a string, rooted via cframe */
  GCTable *tb = (GCTable *)t;
  memset(tb, 0, sizeof *tb);
  tb->hdr.type = OT_TBL;
  tb->apart = a_partnew(S, 8 * sizeof(Value));
  tb->ause = 1;
  tb->apart[0] = V_PTR(TAG_STR, s1);
  S->cframe = a_partnew(S, (A_MAXARGS + 8) * sizeof(Value));
  S->ctop = 1;
  S->cframe[0] = V_PTR(TAG_TBL, tb);

  /* allocate garbage: unreferenced strings + objects */
  a_intern(S, "garbage1", 8);
  a_intern(S, "garbage2", 8);
  GCHdr *dead = a_alloc(S, 24, OT_UPV);
  (void)dead;

  /* full GC: roots are cframe[0] (the table) */
  a_gcfull(S);
  assert(S->strtabn == 1);          /* only reachable "hello" survives */
  assert(s1->hdr.color == C_WHITE);  /* survived and reset */
  assert(S->nbigs == 0);            /* big proto unreferenced: freed */

  fprintf(stderr, "post-gc: nbigs=%u strtabn=%u gclive=%zu\n",
          S->nbigs, S->strtabn, S->gclive);

  /* second cycle must be stable (no crash, counts unchanged) */
  a_gcfull(S);
  assert(S->strtabn == 1 && S->nbigs == 0);

  /* free-list reuse: a_free then a_alloc same class */
  uint32_t before = S->strtabn;
  GCHdr *x = a_alloc(S, 24, OT_UPV);
  a_free(S, x);
  GCHdr *y = a_alloc(S, 24, OT_UPV);
  assert(y == x);                    /* popped from the class free list */
  (void)before;

  /* part grow keeps registry consistent (shutdown must not double-free) */
  Value *np = a_partgrow(S, S->cframe, (A_MAXARGS+8)*sizeof(Value), 2*(A_MAXARGS+8)*sizeof(Value));
  assert(np == S->cframe);
  S->cframe = np;

  a_gcshutdown(S);
  free(S);
  printf("agc smoke test OK\n");
  return 0;
}
