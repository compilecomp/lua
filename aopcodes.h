/* aopcodes.h — 32-bit instruction encoding + opcode table.
 * Contract file: owned by the integrator; implementation agents MUST NOT edit.
 *
 * Instruction = 32-bit word: OP(7) A(8) B(8) C(8)  or  OP(7) A(8) Bx(17)
 * (k-mode opcodes use Bx). Line info in a parallel u16 table per proto.
 *
 * Instruction set: Lua-5.4-shaped, register machine, 3-address iABC with
 * constants encoded as B,C = Rk (bit set = K), like standard Lua encoding
 * but with our own opcode numbers.
 */
#ifndef ACSLUA_AOPCODES_H
#define ACSLUA_AOPCODES_H

#include <stdint.h>

enum {
  OP_MOVE, OP_LOADK, OP_LOADI, OP_LOADF, OP_LOADNIL, OP_LOADTRUE,
  OP_LOADFALSE, OP_GETUPVAL, OP_SETUPVAL, OP_GETTABUP, OP_GETTABLE,
  OP_GETI, OP_GETFIELD, OP_SETTABUP, OP_SETTABLE, OP_SETI, OP_SETFIELD,
  OP_NEWTABLE, OP_SELF, OP_ADDI, OP_ADDK, OP_SUBK, OP_MULK, OP_MODK,
  OP_POWK, OP_DIVK, OP_IDIVK, OP_BANDK, OP_BORK, OP_BXORK, OP_SHRI,
  OP_SHLI, OP_ADD, OP_SUB, OP_MUL, OP_MOD, OP_POW, OP_DIV, OP_IDIV,
  OP_BAND, OP_BOR, OP_BXOR, OP_SHL, OP_SHR, OP_MMBIN, OP_MMBINI,
  OP_MMBINK, OP_UNM, OP_BNOT, OP_NOT, OP_LEN, OP_EQ, OP_LT, OP_LE,
  OP_CONCAT, OP_JMP, OP_TEST, OP_TESTSET, OP_CALL, OP_TAILCALL,
  OP_RETURN, OP_RETURN0, OP_RETURN1, OP_FORLOOP, OP_FORPREP, OP_TFORCALL,
  OP_TFORPREP, OP_TFORLOOP, OP_SETLIST, OP_CLOSURE, OP_VARARG,
  OP_VARARGPREP, OP_EXTRAARG, OP_JUMPX, OP_LOADKX,
  /* total count */
  OP__COUNT
};

typedef uint32_t Instruction;

#define OP_GET(i)      ((i) >> 25)               /* 7-bit opcode field */
#define OP_MAKE(op,a,b,c) \
  (((uint32_t)(op) << 25) | ((uint32_t)(a) << 17) | \
   ((uint32_t)(b) << 9)  | (uint32_t)(c))
#define A_GET(i)       (((i) >> 17) & 0xFFu)
#define B_GET(i)       (((i) >> 9) & 0xFFu)
#define C_GET(i)       ((i) & 0xFFu)
#define Bx_GET(i)      ((i) & 0x1FFFFu)           /* 17-bit Bx field   */
#define Bx_MAKE(op,a,bx) \
  (((uint32_t)(op) << 25) | ((uint32_t)(a) << 17) | (uint32_t)(bx))

/* Rk encoding (B/C as register-or-constant): k flag in bit 8 of field. */
#define RKC_MASK       0xFFu
#define RKC_ISK(x)     (((x) & 0x100u) != 0)      /* bit set = constant */
#define RKC_IDX(x)     ((x) & 0xFFu)
#define RKC_REG(r)     ((r) & 0xFFu)
#define RKC_K(k)       (0x100u | (k))

/* Opcode metadata for the compiler + disassembler (aops.c owns table?) */
extern const char *const opname[OP__COUNT];      /* name strings       */
extern const uint8_t opmode[OP__COUNT];          /* iABC/iABx mode     */

#endif /* ACSLUA_AOPCODES_H */
