# ACS: Extreme Memory and Execution Efficiency Standard

**Version:** 0.9 Draft  
**Classification:** Mandatory Engineering Standard  
**Language:** ISO C23  
**Normative Standard:** ISO/IEC 9899:2024  
**Scope:** All source files, translation units, functions, modules, libraries, generated code, architecture interfaces, and production executables.

---

# 15. Fundamental Optimization Requirements

## 15.1 Governing Objective

Every implementation SHALL achieve the lowest practical memory consumption and execution cost while preserving complete correctness.

Performance and memory consumption are independent optimization dimensions. Neither SHALL be sacrificed without an explicitly established engineering justification.

The primary memory objective SHALL be to minimize the amount of distinct physical storage required by the program through elimination, lifetime overlap, storage overlay, in-place processing, and repeated reuse.

The primary execution objective SHALL be to minimize the work required to produce the required result.

A numerical quota is a constraint check, not an optimization method. Assigning a smaller quota, changing a limit, or declaring a module compliant SHALL NOT count as memory optimization.

The selected implementation SHALL minimize simultaneously live storage and unnecessary memory traffic. An implementation that retains separate storage for objects whose lifetimes do not overlap SHALL be rejected when safe storage overlay is practical.

## 15.2 Mandatory Optimization Priorities

Every implementation SHALL prioritize:

1. Elimination of unnecessary data and computation.
2. Minimum valid object representation.
3. Minimum object lifetime.
4. Minimum allocation and allocator overhead.
5. Minimum memory copying and movement.
6. Maximum practical memory locality.
7. Minimum algorithmic complexity.
8. Minimum unnecessary instruction execution.
9. Maximum useful instruction-level and data-level parallelism.
10. Minimum executable size consistent with execution requirements.

Optimization SHALL be applied to the entire operation, not individual source expressions in isolation.

## 15.3 Storage Reuse Is the Required Method

ACS SHALL NOT treat per-module byte quotas as the method of memory optimization.

Before adding a new buffer, array, object pool, cache, temporary, or allocation, the implementation SHALL first determine whether existing storage can be reused safely.

The implementation SHALL minimize the maximum amount of storage whose lifetimes overlap. It SHALL NOT sum the storage of mutually exclusive operations when those operations can share one correctly aligned storage region.

A memory report is evidence of what the program consumes. It is not a substitute for an architecture that reuses storage.

Platform capacity and hard execution-context stack limits SHALL still be verified. Such limits SHALL not be used to justify retaining avoidable duplicate storage.

---

# 16. Memory Minimization

## 16.1 Elimination and Reuse Before Compression

Memory SHALL first be reduced by eliminating unnecessary storage and reusing storage whose previous contents are dead.

The following sequence is mandatory before introducing additional storage:

1. Remove objects that are never read or whose results are unnecessary.
2. Remove duplicate representations of existing information.
3. Recompute inexpensive derived values instead of retaining them.
4. Shorten object lifetimes.
5. Perform the operation in place when valid.
6. Reuse an existing buffer after its final use.
7. Overlay mutually exclusive temporary objects.
8. Reuse pool slots and place free-list metadata inside unused slots where practical.
9. Reuse one workspace across sequential phases.
10. Reduce representation size only after eliminating and reusing storage.
11. Reconsider the algorithm if it still requires unnecessary simultaneous data.

Shrinking an unnecessary object is inferior to eliminating it. Allocating a second temporary buffer is inferior to proving that the first buffer can be reused.

## 16.2 Object Lifetime

Every object SHALL have the shortest lifetime consistent with its function.

Objects SHALL NOT remain allocated after their final required use.

Temporary objects SHALL be scoped to the smallest region in which they are necessary.

Intermediate results SHALL NOT be retained when recomputation is cheaper than the memory required to preserve them.

Persistent storage SHALL require an identifiable lifetime requirement.

Objects SHALL NOT be made static merely to avoid stack consumption.

## 16.3 Object Count

Every module SHALL account for the number of simultaneously live objects.

The following practices SHALL be avoided:

- Maintaining duplicate copies of the same data.
- Retaining obsolete intermediate results.
- Keeping completed requests in memory unnecessarily.
- Maintaining unused capacity without a demonstrated requirement.
- Storing values that can be derived cheaply.
- Allocating separate objects for data that can share a valid bounded representation.

Object count SHALL be included in memory analysis.

## 16.4 Memory Accounting Is Verification, Not Optimization

Memory accounting SHALL expose the actual physical storage used by the implementation. It SHALL NOT be used as a replacement for storage reuse.

Accounting SHALL include payload, padding, alignment, allocator metadata, unused pool slots, temporary workspace, stack frames, thread-local storage, runtime buffers, and dependency-owned storage.

A linker map and compiler layout reports SHALL identify static placement and object sizes. Peak simultaneous storage SHALL be calculated from object lifetimes and verified under the maximum supported concurrency.

The preferred result is not a module that fits an arbitrary quota. It is an implementation that requires fewer distinct bytes because mutually exclusive lifetimes share the same storage.

---

# 17. Type and Representation Optimization

## 17.1 Integer Storage

Integer objects SHALL use the smallest valid storage representation that satisfies their documented mathematical range and interface requirements.

Engineers SHALL determine the actual range before selecting a type.

The type `int` SHALL NOT be used automatically for every integer variable.

The type `long` SHALL NOT be selected automatically merely because it is wider on a particular implementation.

The type `long long` SHALL NOT be used when a narrower type fully satisfies the requirement and the wider representation provides no measured advantage.

The following selection procedure SHALL be followed:

| Requirement | Preferred investigation |
|---|---|
| Boolean state | `bool` |
| Small nonnegative counter | `uint8_t` or `uint16_t` |
| Bounded identifier | Smallest valid unsigned integer type |
| Fixed-width protocol value | Exact-width integer type |
| Object size | `size_t` |
| Pointer difference | `ptrdiff_t` |
| Large arithmetic value | Appropriate 32-bit or 64-bit type |
| Native computational index | Target-appropriate arithmetic type |

Exact-width types SHALL only be assumed available when the implementation provides them.

The resulting storage size SHALL be verified using `sizeof`.

## 17.2 Storage Width Versus Computation Width

Storage optimization SHALL NOT automatically dictate computation type.

Small integer objects SHALL use an appropriate computation type when promotion to that type improves execution efficiency.

Example:

```c
#include <stdint.h>
#include <stdbool.h>

struct counter {
    uint16_t value;
};

static bool counter_increment(struct counter *counter)
{
    unsigned int next = counter->value;

    if (next >= UINT16_MAX) {
        return false;
    }

    counter->value = (uint16_t)(next + 1u);
    return true;
}
```

The stored representation remains compact while the intermediate calculation uses a suitable arithmetic type.

Narrowing conversions SHALL be validated.

Repeated conversions inside hot loops SHALL be eliminated where practical.

## 17.3 Signedness

Unsigned types SHALL be preferred for values that are inherently nonnegative and for explicitly defined modular arithmetic.

Signed types SHALL be used when negative values are part of the mathematical domain.

Signed overflow SHALL never be relied upon.

Implicit signed-to-unsigned conversions SHALL NOT be used to conceal invalid ranges.

Integer promotions SHALL be considered whenever narrow integer types participate in arithmetic or bitwise operations.

## 17.4 Boolean Storage

A single Boolean variable SHALL ordinarily use `bool`.

Large Boolean collections SHALL use bitsets when reducing storage materially benefits the application.

Example:

```c
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define BIT_COUNT 65536u
#define WORD_BITS 64u
#define WORD_COUNT ((BIT_COUNT + WORD_BITS - 1u) / WORD_BITS)

static uint64_t bits[WORD_COUNT];

static bool bit_get(size_t index)
{
    const size_t word = index / WORD_BITS;
    const unsigned int shift =
        (unsigned int)(index % WORD_BITS);

    return ((bits[word] >> shift) & UINT64_C(1)) != 0;
}
```

For large collections, this reduces payload storage from one byte per value to one bit per value when using eight-bit bytes.

Bitsets SHALL be preferred when the access pattern is compatible with word-oriented operations.

Separate Boolean storage SHALL be retained when independent access, atomicity, or object-address requirements justify it.

## 17.5 Floating-Point Storage

Floating-point storage SHALL use the minimum precision that satisfies the application's documented numerical error requirements.

The following rules apply:

- `float` SHALL be evaluated before selecting `double`.
- `double` SHALL be used when the required precision or numerical stability demands it.
- `long double` SHALL require a documented numerical justification.
- Intermediate precision SHALL be evaluated separately from stored precision.
- Floating-point error accumulation SHALL be analyzed.
- Numerical stability SHALL NOT be sacrificed for a smaller representation.
- Fixed-point arithmetic MAY replace floating-point arithmetic when the value domain is bounded and all error and overflow conditions are proven.

