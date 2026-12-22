/* agc_int.h — INTERNAL (non-contract) header owned by Agent A / agc.c.
 * Declares the marking / write-barrier API that other ACS-Lua modules
 * (aexec.c, astate.c, aops.c, alib*.c) call to keep the incremental
 * tri-color invariant (ACS §38) while mutating the object graph.
 *
 * This is NOT one of the frozen contract headers (aconf.h, avalue.h,
 * aobj.h, astate.h, aops.h, aopcodes.h); it exists so the integrator's
 * modules can #include "agc_int.h" next to agc.c.
 *
 * Rules of use (§38.2, §64.5):
 *   - Call a_mark on every Value stored into a live object.
 *   - Call a_gc_barrier after storing child into a parent that may be
 *     black; the barrier grays the child when required.
 *   - Call a_barrierptr when a raw pointer (not a Value) to a GC object
 *     is stored into another GC object or a grown part.
 *   - Never call a_free on an object still referenced; the sweep is the
 *     primary death path (a_free is for owner-explicit early release).
 */
#ifndef ACSLUA_AGC_INT_H
#define ACSLUA_AGC_INT_H

#include "astate.h"

/* --- value marking -------------------------------------------------- */
/* Mark any GC object referenced by v (non-object Values are ignored).
 * Sets it gray and queues it on S->gray. Idempotent per cycle.        */
void a_mark(a_State *S, Value v);

/* Mark by header pointer directly (non-object payloads ignored).      */
void a_markhdr(a_State *S, GCHdr *o);

/* --- write barriers --------------------------------------------------- */
/* Store-barrier for Value children: after the caller writes child into
 * a parent whose GCHdr is `parent`, call this. If the parent is black
 * and the child is white, the child is grays+queued so the invariant
 * "no black points to white" holds across incremental steps (§38).   */
void a_gc_barrier(a_State *S, GCHdr *parent, Value child);

/* Pointer-flavoured barrier: parent holds a raw child pointer (e.g.
 * GCTable.hpart -> HashSlot region owner is the table; GCCoro.frame
 * -> Frame array owner is the coro). Used when parts are (re)written
 * with object pointers, and by aexec when pushing frames.            */
void a_barrierptr(a_State *S, GCHdr *parent, GCHdr *child);

/* Barrier after writing `n` Values into a grown part owned by `parent`
 * (coro stack slots, table hpart copy on rehash). Marks all children
 * that the parent's color requires to survive the current cycle.     */
void a_barrierpart(a_State *S, GCHdr *parent, const Value *vals, uint32_t n);

/* --- gray queue helper ------------------------------------------------ */
/* Queue an already-gray header on the worklist (grows via a_partgrow).
 * Returns true if queued; false if already queued this cycle (aux bit
 * is the queued flag, §61.3 intrusive metadata).                     */
bool a_grayen(a_State *S, GCHdr *o);

#endif /* ACSLUA_AGC_INT_H */
