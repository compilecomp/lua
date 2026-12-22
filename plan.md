# ACS-Lua Implementation Plan (wave 1)

Project: implement a Lua 5.4-language interpreter in ISO C23 under the
ACS 1.0 "C standard.md" rules (repo of compilecomp/lua). This file is the
integrator's plan and the ACS §52/§66 storage-plan record.

## 0. Ground rules

- All code is one translation-unit-per-module C23 (`-std=c2x`), warnings
  `-Wall -Wextra -Werror` clean, no libc hidden dependencies beyond the
  listed includes (§20.1-20.6 headers whitelist; §63.1: no malloc outside
  the approved storage subsystem `agc.c`).
- Contract headers `aconf.h avalue.h aobj.h astate.h aops.h` are FROZEN.
  If a change is truly needed, report it; the integrator amends and
  re-freezes (documented in this file).
- Every allocation goes through `a_alloc`/`a_free`/`a_intern` (§63.1).
- All limits bounded per §24.1/§25.6; see aconf.h enum.
- Agent chunks are committed and pushed immediately on completion — no
  code exists only in a sandbox.

## 1. Module map (wave 1)

| file | contents | owner |
|---|---|---|
| agc.c | pool+big store, interning, incremental GC | Agent A |
| astate.c | state lifecycle, error longjmp, try/pcall | Agent B |
| aops.c | arith/compare/equality/hash/keyeq | Agent C |
| aexec.c | VM: dispatch loop, frames, coroutines, metamethod engine | Agent D |
| alib.c + alib_*.c | base lib, math, string, table, coro libs | Agent E |

Shared contracts: the five headers above.

## 2. Whole-program storage plan (ACS §52, §66)

Backing regions and their overlays (§66.1 map; §66.4 reasons):

- `S->pool` — one region, chunk-grown (A_CHUNK0..A_CHUNKMAX), bump+class
  free lists. All slot objects 16..2048B. Live range: state lifetime.
  Overlays: sequential phases reuse freed class slots (§57.1).
- `S->bigs` list — separately malloc'd objects ≥ A_BIGMIN (reason: size
  variance defeats class pooling; §63.2 bounded variable region).
- `S->strtab` — intern table; strings live in the pool (header+bytes in
  one slot — no separate char arrays; §59.1).
- `S->gray` — GC worklist, reused across cycles.
- per-coroutine `stack` + `frame` arrays — the only per-execution-domain
  workspaces (§55.1: one per simultaneous execution).
- `S->cframe` — ONE C-frame scratch, shared by all library calls (§55.2,
  caller-owned; not per-module).

Unreused storage report (§66.4): table `apart/hpart` are separately grown
because the GCTable header must stay address-stable (pointer identity,
§45.5); coro stack/frame arrays likewise grow-in-place (identity + C23
realloc rules). No other non-reuse reasons exist in wave 1.

## 3. Wave-1 acceptance

- `acslua` builds with `make` (gcc -std=c2x -Wall -Wextra -Werror).
- Runs a hello-world chunk end-to-end with correct output.
- No allocation outside agc.c; no object ≥ A_BIGMIN in pool classes.
- Storage map above matches `nm`/size report for BSS+data symbols.

## 4. Later waves (not in wave 1)

Wave 2: Lean 4 formalization of the VM core + Z3 SMT checks; differential
testing vs Lua 5.4 reference. Wave 3: 5 review agents audit vs ACS 1.0
§1-67; fix every finding. Then benchmarks (LuaJIT/Lua/CPython/PyPy),
1KB gate, §66 artifacts (storage map docs, lifetime map, overlay map,
unreused report) generated from real binaries, CI workflow.