Reduced-precision storage SHALL be considered separately from arithmetic precision.

## 17.6 Derived Values

Derived values SHALL NOT be stored automatically.

A field SHALL only be cached when its repeated recomputation costs more than the memory and maintenance overhead of retaining it.

For each cached field, the engineer SHALL determine:

- Bytes added per object.
- Number of simultaneously stored objects.
- Number of reads.
- Number of updates.
- Cost of recomputation.
- Cost of keeping the cached value consistent.

Duplicate information SHALL be removed when its storage cost exceeds its computational benefit.

---

# 18. Structure Layout Optimization

## 18.1 Mandatory Structure Analysis

Every structure used in a large collection, communication interface, or performance-critical operation SHALL have its layout inspected.

The analysis SHALL include:

- `sizeof`.
- `alignof`.
- `offsetof`.
- Member sizes.
- Member alignments.
- Internal padding.
- Trailing padding.
- Total collection footprint.

Example:

```c
#include <stddef.h>
#include <stdint.h>

struct record {
    uint64_t timestamp;
    uint16_t count;
    uint8_t state;
    uint8_t flags;
};

static_assert(sizeof(struct record) <= 16,
              "record exceeds the required target layout");
```

The assertion SHALL only be used when the target ABI explicitly requires that limit.

## 18.2 Member Ordering

Structure members SHALL be ordered to minimize padding while preserving valid interface and access requirements.

Members with larger alignment requirements SHOULD generally be placed before smaller-alignment members.

Example:

```c
struct inefficient {
    uint8_t state;
    uint64_t timestamp;
    uint16_t count;
    uint8_t flags;
};

struct compact {
    uint64_t timestamp;
    uint16_t count;
    uint8_t state;
    uint8_t flags;
};
```

The actual memory improvement SHALL be verified for each target.

When structures appear in large arrays, even small per-object improvements SHALL be calculated across the complete collection.

## 18.3 Hot and Cold Data

Frequently accessed fields SHALL be separated from large infrequently accessed fields when doing so reduces cache traffic and working-set size.

Example:

```c
#include <stdint.h>

struct entity_hot {
    uint32_t identifier;
    uint16_t state;
    uint16_t flags;
};

struct entity_cold {
    char diagnostic_message[256];
};
```

A routine that processes identifiers and states SHALL NOT be forced to traverse diagnostic payloads that it does not use.

Optional payloads SHALL NOT be embedded in every object when separate storage consumes less total memory.

## 18.4 Padding

Packed structures SHALL NOT be used as the default mechanism for reducing memory consumption.

The preferred procedure is:

1. Reorder structure members.
2. Remove redundant fields.
3. Narrow fields whose ranges permit it.
4. Separate optional payloads.
5. Evaluate alternate collection layouts.
6. Verify the resulting object size.

Packed layouts SHALL only be used within a documented platform interface where access alignment and ABI requirements are explicitly satisfied.

## 18.5 Structure Copying

Large structure copies SHALL be eliminated where ownership or lifetime permits.

Functions SHOULD receive a pointer to large immutable objects rather than unnecessarily copying the entire object.

Small structures MAY be passed by value when the target ABI handles them efficiently.

The decision SHALL be based on generated code and measured execution.

---

# 19. Data-Oriented Design

## 19.1 Contiguous Storage

Homogeneous collections SHALL use contiguous storage by default.

Arrays SHALL be preferred over linked structures when the workload primarily involves iteration, indexed access, or predictable collection capacity.

The following representations SHALL be evaluated before selecting individually allocated nodes:

1. Fixed-capacity arrays.
2. Dynamic contiguous arrays.
3. Index-based pools.
4. Ring buffers.
5. Compact sorted arrays.
6. Individually allocated linked objects.

The selected representation SHALL account for payload size, metadata, allocator overhead, cache locality, and update frequency.

## 19.2 Array of Structures

An array of structures SHALL be used when operations usually consume most members of each record together.

Example:

```c
struct particle {
    float x;
    float y;
    float z;
    float mass;
};

struct particle particles[1024];
```

This representation provides contiguous complete records.

## 19.3 Structure of Arrays

A structure of arrays SHALL be evaluated when operations repeatedly process one or a few fields across many records.

Example:

```c
struct particle_arrays {
    float x[1024];
    float y[1024];
    float z[1024];
    float mass[1024];
};
```

This layout permits contiguous access to individual attributes and may improve SIMD processing.

The engineer SHALL compare both forms when the data collection is large enough for layout to affect memory behavior.

## 19.4 Hybrid Layouts

A hybrid layout SHALL be used when groups of fields have distinct access frequencies.

Frequently accessed fields SHALL be colocated.

Infrequently accessed fields SHALL not inflate the active working set.

Hybrid designs SHALL be benchmarked against ordinary array-of-structures and structure-of-arrays layouts.

## 19.5 Index-Based References

For objects stored in a bounded contiguous pool, integer indices SHOULD replace stored pointers when this reduces reference storage.

Index width SHALL accommodate the maximum capacity and invalid-index representation.

All index accesses SHALL be bounds-validated.

A stale index SHALL NOT silently resolve to an unrelated object.

Generational handles SHALL be considered when objects can be destroyed and reused while references remain outstanding.

---

# 20. Allocation Minimization

## 20.1 Default Policy

Dynamic allocation SHALL NOT occur automatically during ordinary computational execution.

When capacity is predictable, storage SHALL be reserved within explicit bounds.

When objects share a lifetime, arena allocation SHALL be preferred over individual allocation when it reduces overhead.

When many objects have identical size and lifetime characteristics, fixed-size pools SHALL be evaluated.

General-purpose allocation SHALL only be used when the required lifetime and capacity behavior cannot be adequately served by bounded alternatives.

## 20.2 Allocation-Free Hot Paths

Performance-critical routines SHALL have zero dynamic allocations during steady-state execution unless a documented requirement makes allocation necessary.

Unexpected allocations SHALL constitute a performance regression.

Allocation frequency SHALL be measured per operation.

Temporary buffers SHALL be reused whenever their lifetimes do not overlap.

## 20.3 Arena Allocation

An arena SHALL:

- Own a bounded memory region.
- Maintain a validated allocation position.
- Satisfy each object's alignment requirement.
- Reject arithmetic overflow.
- Reject capacity exhaustion.
- Define object lifetimes.
- Provide deterministic exhaustion behavior.

An arena SHALL be released as a whole when all objects within its lifetime are no longer required.

## 20.4 Fixed-Size Pools

Fixed-size pools SHALL be evaluated for repeated allocation of similarly sized objects.

Pool metadata SHALL be minimized.

Free lists SHOULD use indices rather than full pointers when the index representation reduces metadata and remains safe.

Double release and invalid release SHALL be detected.

Allocation and release operations SHALL have bounded execution time.

## 20.5 Dynamic Collection Growth

Dynamic arrays SHALL use explicit maximum capacities.

Growth strategies SHALL be selected from actual workload and memory constraints.

Excessive over-allocation SHALL be prohibited.

Repeated small reallocations SHALL be eliminated.

The memory required during growth SHALL account for possible simultaneous existence of both old and new allocations.

A collection SHALL NOT require more simultaneous storage during reallocation than the target can provide. The growth algorithm SHALL account for the old and replacement regions coexisting.

## 20.6 Allocation Arithmetic

Every allocation-size calculation SHALL be checked for overflow.

C23 checked arithmetic SHALL be used where supported.

Example:

```c
#include <stddef.h>
#include <stdckdint.h>
#include <stdlib.h>

static void *allocate_array(
    size_t count,
    size_t element_size
)
{
    size_t total;

    if (count == 0u || element_size == 0u) {
        return NULL;
    }

    if (ckd_mul(&total, count, element_size)) {
        return NULL;
    }

    return malloc(total);
}
```

Allocation failure SHALL not leave partially initialized objects visible to other modules.

---

# 21. Stack Minimization

## 21.1 Stack Capacity Analysis

Every execution context SHALL have a statically or experimentally established maximum stack requirement that fits the target execution environment.

Stack consumption SHALL be analyzed using:

- Function frame sizes.
- Maximum call depth.
- Interrupt nesting.
- Compiler-generated temporary storage.
- ABI requirements.
- Runtime requirements.

## 21.2 Automatic Storage

Small, short-lived automatic objects SHOULD use automatic storage.

Large local arrays SHALL NOT be placed on the stack when their size creates an unacceptable frame.

Unnecessary local copies SHALL be eliminated.

Temporary objects SHALL have the narrowest practical scope.

Variable-length arrays, recursion, and unbounded stack allocation SHALL be prohibited.

## 21.3 Stack Frame Reduction

Large intermediate objects SHALL be replaced with:

