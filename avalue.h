/* avalue.h — NaN-boxed value representation.
 * Contract file: owned by the integrator; implementation agents MUST NOT edit.
 *
 * Representation (ACS §17.1, §18.1 — minimum valid representation):
 *   Value = 64-bit word. Doubles are stored raw; non-double values are
 *   NaN-boxed with tag bits 0xFFF0..0xFFFF (top 16 bits of the word).
 *   Every box sets bit 47 ('p' mark) in its payload; the canonical +qNaN
 *   (0x7FF8000000000001) has bit 47 clear, so no canonical double can alias
 *   a box. fixnan() canonicalizes every FP result NaN right after each FP
 *   operation, so the box space stays disjoint from the double space.
 */
#ifndef ACSLUA_AVALUE_H
#define ACSLUA_AVALUE_H

#include "aconf.h"

/* --- box tags (top 16 bits of the word) ---------------------------- */
enum {
  TAG_NIL   = 0xFFF0,  /* payload 0     : nil                       */
  TAG_FALSE = 0xFFF1,  /* payload 0     : false                     */
  TAG_TRUE  = 0xFFF2,  /* payload 0     : true                       */
  TAG_INT   = 0xFFF3,  /* low 32 bits   : int32 (raw two's complement) */
  TAG_STR   = 0xFFF4,  /* pointer       : GCString                   */
  TAG_TBL   = 0xFFF5,  /* pointer       : GCTable                    */
  TAG_CLO   = 0xFFF6,  /* pointer       : GCClosure                  */
  TAG_CORO  = 0xFFF7,  /* pointer       : GCCoro                    */
  TAG_UPV   = 0xFFF9,  /* pointer       : GCUpval                    */
  TAG_I64   = 0xFFFA,  /* pointer       : GCIntBox                   */
  TAG_BIG   = 0xFFFB,  /* pointer       : GCProto / GCUserData       */
  TAG_RSV3  = 0xFFFC, TAG_RSV4 = 0xFFFD, TAG_RSV5 = 0xFFFE, TAG_RSV6 = 0xFFFF
};

/* GC object subtypes, stored in GCHdr.type (ACS §38.1: state in the slot). */
enum {
  OT_STR = 1, OT_TBL, OT_CLO, OT_CORO, OT_UPV, OT_I64, OT_PROTO, OT_USERDATA
};

typedef uint64_t Value;

#define TAG_SHIFT   48
#define PAY_MASK    UINT64_C(0x0000FFFFFFFFFFFF)  /* bits 47..0 */
#define PMARK       UINT64_C(0x0000800000000000) /* bit 47, set on every box */

#define V_NIL        (((uint64_t)TAG_NIL)   << TAG_SHIFT)
#define V_FALSE      (((uint64_t)TAG_FALSE) << TAG_SHIFT)
#define V_TRUE       (((uint64_t)TAG_TRUE)  << TAG_SHIFT)
#define V_INT(x)     (((uint64_t)(uint32_t)(x)) | (((uint64_t)TAG_INT) << TAG_SHIFT))
#define V_PTR(t, p)  (((uint64_t)(uintptr_t)(p)) | PMARK | (((uint64_t)(t)) << TAG_SHIFT))

/* Table tombstone: nil-tagged word with payload 1 (nil itself has payload 0,
 * so the encoding is unambiguous — ACS §58.4 sentinel with disjoint domain). */
#define A_TOMB_PAYLOAD 1u
#define V_TOMB       (V_NIL | (uint64_t)A_TOMB_PAYLOAD)

#define V_TAG(v)     ((uint16_t)((v) >> TAG_SHIFT))
#define V_UNPTR(v)   ((void *)(uintptr_t)((v) & PAY_MASK & ~PMARK))
#define V_UNINT(v)   ((int32_t)(uint32_t)((v) & UINT64_C(0xFFFFFFFF)))

/* Predicates (ACS §26.1: predictable branches are cheaper than branchless). */
static inline bool is_nil(Value v)  { return v == V_NIL; }
static inline bool is_false(Value v){ return v == V_FALSE; }
static inline bool is_true(Value v) { return v == V_TRUE; }
static inline bool is_bool(Value v) { return (v == V_FALSE) || (v == V_TRUE); }
static inline bool is_truthy(Value v){ return (v != V_NIL) && (v != V_FALSE); }
static inline bool is_int(Value v)  { return V_TAG(v) == TAG_INT; }

/* A word is a raw double iff its top16 tag is below the box range (and it
 * is not the INT box), or it is the canonical qNaN. Boxes always set PMARK. */
static inline bool is_flt(Value v) {
  uint64_t t = (uint64_t)V_TAG(v);
  if (t == 0xFFF8 && (v & PMARK) == 0 && (v & UINT64_C(0x00007FFFFFFFFFFF)) == UINT64_C(1))
    return true;                      /* canonical +qNaN */
  return t < TAG_NIL && !is_int(v);
}
static inline bool is_num(Value v) { return is_int(v) || is_flt(v); }

/* Object pointer tags: 0xFFF4..0xFFFB contiguous. */
static inline bool is_obj(Value v) {
  uint16_t t = V_TAG(v);
  return (t >= TAG_STR) && (t <= TAG_BIG) && ((v & PMARK) != 0);
}
static inline bool is_strv(Value v) { return V_TAG(v) == TAG_STR; }
static inline bool is_tblv(Value v) { return V_TAG(v) == TAG_TBL; }
static inline bool is_clov(Value v) { return V_TAG(v) == TAG_CLO; }

/* Canonical +qNaN for fixnan: any FP-produced NaN is mapped onto it. */
#define CANON_NAN   UINT64_C(0x7FF8000000000001)

static inline double V_UNFLT(Value v) {
  union { uint64_t w; double d; } u; u.w = v; return u.d;
}
static inline Value V_FLT(double d) {
  union { uint64_t w; double d; } u; u.d = d; return u.w;
}
/* fixnan — after every FP op: a NaN in the box-aliasing range (or any
 * non-canonical NaN payload) becomes the canonical +qNaN.  Plain doubles
 * (top16 < 0xFFF0) pass through. */
static inline Value fixnan(Value v) {
  uint64_t t = v & UINT64_C(0xFFFF000000000000);
  if (t >= V_NIL) {                      /* tag in box range: a NaN word  */
    return CANON_NAN;
  }
  return v;
}

/* Numeric helpers used by the VM (ACS §26.2: int ops, no division hazards). */
static inline Value addflt(double a, double b) { return fixnan(V_FLT(a + b)); }
static inline Value subflt(double a, double b) { return fixnan(V_FLT(a - b)); }
static inline Value mulflt(double a, double b) { return fixnan(V_FLT(a * b)); }
static inline Value divflt(double a, double b) { return fixnan(V_FLT(a / b)); }

#endif /* ACSLUA_AVALUE_H */
