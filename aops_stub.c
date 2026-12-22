/* aops_stub.c — minimal aops.c stand-in for test_aexec (scripts/ only).
 * Real numeric arith, string hash, raweq for the tested types; meta-aware
 * bits (a_eq/a_tostr) are trivial versions. NOT the production aops.c. */
#include "aops.h"
#include <math.h>
#include <string.h>

static GCString *v_str(Value v) { return (GCString *)V_UNPTR(v); }

bool a_raweq(Value a, Value b) {
  if (a == b) return true;                          /* bit-identical */
  if (is_int(a) && is_int(b)) return V_UNINT(a) == V_UNINT(b);
  if (is_flt(a) && is_flt(b)) return V_UNFLT(a) == V_UNFLT(b);
  if (is_strv(a) && is_strv(b)) {
    GCString *x = v_str(a), *y = v_str(b);
    return x->len == y->len && memcmp(str_data(x), str_data(y), x->len) == 0;
  }
  return false;
}
bool a_eq(a_State *S, Value a, Value b) { (void)S; return a_raweq(a, b); }
int  a_cmp(Value a, Value b) {
  if (is_int(a) && is_int(b)) { int32_t x = V_UNINT(a), y = V_UNINT(b);
    return x < y ? -1 : x > y ? 1 : 0; }
  double x = V_UNFLT(a), y = V_UNFLT(b);
  return x < y ? -1 : x > y ? 1 : 0;
}
bool a_keyeq(Value k, HashSlot *slot) { return a_raweq(k, slot->key); }

uint32_t a_hash(Value k) {
  if (is_int(k)) return (uint32_t)(V_UNINT(k) * 2654435761u);
  if (is_strv(k)) return v_str(k)->hash;
  if (is_flt(k)) { double d = V_UNFLT(k); uint64_t h = (uint64_t)d;
    return (uint32_t)(h * 2654435761u >> 16); }
  return (uint32_t)(uintptr_t)V_UNPTR(k);
}

static bool num2(Value a, Value b, double *x, double *y, int64_t *ix, int64_t *iy) {
  if (is_int(a) && is_int(b)) { *ix = V_UNINT(a); *iy = V_UNINT(b); return true; }
  if (is_num(a) && is_num(b)) { *x = is_int(a) ? (double)V_UNINT(a) : V_UNFLT(a);
                                *y = is_int(b) ? (double)V_UNINT(b) : V_UNFLT(b); return false; }
  return false; /* neither */
}
#define BIN(name, iop, fop) \
  Value a_##name(a_State *S, Value a, Value b) { (void)S; int64_t x = 0, y = 0; double fx = 0, fy = 0; \
    if (num2(a, b, &fx, &fy, &x, &y)) { int64_t r = iop; return V_INT((int32_t)r); } \
    if (is_num(a) && is_num(b)) return V_FLT(fop); a_error(S, "bad operand"); return V_NIL; }
BIN(add, x + y, fx + fy)  BIN(sub, x - y, fx - fy) BIN(mul, x * y, fx * fy)
BIN(band, x & y, 0) BIN(bor, x | y, 0) BIN(bxor, x ^ y, 0)
Value a_div(a_State *S, Value a, Value b) { (void)S; double x = is_int(a)?(double)V_UNINT(a):V_UNFLT(a);
  double y = is_int(b)?(double)V_UNINT(b):V_UNFLT(b); return V_FLT(x / y); }
Value a_mod(a_State *S, Value a, Value b) { (void)S;
  if (is_int(a) && is_int(b)) { int32_t m = V_UNINT(b);
    if (m == 0) a_error(S, "n%%0"); int32_t r = V_UNINT(a) % m;
    if (r != 0 && (r < 0) != (m < 0)) r += m; return V_INT(r); }
  double x = is_int(a)?(double)V_UNINT(a):V_UNFLT(a);
  double y = is_int(b)?(double)V_UNINT(b):V_UNFLT(b);
  return V_FLT(fmod(x, y)); }
Value a_pow(a_State *S, Value a, Value b) { (void)S;
  double x = is_int(a)?(double)V_UNINT(a):V_UNFLT(a);
  double y = is_int(b)?(double)V_UNINT(b):V_UNFLT(b); return V_FLT(pow(x, y)); }
Value a_idiv(a_State *S, Value a, Value b) { (void)S;
  if (is_int(a) && is_int(b)) { int32_t n = V_UNINT(b);
    if (n == 0) a_error(S, "divide by zero");
    if (n == -1) return V_INT(-(int32_t)V_UNINT(a));
    int32_t q = V_UNINT(a) / n;
    if ((V_UNINT(a) ^ n) < 0 && V_UNINT(a) % n != 0) q--; return V_INT(q); }
  double x = is_int(a)?(double)V_UNINT(a):V_UNFLT(a);
  double y = is_int(b)?(double)V_UNINT(b):V_UNFLT(b);
  return V_FLT(floor(x / y)); }
Value a_unm(a_State *S, Value a) { (void)S;
  if (is_int(a)) return V_INT(-(int32_t)V_UNINT(a));
  return V_FLT(-V_UNFLT(a)); }
Value a_bnot(a_State *S, Value a) { (void)S;
  if (!is_int(a)) a_error(S, "bad ~"); return V_INT(~(int32_t)V_UNINT(a)); }
Value a_bshl(a_State *S, Value a, Value b) { (void)S;
  return V_INT((int32_t)((uint32_t)V_UNINT(a) << (V_UNINT(b) & 31))); }
Value a_bshr(a_State *S, Value a, Value b) { (void)S;
  return V_INT((int32_t)((uint32_t)V_UNINT(a) >> (V_UNINT(b) & 31))); }
Value a_toint(a_State *S, Value v) { (void)S; return v; }
Value a_tonum(a_State *S, Value v) { (void)S;
  if (is_int(v)) return V_FLT((double)V_UNINT(v)); return v; }
Value a_tostr(a_State *S, Value v) { (void)S; return v; }
uint64_t a_len(a_State *S, Value v) { (void)S;
  if (is_strv(v)) return v_str(v)->len;
  if (is_tblv(v)) { GCTable *t = (GCTable *)V_UNPTR(v); return t->ause; }
  return 0; }
uint32_t a_strhash(const char *p, uint32_t len) {
  uint32_t h = 5381u;
  for (uint32_t j = 0; j < len; j++) h = h * 33u + (uint8_t)p[j];
  return h;
}
/* opname/opmode referenced by headers only in aopcodes.h consumers */
const char *const opname[OP__COUNT];
const uint8_t opmode[OP__COUNT];