- Direct output operations.
- Caller-owned workspaces.
- Reusable bounded scratch storage.
- Smaller temporary representations.

A workspace SHALL only be reused when its prior contents are no longer required and ownership is exclusive.

## 21.4 Compiler Verification

Per-function stack reports SHALL be generated for production builds where supported.

Call-graph analysis SHALL establish maximum simultaneous stack use.

A small individual function frame SHALL NOT be accepted as evidence of a safe total call stack.

---

# 22. Memory Access and Copy Reduction

## 22.1 Zero-Copy Processing

Data SHALL be processed in place whenever:

- The input remains valid.
- Mutation is permitted.
- Ownership is established.
- No later operation requires the original contents.
- The resulting aliasing behavior is valid.

Where mutation is prohibited, borrowed pointer-and-length views SHOULD be used rather than unnecessary copies.

## 22.2 Copy Reduction

Before any large copy, the implementation SHALL establish why both representations must exist simultaneously.

The preferred alternatives are:

- Direct processing of the source.
- Ownership transfer.
- Buffer reuse.
- In-place transformation.
- Bounded views.
- Smaller intermediate representations.

A memory copy SHALL never exist merely to make an interface convenient when an equally safe interface can avoid it.

## 22.3 Standard Memory Functions

Optimized standard memory functions SHALL be preferred over hand-written byte loops until measurement establishes a real advantage.

`memcpy` SHALL be used when non-overlap is guaranteed.

`memmove` SHALL be used when overlap is possible.

The selected function SHALL have a validated length.

Structure padding SHALL not be interpreted as meaningful serialized data.

## 22.4 Memory Initialization

Objects SHALL be initialized before being read.

However, memory SHALL NOT be repeatedly cleared when every affected byte is overwritten with a valid value before its next read.

Partial initialization SHALL cover every byte or member that can be read.

Security-sensitive erasure SHALL use an operation with guaranteed clearing semantics.

---

# 23. Cache and Locality Engineering

## 23.1 Sequential Traversal

Contiguous sequential traversal SHALL be preferred when the algorithm permits it.

Random access SHALL be eliminated where a sequential representation can satisfy the same requirements.

Pointer chasing SHALL be minimized.

Hot data SHALL be placed in a compact working set.

## 23.2 Working-Set Size

Every computationally intensive routine SHALL have an estimated working-set size.

The estimate SHALL include all simultaneously accessed arrays, tables, metadata, and temporary buffers.

A working set exceeding the relevant cache capacity SHALL be investigated.

Data structures SHALL not retain unrelated cold fields in frequently traversed records when separating them reduces cache traffic.

## 23.3 Cache Blocking

Large multidimensional operations SHALL use cache blocking when it improves reuse.

Block dimensions SHALL be selected based on:

- Element size.
- Number of active arrays.
- Cache capacity.
- Alignment.
- Access order.
- Concurrent working sets.

The implementation SHALL benchmark multiple block dimensions.

An arbitrary tile size SHALL not be accepted as an optimization rationale.

## 23.4 Translation Lookaside Buffer

Large scattered memory structures SHALL be evaluated for translation lookaside buffer pressure.

Reducing the number of independently accessed memory regions SHOULD be preferred when it improves locality and reduces address translation overhead.

Memory pools and contiguous arrays SHALL be evaluated before many separate allocations.

## 23.5 Alignment

Natural alignment SHALL always be respected.

Additional alignment SHALL be applied only when it benefits the target architecture or a verified vector implementation.

Alignment padding SHALL be included in memory accounting.

Cache-line padding SHALL only be introduced when false sharing has been demonstrated.

---

# 24. Algorithmic Execution Efficiency

## 24.1 Complexity Requirements

Every significant algorithm SHALL specify:

- Worst-case time complexity.
- Average-case time complexity where relevant.
- Auxiliary space complexity.
- Maximum input size.
- Maximum iteration count.
- Maximum allocation count.
- Maximum recursion depth, which SHALL be zero under ACS.

Algorithms with avoidable quadratic or higher-order complexity SHALL be replaced when a more efficient algorithm meets the same semantic requirements.

A lower-complexity algorithm SHALL not be rejected merely because its implementation requires more source code.

## 24.2 Repeated Work

The implementation SHALL eliminate:

- Repeated parsing of unchanged input.
- Repeated normalization.
- Repeated conversion.
- Repeated full-buffer scanning.
- Repeated calculation of loop-invariant values.
- Repeated searching for already validated data.
- Repeated sorting of unchanged collections.
- Redundant memory initialization.
- Redundant validation of already established immutable invariants.

Cached results SHALL have explicit invalidation rules.

## 24.3 Lookup Strategy

Search algorithms SHALL be selected according to collection size and update frequency.

For small arrays, linear search SHALL be benchmarked before adding index metadata.

For large sorted collections, binary search SHALL be evaluated.

For repeated membership checks, bitsets or indexed representations SHALL be evaluated where the value domain permits them.

For hash tables, memory overhead, load factor, collision behavior, and resize cost SHALL be included in the analysis.

## 24.4 Sorting

Sorting SHALL not be repeated when input ordering has not changed.

When data is frequently queried in a particular order, maintaining the necessary order during updates SHALL be evaluated against full repeated sorting.

Auxiliary sorting memory SHALL be included in peak memory calculations.

## 24.5 Data Reuse

Values used repeatedly SHALL be retained when retaining them costs less than recomputing them.

Values used only once SHALL not be cached without a demonstrated benefit.

The frequency of reuse SHALL be measured or established by workload analysis.

---

# 25. Loop Optimization

## 25.1 Loop Structure

Hot loops SHALL have:

- Simple bounds.
- Predictable access patterns.
- Validated input ranges.
- Minimum necessary work per iteration.
- Minimum necessary memory traffic.
- No unnecessary allocation.
- No unnecessary function dispatch.
- No redundant conversions.

A contiguous array loop SHALL be the default representation when applicable.

## 25.2 Loop Invariant Code Motion

Expressions whose inputs remain unchanged across iterations SHALL be moved outside the loop when the compiler does not already perform the transformation.

Example:

```c
const size_t end = start + count;

for (size_t i = start; i < end; ++i) {
    process(items[i]);
}
```

The calculation of `end` SHALL be validated before the loop.

## 25.3 Loop Fusion

Adjacent loops SHALL be fused when the intermediate representation is not required elsewhere.

Example:

Before:

```c
for (size_t i = 0; i < count; ++i) {
    temporary[i] = input[i] * scale;
}

for (size_t i = 0; i < count; ++i) {
    output[i] = temporary[i] + offset;
}
```

After:

```c
for (size_t i = 0; i < count; ++i) {
    output[i] = input[i] * scale + offset;
}
```

This removes the temporary array and one traversal.

The transformation SHALL preserve numerical semantics, including floating-point requirements.

## 25.4 Loop Fission

Loop fission SHALL be used when separating independent operations reduces register pressure, improves vectorization, or improves locality enough to offset the additional traversal.

## 25.5 Manual Unrolling

Manual loop unrolling SHALL NOT be used as a default technique.

Before unrolling, the engineer SHALL inspect compiler unrolling and vectorization reports.

Manual unrolling SHALL be accepted only when the resulting code provides a reproducible performance benefit without unacceptable binary growth.

## 25.6 Iteration Bounds

Loop bounds SHALL be validated and calculated without overflow.

Repeated bound calculation SHALL be eliminated when the value is invariant.

Iteration counts SHALL be bounded.

No loop SHALL rely on signed integer overflow for termination.

---

# 26. CPU Execution Optimization

## 26.1 Branch Behavior

Branches SHALL be evaluated according to their actual predictability and execution frequency.

Branchless code SHALL not automatically be preferred.

The implementation SHALL compare:

- Branch prediction cost.
- Additional arithmetic.
- Additional memory accesses.
- Register pressure.
- Generated instruction count.
- Input distribution.

An unpredictable branch may justify a branchless implementation.

A predictable branch may be cheaper than multiple unconditional operations.

## 26.2 Division and Modulo

Variable division and remainder operations SHALL be identified in hot paths.

The implementation SHALL first investigate:

- Moving the operation outside the loop.
- Reusing a previously computed result.
- Using a constant divisor.
- Selecting an algorithm that naturally avoids the operation.
- Using an applicable power-of-two representation.

Manual division replacements SHALL preserve the complete required mathematical behavior.

## 26.3 Function Dispatch

Indirect function calls SHALL be evaluated in hot paths.

When the possible implementation is statically known, unnecessary runtime dispatch SHALL be removed.

However, specialization SHALL not introduce disproportionate code duplication.

## 26.4 Computation Versus Storage

An implementation SHALL compare storing a derived result against recomputing it.

A lookup table SHALL only replace computation when its total memory and cache costs are justified.

