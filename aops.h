/* aops.h — arithmetic, comparison, equality, hashing, key lookup API.
 * Contract file: owned by the integrator; implementation agents MUST NOT edit.
 *
 * Ops are grouped in aops.c as the single arithmetic/compare module
 * (ACS §51.2: shared, no per-module duplicate scratch).
 * All functions return Value; errors go through a_error().
 */
#ifndef ACSLUA_AOPS_H
#define ACSLUA_AOPS_H

#include "astate.h"

/* --- predicates ----------------------------------------------------- */
bool a_raweq(Value a, Value b);        /* raw equality (no metamethods) */
bool a_eq(a_State *S, Value a, Value b);   /* == with __eq metamethod  */
int  a_cmp(Value a, Value b);           /* -1/0/+1, numbers & strings    */
bool a_keyeq(Value k, HashSlot *slot);  /* table lookup key test       */
uint32_t a_hash(Value k);              /* table hash of any valid key  */

/* --- arithmetic ----------------------------------------------------- */
Value a_add(a_State *S, Value a, Value b);
Value a_sub(a_State *S, Value a, Value b);
Value a_mul(a_State *S, Value a, Value b);
Value a_mod(a_State *S, Value a, Value b);
Value a_pow(a_State *S, Value a, Value b);
Value a_div(a_State *S, Value a, Value b);
Value a_idiv(a_State *S, Value a, Value b);   /* floor division          */
Value a_unm(a_State *S, Value a);             /* unary minus             */
Value a_bnot(a_State *S, Value a);            /* ~ (int only)            */
Value a_band(a_State *S, Value a, Value b);
Value a_bor(a_State *S, Value a, Value b);
Value a_bxor(a_State *S, Value a, Value b);
Value a_bshl(a_State *S, Value a, Value b);
Value a_bshr(a_State *S, Value a, Value b);
Value a_toint(a_State *S, Value v);           /* numeric coercion        */
Value a_tonum(a_State *S, Value v);
Value a_tostr(a_State *S, Value v);           /* __tostring aware        */
uint64_t a_len(a_State *S, Value v);         /* # operator               */

/* --- string hashing (intern table uses it too, §59.3) -------------- */
uint32_t a_strhash(const char *p, uint32_t len);

#endif /* ACSLUA_AOPS_H */
