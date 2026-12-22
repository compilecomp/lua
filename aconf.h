/* aconf.h — ACS-Lua global configuration and limits.
 * Contract file: owned by the integrator; implementation agents MUST NOT edit.
 * ACS 1.0 (C standard.md): ISO C23 (ISO/IEC 9899:2024). All limits bounded
 * (ACS §24.1, §25.6). Whole-program storage plan lives in plan.md §2 and
 * docs/storage-map.md (ACS §52, §66).
 */
#ifndef ACSLUA_ACONF_H
#define ACSLUA_ACONF_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdckdint.h>   /* C23 checked arithmetic — ACS §20.6 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ------------------------------------------------------------------ */
/* Hard limits — every value below is a design bound, enforced in code */
enum {
  A_MAXREG     = 255,        /* registers/frame (iABC A field is 8 bits) */
  A_MAXK       = 65535,      /* constants per function (iABx Bx is 16 bits) */
  A_MAXUPV     = 200,        /* upvalues per function (opcode C 8 bits) */
  A_MAXPARAMS  = 200,        /* parameters per function */
  A_MAXARGS    = 200,        /* arguments in one call */
  A_STK0       = 16,         /* initial coroutine stack, in values */
  A_FRM0       = 4,          /* initial coroutine frame array, in frames */
  A_MAXSTKV    = 1u << 20,   /* hard coroutine stack cap: 1M values (8 MB) */
  A_MAXDEPTH   = 192,        /* parser nesting depth (blocks & expressions) */
  A_STRMAX     = 1u << 26,   /* max string bytes (64 MB) */
  A_MAXLINE    = 65535,      /* source lines per chunk (u16 line table) */
  A_MAXCORO    = 10000,      /* simultaneous coroutines */
  A_CFRAME_EXT = 8,          /* C-frame scratch extension, in values */
  A_BIGMIN     = 2048,       /* objects >= this go to the BIG malloc list */
  A_CHUNK0     = 512,        /* first pool chunk size, in bytes */
  A_CHUNKMAX   = 1u << 20,   /* chunk growth cap: 1 MB */
  A_STRH0      = 8,          /* initial string-table capacity, slots */
  A_GCGRAY     = 512,        /* gray worklist capacity, entries */
  A_GCPAUSE    = 2,          /* GC debt multiplier: step bytes = 2x alloc */
  A_TBLH0      = 2,          /* initial table hash capacity (power of 2) */
  A_MAXFIELDS  = 100,        /* struct-style field cache per proto */
  A_SMBUF      = 512,        /* small formatting workspace, bytes */
  A_LGBUF      = 8192,       /* large formatting workspace, bytes */
  A_FRAMESLIM  = 200000      /* hard frame depth (protected by A_MAXSTKV) */
};

/* Feature switches — benchmarked per ACS §29.1 before being chosen.   */
#ifndef ACSLUA_COMPUTED_GOTO
#  if defined(__GNUC__) || defined(__clang__)
#    define ACSLUA_COMPUTED_GOTO 1   /* threaded dispatch, GCC/Clang */
#  else
#    define ACSLUA_COMPUTED_GOTO 0
#  endif
#endif
#define ACSLUA_TRACE 0      /* per-step machine-state trace for Lean */
#define ACSLUA_DEBUG 0       /* poison + ownership asserts, ACS §44.4 */

/* User-space pointers must fit in 48 bits for NaN-boxing. */
static_assert(sizeof(void *) <= 8, "64-bit platform required");

/* Minimum slot: GCHdr(8) + at least 8 payload bytes. */
#define A_MIN_SLOT 16u

#endif /* ACSLUA_ACONF_H */