A cached value SHALL not be retained when its update and invalidation costs exceed its computational benefit.

---

# 27. Function and Interface Optimization

## 27.1 Parameter Passing

Small scalar arguments SHOULD be passed by value.

Large read-only objects SHOULD generally be passed by pointer.

Large mutable objects SHALL use documented ownership or borrowing contracts.

The implementation SHALL avoid copying complete structures merely to pass a small subset of their fields.

## 27.2 Pointer and Length Interfaces

Variable-length memory interfaces SHALL carry an explicit element count or byte count.

C23 array parameter `static` contracts MAY be used when callers guarantee the required minimum size.

```c
void transform(
    size_t count,
    const float input[static count],
    float output[static count],
    float scale
);
```

The function SHALL not assume that an external pointer is valid merely because its length parameter is nonzero.

## 27.3 Restrict

`restrict` SHALL be considered on performance-critical pointer interfaces when the required non-aliasing contract is true.

Incorrect use SHALL be treated as undefined behavior.

## 27.4 Function Boundaries

Functions SHALL not be divided into excessive tiny calls when measurable call overhead is avoidable.

Functions SHALL not be combined into enormous routines that create excessive code size, register pressure, or instruction-cache pressure.

Inlining SHALL be determined using generated code and benchmark evidence.

## 27.5 Error Handling

Error paths SHALL not impose unnecessary work on the successful hot path.

Validation SHALL occur at appropriate interface boundaries.

Once an immutable invariant has been successfully established, redundant repeated validation SHALL be removed when the contract guarantees that the invariant remains valid.

Errors SHALL remain explicitly handled.

---

# 28. SIMD and Instruction-Level Optimization

## 28.1 Vectorization

Independent data-processing loops SHALL be written in forms that permit compiler vectorization.

The preferred approach is:

- Contiguous data.
- Independent loop iterations.
- Appropriate scalar types.
- Valid non-aliasing contracts.
- Minimal loop-carried dependencies.
- Simple iteration bounds.

Compiler vectorization reports SHALL be inspected for important loops.

## 28.2 Missed Vectorization

Every missed vectorization opportunity in a critical loop SHALL have an identified reason.

The engineer SHALL determine whether the cause is:

- Potential aliasing.
- Loop-carried dependencies.
- Irregular memory access.
- Unsupported operations.
- Misalignment.
- Unclear iteration bounds.
- Numerical semantics.

The code SHALL be restructured only when the resulting implementation preserves correctness and improves the actual workload.

## 28.3 SIMD Implementations

Architecture-specific SIMD implementations SHALL have a correct fallback wherever practical.

Vector implementations SHALL handle incomplete final blocks without reading outside valid memory.

SIMD dispatch overhead SHALL be measured for small inputs.

Manual vector intrinsics SHALL not be introduced merely because a processor supports them.

## 28.4 Instruction Selection

The resulting instructions SHALL be inspected for computationally significant routines.

Unnecessary conversions, redundant loads, repeated address calculations, excessive spills, and avoidable function calls SHALL be investigated.

Instruction count SHALL be considered alongside latency, memory stalls, and dependency chains.

---

# 29. Compiler Optimization Policy

## 29.1 Baseline

Production builds SHALL begin with a documented optimizing configuration.

The project SHALL compare relevant optimization configurations rather than automatically selecting the most aggressive option.

| Configuration | Evaluation objective |
|---|---|
| `-O2` | General performance baseline |
| `-O3` | Execution throughput |
| `-Os` | Executable size under performance constraints |
| `-Oz` | Minimum executable size where supported |

`-Ofast` SHALL be prohibited in strict ACS builds.

Compiler target flags SHALL identify the minimum supported deployment architecture.

Generic portability builds SHALL not require undocumented local CPU features.

## 29.2 Compiler Reports

Compiler optimization reports SHALL be generated for critical routines.

GCC configurations SHOULD include:

```sh
-fstack-usage
-fopt-info-vec-optimized
-fopt-info-vec-missed
```

Clang configurations SHOULD include:

```sh
-Rpass=loop-vectorize
-Rpass-missed=loop-vectorize
-Rpass-analysis=loop-vectorize
```

Stack reports and missed optimization reports SHALL be reviewed.

## 29.3 Link-Time Optimization

Link-time optimization SHALL be evaluated for production builds.

The evaluation SHALL include:

- Execution time.
- Peak memory.
- Executable size.
- Static data size.
- Compilation and linking costs.
- Public interface requirements.

LTO SHALL not automatically be enabled if its effects violate resource objectives.

## 29.4 Profile-Guided Optimization

Profile-guided optimization MAY be used when representative workload data exists.

Training workloads SHALL include realistic input sizes and execution distributions.

The resulting executable SHALL be validated against workloads not used to create the profile.

## 29.5 Generated Code

Source-level appearances SHALL not be treated as proof of optimization.

For critical routines, the generated object code SHALL be inspected for:

- Unexpected calls.
- Redundant instructions.
- Unnecessary memory loads.
- Unnecessary memory stores.
- Stack spills.
- Missed vectorization.
- Excessive register pressure.
- Unexpected code duplication.
- Unnecessary branches.
- Unnecessary runtime checks.

---

# 30. Standard Library Performance Rules

Standard-library facilities SHALL be selected according to their exact behavior and resource cost.

The existence of a standard-library function SHALL not justify its use in a hot path.

## 30.1 Memory Operations

Optimized standard memory routines SHALL be preferred over hand-written replacements until measurement establishes an advantage.

`memcpy` SHALL be used when overlap is impossible.

`memmove` SHALL be used when overlap is possible.

`memcmp` SHALL not be used to compare structures semantically when padding or representation differences matter.

`memset` SHALL not be used to establish semantic values unless the required object representations are guaranteed.

## 30.2 String Operations

Unbounded string operations SHALL be prohibited.

String lengths SHALL be retained when repeated full-string scans are more expensive than the storage required to maintain the length.

Repeated immutable strings SHOULD share existing read-only storage.

String conversions SHALL avoid intermediate copies.

Parsing SHALL operate on bounded input.

## 30.3 Formatting and Logging

Formatted output SHALL be prohibited in computational hot paths unless explicitly required.

Large formatting libraries SHALL not be linked into targets that do not require them.

Diagnostic formatting SHALL be separated from production computation.

Disabled logging SHALL not continue evaluating expensive formatting arguments.

## 30.4 Standard Input and Output

Input and output operations SHALL use explicitly bounded buffers.

Unnecessary buffering layers SHALL be eliminated.

Data SHALL not be copied repeatedly between buffers without a documented requirement.

## 30.5 Library Allocation

Library functions with hidden allocation SHALL not be used in allocation-free hot paths unless their allocation behavior is verified, bounded, and included in the storage map.

Library state, locale behavior, synchronization overhead, and error behavior SHALL be documented when they materially affect resource consumption.

---

# 31. Concurrency Resource Optimization

## 31.1 Thread Count

Thread counts SHALL be bounded.

Additional threads SHALL not be introduced when their stack usage, scheduling overhead, synchronization cost, and memory duplication exceed their throughput benefit.

## 31.2 Shared Memory

Shared objects SHALL be immutable wherever mutation is unnecessary.

Independent work SHALL use independent storage where this avoids synchronization.

Shared scratch buffers SHALL not be used concurrently without explicit ownership.

## 31.3 Atomics

Atomic operations SHALL use the weakest memory ordering that correctly satisfies the required synchronization contract.

Stronger ordering SHALL not be introduced without a demonstrated requirement.

Relaxed ordering SHALL not be used to replace necessary synchronization.

## 31.4 False Sharing

False sharing SHALL be evaluated in frequently updated concurrent data structures.

Cache-line separation SHALL only be introduced when measured contention justifies the additional memory.

## 31.5 Thread Pools

When workloads repeatedly create short-lived workers, bounded worker pools SHALL be evaluated.

Thread creation cost, per-thread stack use, synchronization, and idle resource consumption SHALL be included.

## 31.6 Queues

Queues SHALL use bounded storage.

Ring buffers SHOULD be used for bounded producer-consumer workloads when their access and synchronization requirements are satisfied.

Overflow behavior SHALL be explicit.

Queue capacity SHALL be selected using maximum workload requirements rather than arbitrary over-allocation.

---

# 32. Benchmarking and Measurement Enforcement

## 32.1 Mandatory Baselines

Every performance-critical component SHALL maintain a reproducible baseline.

The baseline SHALL record:

- Compiler.
- Compiler version.
- Compilation flags.
- Target architecture.
- ABI.
- Input data.
- Input distribution.
- Initialization conditions.
- Execution time.
- Throughput.
- Stack usage.
- Peak memory.
- Allocation count.
- Binary size.

## 32.2 Benchmark Comparability

