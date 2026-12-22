/* aobj.h — GC object layouts (ACS §18: minimal, compact, ordered).
 * Contract file: owned by the integrator; implementation agents MUST NOT edit.
 *
 * All GC objects share an 8-byte header (ACS §18.2 ordering, §17.1 width):
 *   GCHdr { u32 size; u8 type; u8 color; u8 flags; u8 aux }
 * size covers the whole object (header included); GC uses color+aux for the
 * tri-color marking bits and gray-requeue state; flags carries per-type
 * bits (table-has-meta, coro-status, upval-open).
 *
 * GCTable NOTE (integrator amendment, Agent C coordination): the table
 * object header is FIXED SIZE for pointer-identity stability; the array and
 * hash parts live in separately grown allocations (apart/hpart), and the
 * metatable is an inline pointer field. Engineering justification: a boxed
 * table Value must keep its identity across growth, so the header cannot be
 * reallocated; growth-in-place requires independent part storage. The parts
 * are GC-marked through the table. (ACS §45.5: documented non-reuse reason.)
 */
#ifndef ACSLUA_AOBJ_H
#define ACSLUA_AOBJ_H

#include "avalue.h"

/* colors (tri-color, incremental) */
enum { C_WHITE = 0, C_GRAY = 1, C_BLACK = 2, C_DEAD = 3 };

/* flags bits (shared, per object type) */
enum {
  F_STR_BINARY = 0x01,     /* string: no NUL inside (basic intern class) */
  F_TBL_META   = 0x02,     /* table has a metatable object               */
  F_TBL_GROW   = 0x04,     /* table changed since last traversal         */
  F_CORO_YIELD = 0x08,     /* coroutine yielded vs suspended            */
  F_UPV_OPEN   = 0x08,     /* upvalue still pointing into a stack        */
  F_PROTO_VARG = 0x01,     /* proto: has vararg                         */
  F_PROTO_MAIN = 0x02      /* proto: main chunk                         */
};

typedef struct GCHdr {
  uint32_t size;            /* total object bytes, header included       */
  uint8_t  type;            /* OT_* subtype                             */
  uint8_t  color;           /* C_WHITE/GRAY/BLACK (C_DEAD only in debug) */
  uint8_t  flags;           /* F_*                                      */
  uint8_t  aux;             /* gray requeue bit / aux state             */
} GCHdr;

/* Layout (ACS §18.2, members ordered by alignment: u32, then bytes).     */

typedef struct GCString {
  GCHdr   hdr;
  uint32_t hash;
  uint32_t len;
  /* char bytes[len+1] follow, NUL-terminated (interop & C str use)      */
} GCString;

static inline char *str_data(GCString *s) {
  return (char *)((uint8_t *)s + sizeof(GCString));
}

typedef struct GCUpval {
  GCHdr hdr;
  Value v;          /* closed value                                    */
  uint32_t stacki;  /* stack index while open (F_UPV_OPEN)             */
} GCUpval;

typedef struct GCIntBox {
  GCHdr hdr;
  int64_t i;
} GCIntBox;

typedef struct HashSlot {
  Value key;
  Value val;
} HashSlot;

typedef struct GCTable {
  GCHdr hdr;
  uint16_t asize;   /* array part capacity (in values)                 */
  uint16_t hsize;   /* hash part capacity (in slots)                   */
  uint16_t ause;    /* array part entries in use (prefix invariant)    */
  uint16_t pad;
  uint32_t hused;  /* hash entries incl. tombstones                    */
  uint8_t  flags;  /* duplicate of hdr.flags & F_TBL_META etc.         */
  uint8_t  linet;  /* unused layout padding byte — doc only            */
  uint16_t pad2;
  Value *apart;    /* array part (separately grown; identity §45.5)    */
  HashSlot *hpart; /* hash part (separately grown)                      */
  struct GCTable *meta;  /* metatable or NULL (inline field)            */
} GCTable;

typedef struct GCClosure {
  GCHdr hdr;
  struct GCProto *proto;   /* non-NULL for Lua closures; NULL for C fns */
  uint8_t nup;
  uint8_t pad;
  Value fn;                /* reserved (C fn value carried separately) */
  /* Value upvals[nup] follow */
} GCClosure;

typedef struct GCProto {
  GCHdr hdr;
  struct GCProto *parent;  /* enclosing function's proto (for upval names) */
  uint32_t ncodes;         /* number of 32-bit instructions               */
  uint32_t nconsts;        /* number of constants                         */
  uint32_t line;           /* source line of function start               */
  uint16_t nups;
  uint16_t nproto;
  uint16_t nfixargs;
  uint16_t flags;          /* F_PROTO_VARG / F_PROTO_MAIN                 */
  uint16_t maxstack;       /* register high-water mark                    */
  uint16_t varargs;       /* number of ... args                           */
  uint16_t namex;         /* offset of debug name or 0xFFFF              */
  /* Instruction code[ncodes]; Value consts[nconsts]; GCProto *subprotos[];
     u16 lines[ncodes]; u8 updesc[nups*2] (instack,idx pairs) follow in
     one allocation */
} GCProto;

typedef struct GCCoro {
  GCHdr hdr;
  uint16_t top;      /* stack values in use (capacity = stackcap)        */
  uint16_t base;     /* current frame base register                      */
  uint16_t frames;   /* frames in use                                    */
  uint16_t nframes;  /* frame array capacity                             */
  uint8_t  status;   /* CORO_*                                           */
  uint8_t  pad;
  uint16_t stackcap; /* stack capacity (in values)                       */
  uint16_t pad2;
  Value *stack;      /* value stack (separate allocation)                */
  struct Frame *frame; /* frame array (separate allocation)              */
} GCCoro;

/* Coro statuses */
enum { CORO_SUSPENDED = 0, CORO_RUNNING, CORO_YIELD, CORO_DONE, CORO_ERROR };

/* C function signature (state type is a_State, defined in astate.h). */
typedef struct a_State a_State;
typedef int (*Cfn)(a_State *S);

/* Frame: one function activation. Kept in a separate array.            */
typedef struct Frame {
  uint32_t pc;          /* instruction pointer (index into proto->code) */
  GCClosure *clo;      /* running closure                              */
  uint32_t fbase;      /* stack base register index of frame           */
  uint16_t top;        /* register top (frame slots)                    */
  uint32_t retreg;     /* register to store return value(s)             */
  uint16_t nargs;      /* arguments actually passed                    */
  Cfn cf;              /* C function entry if this is a C frame (else NULL) */
  uint16_t pad;
} Frame;

#endif /* ACSLUA_AOBJ_H */