Baseline and candidate implementations SHALL use equivalent functionality.

They SHALL use identical workloads, inputs, compiler configurations, and measurement conditions.

Benchmark results SHALL include repeated samples and measurement variability.

A faster result SHALL not be accepted when the candidate performs less work.

## 32.3 Performance Counters

Where supported, critical routines SHOULD be evaluated using:

- Processor cycles.
- Retired instructions.
- Cache misses.
- Branch mispredictions.
- Memory bandwidth.
- TLB misses.
- Context switches.
- Synchronization contention.

Performance explanations SHALL be consistent with the available measurements.

## 32.4 Regression Gates

Each project SHALL specify numerical regression thresholds before benchmarking.

A candidate exceeding an approved regression threshold SHALL fail the performance gate.

Memory regressions SHALL be detected independently from execution regressions.

Average execution time SHALL not replace worst-case timing analysis in deadline-constrained systems.

## 32.5 Optimization Proof

Every major optimization SHALL provide:

- Original implementation.
- Replacement implementation.
- Memory comparison.
- Execution comparison.
- Complexity comparison.
- Relevant generated-code inspection.
- Correctness verification.
- Explanation of the selected trade-off.

Unmeasured performance claims SHALL not be accepted.

---

# 33. Final Implementation Requirements

Every production implementation SHALL satisfy the following conditions:

**Memory**

- No unnecessary objects.
- No unnecessary duplicate data.
- No unnecessarily wide storage.
- No excessive padding.
- No unnecessary pointer indirection.
- No unnecessary allocation.
- No unnecessary temporary buffers.
- No unnecessary copying.
- No unbounded memory growth.
- No unbounded stack consumption.
- No unexplained peak-memory increase.
- No unaccounted allocator metadata.

**Execution**

- No avoidable high-complexity algorithms.
- No repeated invariant computation.
- No unnecessary traversal.
- No unnecessary parsing.
- No unnecessary conversion.
- No unnecessary function dispatch.
- No unnecessary memory initialization.
- No unnecessary synchronization.
- No unjustified branchless transformations.
- No unjustified manual unrolling.
- No unjustified assembly.
- No unexplained execution-time regression.

**Verification**

- Actual object layouts inspected.
- Object lifetimes and overlap analyzed.
- Mutually exclusive temporary storage overlaid.
- Scratch buffers reused across sequential phases.
- In-place processing used where valid.
- Allocation behavior measured.
- Stack usage verified.
- Important loops analyzed.
- Compiler optimization reports reviewed.
- Critical generated code inspected.
- Benchmarks reproducible.
- No avoidable duplicate live storage remains.

No implementation SHALL be accepted when a demonstrably superior valid implementation exists within the evaluated design space and the selected implementation violates the project's resource objectives.

**Final principle: Every byte must justify its existence. Every executed operation must justify its cost.**

---


# 34. Absolute Storage-Reuse Doctrine

This section is the controlling memory-engineering policy. It supersedes any weaker statement elsewhere in ACS that merely asks an engineer to reduce allocation or measure consumption.

## 34.1 Reuse Before Reservation

A module SHALL NOT reserve, allocate, declare, or retain a second storage region for temporary work until it has established that existing storage cannot be reused safely.

A new buffer SHALL require proof that at least one of the following is true:

- The old and new data must exist simultaneously.
- The operation is genuinely concurrent or reentrant.
- The algorithm requires independent source and destination representations.
- The external interface requires the original representation to remain unchanged.
- Reusing the existing storage would violate object lifetime, effective-type, alignment, aliasing, synchronization, or correctness requirements.

Convenience, simpler local reasoning, presumed future use, or coding style SHALL NOT justify duplicate storage.

## 34.2 One Physical Region, Many Sequential Uses

Sequential phases SHALL share storage whenever the earlier phase has completely finished using its data before the later phase begins.

The preferred design is one workspace whose contents change meaning as the program advances through mutually exclusive phases.

A workspace SHALL be reused for parsing, validation, sorting, decoding, formatting, compression, decompression, and other temporary operations when their live ranges do not overlap and their alignment requirements can be met.

The implementation SHALL NOT create one independent full-sized scratch array per phase when a single region sized for the largest simultaneously required phase is sufficient.

For mutually exclusive workspaces of sizes `A`, `B`, and `C`, the required overlaid storage is the aligned size of the largest member, not the sum of all three sizes.

The actual size SHALL be verified using the target compiler's `sizeof` and `alignof` results.

## 34.3 Lifetime Schedule

Every nontrivial temporary object SHALL be placed in a lifetime schedule.

The schedule SHALL identify:

- The operation that begins using the object.
- The final operation that reads or writes it.
- The point after which its contents are dead.
- The next object eligible to reuse its storage.
- Whether any pointer, callback, interrupt, DMA operation, or concurrent task can still access it.

Storage SHALL become reusable immediately after its last valid use and after all outstanding accesses have ended.

An object SHALL NOT be considered dead merely because the source-level variable is no longer referenced in the current function. Retained pointers, asynchronous operations, callbacks, device transfers, and other outstanding users SHALL be included.

## 34.4 Lifetime-Interference Analysis

For every group of large temporary objects, ACS SHALL require a lifetime-interference analysis.

Represent each object as a vertex. Two vertices interfere when the associated objects can be live at the same time or when their accesses can overlap.

Objects that do not interfere SHALL be considered for storage overlay.

The storage assignment SHALL respect:

- Object size.
- Alignment.
- Required representation.
- Effective type.
- Ownership.
- Reentrancy.
- Concurrency.
- Asynchronous access.

The objective is to assign non-interfering objects to the same physical storage while minimizing total backing storage.

For simple non-overlapping phase intervals, the workspace SHALL be sized for the maximum simultaneous requirement, not the sum of all phase-local requirements.

For complex control flow, the analysis SHALL use all possible execution paths, not only the common path.

## 34.5 Explicit Overlay Types

Known mutually exclusive object types SHALL use an explicit union when union storage accurately represents their use.

Example:

```c
#include <stdint.h>
#include <stddef.h>

struct parse_workspace {
    uint8_t token[512];
    size_t token_count;
};

struct sort_workspace {
    uint32_t indices[128];
    size_t partition_count;
};

struct decode_workspace {
    uint8_t window[1024];
    size_t window_position;
};

union operation_workspace {
    struct parse_workspace parse;
    struct sort_workspace sort;
    struct decode_workspace decode;
};
```

The union reserves enough storage for its largest member, subject to the implementation's alignment and layout rules.

Only the member selected for the current phase SHALL be accessed as that member. The program SHALL track the current phase when necessary and SHALL NOT read an inactive member as an unrelated type merely to reinterpret its bits.

A union SHALL NOT be used to bypass effective-type, aliasing, alignment, or representation requirements.

## 34.6 Overlay Versus Independent Objects

Two objects SHALL share union storage when all of the following are true:

- Their live ranges are mutually exclusive on every permitted execution path.
- Neither object's address is retained for use during the other's phase.
- No interrupt, callback, thread, signal handler, device, or asynchronous operation accesses one while the other is active.
- The union provides sufficient size and alignment for both.
- Accesses use the correct union member and comply with C23 rules.
- The change does not create unacceptable cache or execution costs.

If any condition is false, the objects SHALL remain separate or the execution model SHALL be changed so that their use is genuinely exclusive.

## 34.7 No Duplicate Phase Workspaces

A function SHALL NOT declare separate large local arrays for sequential stages when a single explicitly overlaid workspace can serve both stages.

A module SHALL NOT maintain separate global scratch arrays for operations that are serialized by its state machine.

A subsystem SHALL NOT provide one complete scratch workspace per function merely because each function has a different name.

The workspace SHALL belong to the operation, caller, subsystem, or execution context that controls the sequence of phases.

## 34.8 Workspace API

Functions requiring substantial temporary storage SHOULD accept a workspace supplied by the caller or the owning subsystem.

The workspace interface SHALL state:

- Required size.
- Required alignment.
- Which phase/member is used.
- Whether contents are preserved on return.
- Whether the function may retain a pointer.
- Whether calls are reentrant.
- Whether concurrent calls require separate workspaces.

The default contract SHALL be that temporary workspace contents are invalid after the operation returns unless explicitly documented otherwise.

A function SHALL NOT silently allocate a private duplicate workspace when the caller has supplied an appropriate one.

---

# 35. Static Workspace Overlays

## 35.1 Shared Module Workspace

A module with mutually exclusive operations SHOULD own one shared workspace rather than one scratch allocation per operation.

The workspace SHALL be a union of the actual phase-specific data structures or another representation whose size and alignment are formally established.

The module SHALL expose an explicit phase transition or workspace-acquisition interface.

A global shared workspace SHALL NOT be used by concurrent calls without exclusive ownership or synchronization.

## 35.2 Caller-Owned Workspace

For libraries, reusable components, and reentrant code, the caller SHOULD provide the workspace.

This avoids hidden global storage and permits the caller to reuse one workspace across multiple modules that never execute simultaneously.

The library SHALL not retain the workspace pointer after the documented call unless the interface explicitly transfers ownership.

## 35.3 Workspace Pools

When several operations may execute concurrently, allocate one workspace per simultaneously active operation, not one workspace per possible operation type.

The number of workspace instances SHALL be derived from the maximum concurrency of the execution model.

When an operation completes, its workspace SHALL return to the shared workspace pool immediately.

Idle workspace slots SHALL be reused before additional storage is obtained.

## 35.4 Reentrancy and Interrupts

A shared workspace SHALL be considered occupied from acquisition until the final access has ended.

Interrupt handlers SHALL NOT use a workspace currently owned by interrupted code unless a separate interrupt workspace exists or the access is otherwise safely serialized.

Nested calls SHALL either use a distinct workspace slot or be prohibited by the interface contract.

A module SHALL NOT claim reentrancy while using a single unprotected static scratch region.

## 35.5 Workspace Reset

Resetting a workspace SHALL update only the metadata required to make it reusable.

A complete workspace `memset` SHALL NOT be performed merely to mark the workspace free.

Each object SHALL be initialized when its next use requires initialization. Fields that are never read before being overwritten SHALL not be cleared unnecessarily.

Security-sensitive data SHALL be erased on release when the threat model or interface contract requires it. Security erasure SHALL use a method that the compiler cannot legally eliminate.

---

# 36. In-Place Algorithms Are the Default

## 36.1 In-Place Processing Requirement

An operation SHALL process data in place when the required result can be produced without retaining the original representation and without violating the interface contract.

The implementation SHALL not create a second full-size array merely to avoid modifying the first array when modification is permitted.

Before allocating an output buffer, the engineer SHALL investigate whether the output can overwrite consumed input safely.

## 36.2 Read and Write Cursors

Compaction, filtering, removal, and normalization SHALL use read/write cursors when their required ordering semantics permit in-place operation.

Example of stable in-place filtering:

```c
#include <stddef.h>

size_t compact_nonzero(int *values, size_t count)
{
    size_t write_index = 0u;

    for (size_t read_index = 0u;
         read_index < count;
         ++read_index) {
        const int value = values[read_index];

        if (value != 0) {
            if (write_index != read_index) {
                values[write_index] = value;
            }
            ++write_index;
        }
    }

    return write_index;
}
```

The retained sequence occupies the beginning of the original array. No second array is required.

The caller SHALL treat elements after the returned count as outside the valid collection unless the interface specifies otherwise.

## 36.3 In-Place Parsing

Parsers SHALL use offsets, lengths, and views into the original input when input preservation is unnecessary.

When the input may be modified, delimiters MAY be replaced with terminators and fields MAY be compacted in the same buffer.

When input preservation is required, a string-view representation SHALL be considered before allocating copied strings.

A parser SHALL NOT allocate one independent string for each token when bounded slices into the input satisfy the interface.

## 36.4 In-Place Sorting

When stable ordering is not required, an in-place sorting algorithm with bounded auxiliary storage SHOULD be preferred over an algorithm requiring a full-size temporary array.

An iterative heapsort is an available candidate when worst-case `O(n log n)` time and constant auxiliary storage are appropriate.

If stability is required, the implementation SHALL compare the memory cost of stable in-place algorithms against a bounded auxiliary-buffer implementation. Stability SHALL not be silently discarded to save memory.

The selected implementation SHALL account for call stack usage. Recursion is prohibited by ACS.

## 36.5 In-Place Transformation

Transformations SHALL overwrite source elements only after their original values are no longer needed.

For transformations where output expands, processing SHALL proceed in a direction that prevents overwriting unread input, or a bounded staging region SHALL be used.

For transformations where output contracts, forward read/write processing SHOULD be used when it preserves required ordering.

The implementation SHALL prove that read and write ranges do not corrupt unread source data.

## 36.6 In-Place Serialization

Serialization SHALL write directly into caller-provided output storage when the source must remain intact.

When source mutation is permitted and the format allows it, transformation in the original buffer SHOULD be considered.

Intermediate encoded copies SHALL be removed when the destination can be populated directly.

All destination capacity calculations SHALL be checked before writes begin.

---

# 37. Buffer Role Rotation and Ping-Pong Storage

## 37.1 Role Rotation

When an algorithm genuinely requires two working buffers, the implementation SHALL rotate their roles rather than copy complete buffers between stages.

The program SHALL exchange source and destination references or indices after each phase.

A role exchange SHALL not copy the underlying data.

## 37.2 Minimum Buffer Count

Double buffering SHALL only be used when the algorithm requires one buffer to remain readable while another is written, or when concurrent producer/consumer activity requires independent storage.

Triple buffering SHALL require a demonstrated third simultaneously live state, such as a producer, consumer, and display/device transfer all needing separate ownership.

A third buffer SHALL not be introduced merely to simplify control flow.

## 37.3 Buffer Ownership State

Every reusable buffer SHALL have an explicit state such as:

- FREE.
- FILLING.
- READY.
- PROCESSING.
- OUTPUT_PENDING.

Transitions SHALL be explicit and validated.

A buffer SHALL not be reused while any consumer, device, DMA engine, or asynchronous operation still owns it.

## 37.4 Ring Buffers

Streaming producers and consumers SHOULD use a bounded ring buffer instead of shifting remaining data after every operation.

The read and write positions SHALL be maintained as indices.

The implementation SHALL avoid copying remaining elements merely to restore the first element to index zero.

Capacity, wraparound, full/empty distinction, and concurrent access rules SHALL be explicit.

A power-of-two capacity MAY enable cheaper index wrapping, but the unused capacity introduced by rounding up SHALL be compared against conditional wrap or other bounded indexing methods.

## 37.5 Sliding Windows

Sliding-window algorithms SHALL advance indices into existing storage rather than move the entire window after every step.

A window SHALL be represented by a base index, length, and capacity where possible.

Physical compaction SHALL occur only when required to reclaim contiguous space or satisfy an external interface.

---

# 38. Fixed Pools With Overlaid Free-List Metadata

## 38.1 Metadata Inside Unused Slots

A fixed-size pool SHALL store free-list linkage inside the storage of unused slots when the slot is large enough and the representation remains correctly aligned.

This avoids a separate allocation or metadata array for each free slot.

Example:

```c
#include <stdint.h>
#include <stddef.h>

#define SLOT_COUNT 128u
#define INVALID_SLOT UINT32_MAX

struct object {
    uint32_t identifier;
    uint16_t state;
    uint16_t flags;
    uint32_t value;
};

union pool_slot {
    struct object used;
    uint32_t next_free;
};

struct object_pool {
    union pool_slot slots[SLOT_COUNT];
    uint32_t free_head;
};
```

When a slot is free, its `next_free` member stores the free-list link. When allocated, the `used` member stores the object.

The implementation SHALL access only the member corresponding to the slot's current state.

The pool SHALL not maintain a separate free-list node allocation when the unused slot itself can hold the link.

## 38.2 No Redundant Occupancy Map

A separate bitmap SHALL not be maintained when free-list structure or another existing field already provides unambiguous allocation state.

A bitmap MAY be retained when it materially improves allocation, iteration, concurrency, or corruption detection enough to justify its storage.

The comparison SHALL include bitmap size, alignment, lookup cost, and synchronization cost.

## 38.3 Size Classes

Pools SHALL be divided into a small, deliberate set of size classes when object sizes differ substantially.

A single pool sized for the largest object SHALL not be used for every smaller object when the resulting internal fragmentation is excessive.

Conversely, an excessive number of size classes SHALL not be created when their free capacity and metadata consume more memory than the saved payload.

The size-class design SHALL use actual allocation-size distributions.

## 38.4 Slot Reinitialization

On allocation, only fields required by the new object's invariant SHALL be initialized.

The pool SHALL not clear every slot byte automatically unless the object contract or security requirement requires it.

On release, the object SHALL become inaccessible before the free-list metadata is written over its storage.

All outstanding pointers or handles to a released slot SHALL be considered invalid.

## 38.5 Stale Handles

Generation counters or separate allocation tags SHALL be introduced only when stale-handle detection is required by the system's correctness contract.

Such metadata SHALL be included in the slot representation and SHALL not be duplicated elsewhere without necessity.

Generation wraparound SHALL be analyzed. A generation counter SHALL not be treated as an unlimited uniqueness guarantee.

---

# 39. Region and Phase Allocators

## 39.1 One Backing Region

When a subsystem requires many temporary objects with related lifetimes, it SHOULD obtain one bounded backing region and subdivide it rather than issue many independent allocations.

The region allocator SHALL use a bump position, checked size arithmetic, and alignment-aware placement.

Individual object release SHALL not be simulated by expensive general-purpose free-list operations when the entire phase can release the region at once.

## 39.2 Phase Reset

A phase allocator SHALL be reset only after every object allocated from that phase is dead and no pointer to the region is retained.

Reset SHALL return the allocation cursor to the start. It SHALL not clear the complete region unless required.

The next allocation SHALL initialize every field that will be read.

## 39.3 Nested Regions

Nested regions SHALL be used only when nested lifetimes are real and independently released.

A stack of region marks MAY be used to release all allocations after a mark at once.

Marks SHALL be released in valid last-in-first-out order.

A region mark SHALL not be used after its containing region has been reset.

## 39.4 Static Storage and Effective Type

A declared `unsigned char` array SHALL not be treated as a universal typed-object arena merely because it has sufficient alignment. Declared objects retain the type and effective-type constraints imposed by C.

For portable overlays of known object types, use an explicit union containing those types and access the correct member.

For a general typed arena, obtain backing storage through the approved allocated-storage mechanism and satisfy every requested alignment, bounds, object access, and effective-type requirement. Initialization and access SHALL follow ISO C23 rules.

Casting an arbitrary byte-array address to an unrelated structure pointer SHALL not be treated as a portable storage-reuse technique.

## 39.5 Region Reset and Security

Region reset SHALL not automatically zero the entire backing store.

Only newly used fields that require initialization SHALL be initialized.

When sensitive data must be erased, the region SHALL use a verified non-elidable erasure operation over the exact sensitive range.

---

# 40. Stack Slot and Automatic Storage Reuse

## 40.1 Non-Overlapping Locals

Large automatic objects in the same function SHALL be examined for mutually exclusive use.

When two large temporary objects are never needed at the same time, an explicit union SHOULD be used to make their storage overlap unambiguous rather than relying solely on compiler stack-slot reuse.

Small scalar locals MAY remain separate when this improves register allocation or generated code.

## 40.2 Lexical Scopes

Automatic objects SHALL be declared in the narrowest useful block.

Their values SHALL not be kept live beyond their final use.

Unnecessary long-lived local pointers SHALL be removed so the compiler can determine that the underlying objects are dead.

Scope reduction SHALL not be used to obscure object ownership or produce dangling pointers.

## 40.3 Stack Frame Reuse

Compiler stack-slot reuse SHALL be inspected through stack-usage reports and generated code for critical functions.

ACS SHALL not assume that two local objects share a stack slot merely because their source scopes do not overlap.

Where stack size materially affects compliance, explicit union overlay SHALL be considered.

## 40.4 No Hidden Large Temporaries

Functions SHALL not create large structure temporaries through unnecessary pass-by-value operations, aggregate expressions, or helper interfaces.

The generated code SHALL be checked for hidden copies and stack spills.

Where an existing caller object can be safely updated directly, a second full-size local copy SHALL not be created.

## 40.5 Caller-Owned Scratch

Large work arrays SHALL be passed from the caller or obtained from the owning workspace rather than independently declared in every call frame.

The workspace SHALL not be shared across simultaneous calls without separate ownership.

---

# 41. Memory Reuse Across Modules

## 41.1 Shared System Workspace

Modules that execute in a strictly serialized system phase MAY share one system workspace.

The system SHALL define which module owns the workspace at each point in the execution schedule.

A module SHALL release the workspace before another module acquires it.

The workspace SHALL not be retained across a phase transition unless the retained data is explicitly part of the transition contract.

## 41.2 Shared Workspace Interface

A shared workspace SHALL be passed explicitly or acquired through a single documented owner.

Hidden global scratch arrays are prohibited when they make reentrancy, ownership, or memory usage difficult to determine.

A shared workspace SHALL expose an acquisition and release protocol when multiple modules can request it.

## 41.3 Maximum Concurrency Determines Copies

The number of physical workspace instances SHALL equal the maximum number of operations that genuinely require simultaneous independent workspace ownership, not the number of modules or functions that use the workspace.

If the scheduler guarantees that four operations execute sequentially, one workspace SHALL be used for all four.

If two operations can overlap, at least two independent workspaces or an equivalent safe partition SHALL be provided.

## 41.4 Module Phase Scheduling

The execution schedule SHOULD be designed to increase lifetime non-overlap between large temporary regions.

Operations with large workspaces SHOULD be serialized when doing so does not violate required throughput, latency, or concurrency semantics.

A scheduler SHALL not create unnecessary simultaneous workspace ownership.

The memory saved by serialization SHALL be compared with the queueing and latency cost.

## 41.5 Shared Read-Only Data

Identical immutable tables and constants SHALL be stored once when the linker and module architecture permit sharing.

Modules SHALL not maintain private copies of the same immutable table without a demonstrated locality or protection requirement.

---

# 42. Reuse of I/O, DMA, and Device Buffers

## 42.1 Buffer Ownership

Every I/O buffer SHALL have explicit ownership states.

A buffer SHALL be reused immediately after the device, DMA engine, or consumer has completed its access and ownership has returned to the application.

The application SHALL not allocate another buffer while a suitable released buffer is available in the same pool.

## 42.2 Minimum In-Flight Buffer Count

The number of I/O buffers SHALL be the minimum number required to satisfy the actual number of simultaneous in-flight operations and required overlap.

Double buffering SHALL be used only when one buffer must be consumed while another is filled.

Triple buffering SHALL require three genuinely simultaneous ownership states.

## 42.3 DMA Safety

Buffer reuse SHALL respect DMA completion, cache coherency, alignment, and memory ordering requirements of the target platform.

A buffer SHALL not be reused merely because the submitting function has returned. Device ownership must have ended.

## 42.4 Direct I/O

Direct input into the final processing buffer SHOULD be used when the interface permits it.

An intermediate receive buffer SHALL not be introduced when the device or operating environment can safely populate the final destination directly.

Similarly, output SHALL be written from the existing valid representation when possible rather than copied into another staging buffer.

## 42.5 Staging Buffers

A staging buffer SHALL exist only when required by alignment, device constraints, ownership, format conversion, or asynchronous overlap.

Its capacity SHALL be the smallest that satisfies the transfer contract.

A large staging buffer SHALL not be allocated for a small bounded transfer merely because it is convenient.

---

# 43. Strings, Tokens, and Variable-Length Data Reuse

## 43.1 Slice Before Copy

A parser SHALL represent fields as offsets and lengths into the original input when field contents need not be independently owned.

A token SHALL not be copied into a new allocation merely to pass it to another parser or validator.

A string view SHALL remain valid only while its underlying buffer remains valid.

## 43.2 In-Place Tokenization

When input mutation is permitted, tokenization SHOULD replace delimiters in the original buffer and record token boundaries.

The parser SHALL not allocate a separate null-terminated string for every token when bounded views or in-place termination are sufficient.

## 43.3 Reusable Text Buffers

Formatting and conversion routines SHALL use a reusable caller-owned output buffer where practical.

The same text workspace SHALL be reused by sequential diagnostic and conversion operations when their lifetimes do not overlap.

A new formatting buffer SHALL not be allocated for each log message.

## 43.4 Interning

Repeated immutable strings MAY be interned when the saved duplicate payload exceeds the index, table, and lookup overhead.

The intern table SHALL have a fixed capacity or an explicit bounded growth mechanism.

Interning SHALL not be used when values are mostly unique or have short lifetimes.

## 43.5 Parsing and Validation

Validated offsets, lengths, and field boundaries SHALL be reused by subsequent processing stages.

The same input SHALL not be scanned repeatedly when one validated parse representation can be passed through the remaining pipeline.

The parse representation itself SHALL use the smallest sufficient offset and length types, provided all supported input sizes are representable.

---

# 44. Initialization Discipline for Reused Storage

## 44.1 Initialize on Acquisition

Reused storage SHALL be initialized when it is acquired for a new logical object, and only to the extent required by that object's invariants.

A pool release SHALL not clear the entire object automatically unless security or correctness requires it.

The next allocation SHALL initialize all fields that may be read before being overwritten.

## 44.2 No Redundant Full Clears

A complete array or workspace SHALL not be zeroed simply to establish a general notion of cleanliness.

The implementation SHALL identify exactly which fields are read and initialize those fields before the reads.

If all elements are overwritten before any read, an initial clear SHALL be removed.

If only a prefix is overwritten, every subsequently read element outside that prefix SHALL already have a valid value.

## 44.3 Validity Metadata

Validity bits, generation values, and occupancy markers SHALL be used only when required to distinguish valid entries from stale contents.

A separate validity array SHALL not be added when occupancy is already represented by the existing queue indices, pool free list, or state field.

## 44.4 Poisoning and Debug Builds

Debug poisoning MAY be used to reveal use-after-release and stale reads.

Debug poisoning SHALL be excluded from production execution unless required by a security or diagnostic contract.

Debug-only fills SHALL not conceal the production initialization requirements.

## 44.5 Sensitive Data

Sensitive data SHALL be erased before storage is reassigned when the security policy requires it.

The erasure range SHALL be exact and SHALL use a non-elidable operation.

General-purpose clearing of non-sensitive reusable storage is prohibited when it only adds memory traffic without establishing a required invariant.

---

# 45. Reuse Correctness and C23 Object Rules

## 45.1 Storage Reuse Does Not Relax C Semantics

Memory reuse SHALL preserve all C23 requirements for object type, effective type, alignment, pointer validity, access, and object representation.

Reusing the same address does not make an old pointer valid for a new logical object.

A pointer to a released or repurposed object SHALL not be dereferenced as though it still referred to the previous object.

## 45.2 Union Member Access

Unions SHALL be used for intentional storage overlap between known alternative representations.

The program SHALL store through and access the member corresponding to the current representation.

Reading a different member SHALL not be used as a generic conversion mechanism. Any representation reinterpretation must be explicitly justified under the C23 rules and must account for possible trap or nonportable representations.

## 45.3 Allocated Storage

Allocated storage obtained through an approved allocation function may be used for objects when the required alignment and effective-type rules are respected.

A custom region allocator SHALL preserve the provenance and alignment of the backing allocation and SHALL not return overlapping regions to simultaneously live objects.

The allocator SHALL not use arbitrary integer arithmetic to manufacture pointers.

## 45.4 Declared Character Arrays

A declared character array is not a universal portable substitute for arbitrary typed storage.

Sufficient alignment alone does not remove declared-type and effective-type requirements.

For known alternatives, use a declared union overlay. For general allocated storage, use a properly obtained allocated-storage region and conforming typed accesses.

Character access MAY be used to inspect or copy object representations as permitted by C23, but it SHALL not be used to bypass object-access constraints.

## 45.5 Pointer Invalidation

When a storage slot is released and reassigned, every pointer to the old logical object SHALL be considered invalid for that old object.

Handles SHALL be invalidated or versioned where stale references can otherwise be used.

The implementation SHALL not rely on an object's address remaining associated with the same logical identity after slot reuse.

## 45.6 Concurrency and Atomics

Storage SHALL not be reassigned while another execution context may access it.

Atomicity of a metadata field does not by itself establish ownership of the object storage.

The release/acquire protocol SHALL establish that all previous accesses have ended before the storage is reused.

## 45.7 Interrupt and Device Access

Storage referenced by an interrupt handler, DMA engine, device, signal handler, or asynchronous callback SHALL remain reserved until that access is conclusively complete.

The ordinary C function return point SHALL not be treated as proof that asynchronous access has ended.

---

# 46. Memory Reuse Verification

## 46.1 Required Artifacts

Every memory-critical subsystem SHALL provide:

- An object inventory.
- An object lifetime schedule.
- A lifetime-interference graph or equivalent proof.
- A storage overlay map.
- A workspace ownership map.
- A pool layout where pools are used.
- A concurrency and reentrancy analysis.
- A peak simultaneous-storage calculation.
- Compiler layout and stack reports.
- Tests for reuse transitions and exhaustion.

## 46.2 Overlay Verification

Tests SHALL exercise every phase transition that changes the active workspace member.

A test SHALL ensure that no pointer from a previous phase is used after storage reassignment.

Debug builds SHOULD poison retired slots and assert workspace ownership transitions.

## 46.3 Pool Verification

Pool tests SHALL cover:

- Empty pool.
- Full pool.
- Single-slot allocation and release.
- Repeated reuse of the same slot.
- Double release.
- Invalid release.
- Exhaustion.
- Maximum occupancy.
- Stale-handle rejection where applicable.

## 46.4 Reentrancy Verification

Tests SHALL execute the maximum permitted concurrent operations and verify that each has exclusive workspace ownership.

A shared workspace SHALL be tested against nested calls, interrupts, callbacks, or asynchronous completion where those behaviors are supported.

## 46.5 Reuse Regression

A change that introduces a new large buffer, duplicate workspace, new allocation, or additional in-flight buffer SHALL trigger a storage-reuse review.

The review SHALL identify why an existing region cannot be reused and why the new simultaneous storage is necessary.

## 46.6 Build Enforcement

Static analysis and review tooling SHOULD detect:

- Direct allocation outside the approved allocator.
- Repeated large local arrays.
- Duplicate static scratch buffers.
- Unbounded containers.
- Unapproved variable-length storage.
- Large structure copies.
- Unnecessary full-buffer clears.
- New workspace declarations without ownership metadata.

Findings SHALL block production when they violate mandatory reuse requirements.

---

# 47. Mandatory Storage-Reuse Review

Every new buffer, pool, workspace, cache, or large object SHALL answer these questions before acceptance:

1. Can the data be eliminated entirely?
2. Can it be computed again instead of stored?
3. Can an existing object be overwritten after its final use?
4. Can the operation run in place?
5. Can the input be represented as a pointer and length instead of copied?
6. Can two phase-local objects occupy the same union storage?
7. Can one workspace serve several sequential operations?
8. Can pool metadata live inside unused slots?
9. Can a buffer be returned to a shared pool and reused?
10. Can the scheduler serialize two large workspace users without violating required latency?
11. Can a second buffer be removed by rotating source/destination roles?
12. Is every currently live byte actually required at this point in execution?
13. Does any pointer remain after its storage has been reassigned?
14. Does any thread, interrupt, device, or callback still own the storage?
15. Does the chosen technique conform to alignment, effective-type, and aliasing rules?

A new storage region SHALL not be approved until these questions have been answered.

---

# 48. Prohibited Memory Practices

The following practices are prohibited unless an explicitly documented correctness or platform requirement makes them unavoidable:

- Allocating a new temporary buffer for every call.
- Keeping separate scratch arrays for sequential phases.
- Copying a complete array when in-place processing is valid.
- Copying input merely to tokenize or parse it when bounded views suffice.
- Allocating one node per item when a bounded contiguous pool is suitable.
- Maintaining a separate free-list allocation when free slots can store their own linkage.
- Maintaining duplicate occupancy metadata without a measured need.
- Clearing an entire buffer when only a subset requires initialization.
- Retaining dead temporary objects until function or program exit.
- Reserving a second buffer while an existing buffer is idle and reusable.
- Creating one workspace per function rather than per simultaneous execution.
- Creating one workspace per module when modules execute sequentially and can share one owner-controlled workspace.
- Using a declared byte array as arbitrary typed storage without satisfying C23 object-access rules.
- Reusing storage while an old pointer, thread, interrupt, callback, DMA operation, or device may still access it.
- Using unions as unrestricted type-punning devices.
- Introducing padding, guard regions, or metadata without accounting for their necessity.
- Adding a cache whose storage exceeds the cost of recomputing its contents without a performance justification.
- Retaining immutable duplicate tables in multiple modules without a demonstrated need.

---

# 49. Final Memory Engineering Principle

The amount of memory required by a program SHALL be determined by the maximum amount of information that must exist simultaneously, not by the sum of every temporary object declared in the source code.

Mutually exclusive operations SHALL share storage.

Temporary objects SHALL surrender storage immediately after their final use.

Workspaces SHALL be reused across sequential phases.

Pools SHALL reuse released slots.

Free-list metadata SHALL occupy unused slots when practical.

Transformations SHALL operate in place when valid.

Buffers SHALL rotate roles instead of copying their contents.

Input SHALL be referenced rather than duplicated when ownership permits.

Large temporaries SHALL not be independently allocated by every function.

The number of physical workspace instances SHALL match actual simultaneous execution, not the number of source-level operations.

Memory reuse SHALL never violate C23 object-access rules, alignment, ownership, pointer validity, or concurrency correctness.

**The governing principle is not to give every operation its own memory. The governing principle is to make each byte serve every operation that can safely use it, one lifetime at a time.**

---

# 50. Implementation Acceptance Rule

A production change that introduces a new memory region SHALL include a storage-reuse justification.

The justification SHALL identify the existing regions considered, the lifetime overlap that prevents reuse, the required alignment and type constraints, and the concurrency or asynchronous ownership constraints.

A statement that a separate buffer is simpler, more readable, or more convenient SHALL not satisfy this requirement by itself.

A change that removes a buffer, overlays two lifetimes, reuses a workspace, or eliminates a copy SHOULD include the before-and-after storage map and relevant execution measurements.

The preferred implementation is the one that performs the required work with the fewest simultaneously live bytes and the least unnecessary memory traffic, while preserving the required semantics and execution characteristics.
