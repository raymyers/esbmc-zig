# Zig frontend — heap model design (successor to the fixed-capacity slice backing)

Goal: replace the fixed-capacity nondet slice backing with ESBMC's **shared,
core BMC heap model**, so Zig slices and allocator allocations become real
dynamic objects — gaining symbolic length, use-after-free / double-free, and
memory-leak detection, exactly as the C/C++ frontends do.

## The model is core, not per-frontend

Heap semantics live below GOTO/IRep2 and are language-neutral; a frontend only
has to *emit* allocation/deallocation and inherits everything else:

- **`goto-symex/builtin_functions/memory_alloc.cpp`** — `symex_malloc` /
  `symex_alloca` → `symex_mem` → `create_dynamic_memory_symbol`, which mints a
  fresh `symex_dynamic::dynamic_<N>_array` of type `[size]elem` (size may be
  **symbolic**) and points the lhs at it.
- **`symex_assign.cpp:231-242`** — dispatches a `sideeffect2t` by `allockind`
  (`malloc`, `alloca`, `realloc`, `cpp_new`, …) to the handlers above.
- **`symex_function.cpp:855`** — `code_free2t` → `symex_free` marks
  `__ESBMC_deallocated`.
- Core tracking arrays `__ESBMC_alloc` / `__ESBMC_alloc_size` /
  `__ESBMC_is_dynamic` / `__ESBMC_deallocated` give bounds, use-after-free,
  double-free and `--memory-leak-check` for free, encoded by the SMT pointer
  model (object-id + offset). The Python frontend already declares these
  (`python_converter.cpp:148-152`).

Legacy → IRep2 mapping (`util/migrate.cpp:1928-1961`): a `side_effect_exprt`
with `statement("malloc")` + a `#size` (`cmt_size`) byte-size field migrates to
`sideeffect2t::allockind::malloc`.

## Two ways to emit it (both available)

**Route A — call the c2goto operational models (recommended).**
`malloc` / `free` / `calloc` / `realloc` / `__ESBMC_alloca` are GOTO symbols
compiled from `c2goto/library/stdlib.c` and linked into every goto binary (all
frontends share them). Emit a `code_function_callt` to an extern `c:@F@malloc`
(declared by the frontend, bound at goto-link time). Pros: honours
`--force-malloc-success`, `--malloc-zero-is-null`, malloc(0) semantics, etc., and
matches C bit-for-bit. Result is `void*`; cast to `[*]elem`.

**Route B — emit the side-effect directly.** Build
`side_effect_exprt("malloc", pointer_typet(elem))` with the `#size` set, assign
to the slice `ptr`. More control over the typed object (`[n]elem` directly) but
re-implements what the model already does.

Recommendation: **Route A** for fidelity and least code; revisit B only if typed
dynamic objects (`[n]elem` vs byte-array + cast) measurably help solving.

## Mapping the Zig allocator API

Zig allocators are values of type `std.mem.Allocator`; we do **not** model the
vtable. We recognise the method calls by name + arg shape (the same tactic as
`assert`), ignore the receiver, and lower:

| Zig | lowering |
|-----|----------|
| `a.alloc(T, n)` → `![]T` | `p = malloc(n * sizeof(T)); ok({ .ptr = @ptrCast(p), .len = n })`; on `p == null` → `error.OutOfMemory` |
| `a.create(T)` → `!*T` | `p = malloc(sizeof(T))`; null → `error.OutOfMemory` |
| `a.free(slice)` | `free(slice.ptr)` |
| `a.destroy(ptr)` | `free(ptr)` |
| `a.realloc(slice, n)` | `realloc(slice.ptr, n*sizeof(T))` + new len |
| `a.dupe(T, src)` | `alloc` + element copy loop |
| `a.allocSentinel(T, n, S)` → `![:S]T` | `p = malloc((n+1)*sizeof(T))`; `p[n] = S`; null → `error.OutOfMemory` |
| `a.dupeZ(T, src)` → `![:0]T` | `p = malloc((src.len+1)*sizeof(T))`; `p[src.len] = 0` |

The error-union wrapping reuses the existing `E!T` model (`zig_erru`). Whether
allocation may fail is a knob: default **may fail** (covers the `error.OutOfMemory`
path that real Zig code handles); `--force-malloc-success` collapses it to always
success.

## Prerequisite (discovered while prototyping Phase 1)

**The Zig pipeline does not link the c2goto C library.** `add_cprover_library`
is called in every other frontend (`clang_c_language.cpp`,
`clang_cpp_language.cpp`, `python_language.cpp:235`, jimple, solidity) but **not**
in `zig_language.cpp` — which is why the frontend hand-rolls nondet/backing and
why `malloc` / `free` / `__ESBMC_alloca` are not callable today.

So **step 0** is: in `zig_language.cpp` (after conversion, in `final()`), call
`add_cprover_library(context, this)` exactly like Python. It only links model
functions that are actually referenced, so it is safe to add ahead of use.

A failed shortcut to avoid: hand-building a `side_effect_exprt("alloca", ptr)`
with only `cmt_size`/`cmt_type` set **crashes goto-convert** — the alloc
side-effect also needs `op0` (the migrate path reads it) and must satisfy
goto-convert's `remove_sideeffects`. No frontend hand-builds these; they lower
`__builtin_alloca` or call the `malloc` model. Prefer **Route A** (call the
linked model) over re-deriving the node by hand.

## Phase 1 prototype results (two attempts)

Both attempts replaced the slice-parameter backing with a symbolic-length
dynamic object. Findings, in order:

1. **Hand-built `side_effect_exprt("alloca", ptr)`** (only `cmt_size`/`cmt_type`):
   **crashes goto-convert**. The alloc side-effect is meant to be *built by*
   goto-convert's `do_mem` (`builtin_functions.cpp:300`), not by the frontend —
   it needs `op0` (the size) too. Don't hand-build it.

2. **Emit a call to `alloca`** (declare an extern `alloca` symbol with
   `name == "alloca"`; goto-convert's `do_function_call_symbol` dispatches by
   base_name to `do_alloca` → builds the side-effect correctly). This **builds
   and lowers cleanly** — GOTO generation succeeds, and a slice that only reads
   `.len` verifies. **But symex SEGFAULTS** the moment the slice is *indexed*:
   the `*(ptr + i)` dereference (how `s[i]` is lowered, see `convert_expr`) into
   the **symbolic-size dynamic object** crashes `symex_dereference`/`symex_mem`.
   `--no-unwinding-assertions`, exit 139, no counterexample.

   Note: no `add_cprover_library` is needed for `alloca` — goto-convert
   intercepts it intrinsically (the prerequisite section above applies only to
   real clib functions like `memcpy`, used in later phases).

**The blocker is frontend-specific, NOT a core bug** — confirmed by a minimal C
reproducer:

```c
void run(unsigned long n, unsigned long i) {
  if (n > 0) { char *p = (char *)__builtin_alloca(n);
               if (i < n) { char x = *(p + i); (void)x; } }
}
```

This is the *same* pattern (deref pointer-arithmetic into a symbolic-size
`alloca` object) and ESBMC reports **VERIFICATION SUCCESSFUL**. So core symex
handles it; the Zig emission differs in a way that segfaults.

The same `*(ptr+i)` deref lowering works over the *fixed-capacity* backing
(`&backing[0]`, a static array) — only the alloca'd target crashes.

**Hypotheses ruled out** by a second C reproducer that mirrors the Zig structure
exactly — a `struct { char *ptr; unsigned long len; }` whose `ptr` is
`__builtin_alloca`'d, passed **by value across a call**, and dereferenced in the
callee: it **verifies SUCCESSFUL**. So the crash is NOT caused by alloca scope
across the call, nor the by-value slice-struct copy.

What remains is a **converter-specific construction difference** in how `s[i]` is
lowered for slices: `dereference_exprt( plus(member(s,ptr), idx) )` built by hand
in `convert_expr`. Over a static array this offset computation is fine; over a
symbolic-size dynamic object it segfaults symex, whereas the C frontend's
`*(p+i)` over the same object does not. The C frontend builds pointer arithmetic
via its adjust pass (index scaling / typing) that the hand-built `plus` likely
omits. Compounding constraint: the deref was *deliberately* `*(ptr+i)` because
`index`-over-pointer crashed Z3 on merged/symbolic indices (status.md slice note).

Next step for the alternate alloca prototype: dump the Zig GOTO
(`--goto-functions-only`) for an indexed slice and diff the deref node against
the C frontend's, or gdb the segfault — then build the slice deref the way the C
adjust pass does. Phase 1 does not depend on this path: it uses the shared
`malloc` model for slice-parameter backing.

## Implementation notes for Route A

Phase 1 implements the heap model in the slice-parameter harness:

1. Add the heap-tracking globals (`__ESBMC_alloc`, `__ESBMC_is_dynamic`,
   `__ESBMC_alloc_size`) to the Zig context, matching the Python/Jimple
   frontend setup.
2. Link the shared C model in `zig_languaget::final` by calling
   `add_cprover_library(context, this)`. This is a prerequisite for
   `malloc`, `free`, `memcpy`, and later allocator helpers.
3. Emit `malloc(size_t)` in the harness and let goto-convert lower it through
   the same `do_malloc` path as C.
4. Replace only slice-parameter backing. Keep the slice fat-pointer ABI
   unchanged: `{ ptr: [*]T, len: usize }`.
5. Compute allocation size in bytes with overflow in mind:
   `len * sizeof(T)`. At first, use the same unsigned arithmetic ESBMC already
   uses for sizes; a follow-up can add overflow assertions if Zig safety mode is
   meant to check allocation-size overflow.
6. Assign `ptr = @ptrCast(malloc(bytes))` and `len = nondet_len`. The current
   harness keeps `len <= 4096`, so length is symbolic but bounded like other
   ESBMC exploration limits. If
   `malloc(0)` can be null under the active options, indexing remains protected
   by `i < len`, so a zero-length slice should never dereference the pointer.
7. Keep all existing slice bounds assertions. The core heap bounds check is an
   additional object-size check, not a replacement for Zig's `i < s.len` rule.

Do not model Zig allocator values or vtables in Phase 1. The harness calls
the C model directly because slice parameters are already synthetic values.

Phase 2a implements the first allocator method:

- Recognise statement-position callees named `free` or ending in `.free`.
- Require exactly one argument; slices lower to `free(slice.ptr)`, while raw
  pointer arguments lower to `free(ptr)`.
- The allocator receiver is still ignored and no allocator vtable is modelled.
  This is enough to route use-after-free and double-free checks through the
  shared core heap model for heap-backed slices.

Phase 2b implements the first allocation method:

- Recognise expression-position callees named `alloc` or ending in `.alloc`.
- Require `alloc(T, n)` with a named scalar/aggregate type and a length.
- Lower to `malloc(n * sizeof(T))`, then return the existing error-union model
  around a slice `{ .ptr = p, .len = n }`. A null pointer for non-zero `n`
  becomes an allocation error; zero-length allocation may return a null pointer
  without becoming an error.
- The allocator receiver, alignment, exact error identity, and allocator vtable
  remain unmodelled.

Phase 2c implements single-object allocation:

- Recognise expression-position callees named `create` or ending in `.create`
  and statement-position callees named `destroy` or ending in `.destroy`.
- Lower `create(T)` to `malloc(sizeof(T))` and return the existing error-union
  model around `*T`; lower `destroy(ptr)` to `free(ptr)`.
- The same OOM caveats as `alloc` apply. `destroy(slice)` is rejected because
  Zig's API expects a pointer, not a slice.

Phase 2d implements slice reallocation:

- Recognise expression-position callees named `realloc` or ending in `.realloc`.
- Require `realloc(slice, n)`; infer `T` from the slice pointer member.
- Lower to `realloc(slice.ptr, n * sizeof(T))`, then return the existing
  error-union model around a new slice `{ .ptr = p, .len = n }`. A null pointer
  for non-zero `n` becomes an allocation error.
- The core realloc model owns old-pointer invalidation and preserved-data
  copying semantics.

Phase 2e implements slice duplication:

- Recognise expression-position callees named `dupe` or ending in `.dupe`.
- Require `dupe(T, src)` where `src` is a `[]T` slice.
- Lower to `malloc(src.len * sizeof(T))`, copy bytes through the C `memcpy`
  wrapper only when allocation succeeds, then return the existing error-union
  model around a new slice `{ .ptr = p, .len = src.len }`.
- This gives a distinct heap object; later writes/frees through the source slice
  do not affect the duplicate.

Sentinel slices use the same fat-pointer ABI, but slice-parameter backing
allocates one extra element and the index guard permits `s[s.len]` for the
sentinel slot. Access beyond that still fails the Zig bounds assertion.

Allocator sentinel allocation follows the same ABI: `allocSentinel(T, n, S)`
allocates one extra element, initializes the sentinel slot, and returns a
`[:S]T` slice backed by the shared heap model.
`dupeZ(T, src)` similarly returns a fresh `[:0]T` slice and initializes the
zero sentinel slot. Payload copying is not modelled yet; this keeps the sentinel
and bounds semantics usable without routing symbolic lengths through the C
`memcpy` loop.

## Regression shape

For the Phase 1 landing tests, avoid depending on allocator syntax. Exercise the
existing function-parameter harness:

- pass: `fn entry(s: []u8, i: usize) void { if (i < s.len) _ = s[i]; }`
- fail: `fn entry(s: []u8) void { _ = s[s.len]; }`

The fail case should report the hoisted Zig bounds assertion. A separate
regression can be added later for core object bounds if the harness creates a
slice whose `.len` is intentionally inconsistent with the allocated object, but
normal Zig slice construction should not do that.

## Phasing

**Phase 1 — symbolic-length slice backing (no new syntax; highest ROI).**
Replace the harness's fixed-capacity backing + `assume(len <= cap)` for slice
*parameters* with `len = nondet; ptr = malloc(len * sizeof(elem))`. This makes a
slice parameter a true dynamic object of **symbolic** length — which is exactly
the parked P0 "symbolic-length backing" item, and it sidesteps the VLA-backing
symex crash (symex_malloc handles symbolic sizes natively). Slice indexing keeps
its hoisted `i < len` assert; out-of-`len` reads now also trip the core dynamic
bounds check. Lowest risk, immediate soundness upgrade.

**Phase 2 — `allocator.alloc` / `free`.** Recognise the method calls; lower to
malloc/free as above; slices returned by `alloc` become heap objects. Unlocks
use-after-free / double-free / leak detection for Zig allocation code.

**Phase 3 — `create` / `destroy` / `realloc` / `dupe`, alignment, OOM modelling.**

## Caveats

- **Bounded.** Each allocation site yields a bounded number of dynamic objects
  under unwinding (BMC, not a full separation-logic heap).
- Pointer/leak checks are gated by `--pointer-check` / `--memory-leak-check`
  (the Zig default-safety → checker-flag mapping should document this).
- `sizeof(T)`: byte size from the element type width for scalars; from the struct
  type for aggregates (`type_byte_size`). Confirm the `#size`
  bytes-vs-element-count convention against `symex_mem` during Phase 1.

## Regression coverage

- `slice_symlen_pass` / `_fail` — a property over a symbolic-length slice param.
- `allocator_free_pass` / `allocator_free_uaf_fail` /
  `allocator_free_double_fail` — allocator free syntax routed to the shared
  heap model; use-after-free and double-free are reported by core checks.
- `allocator_alloc_pass` / `allocator_alloc_oob_fail` — `allocator.alloc(T, n)`
  returns an error-union slice backed by `malloc`; the allocated slice keeps
  Zig length checks and can be freed with the `free` lowering.
- `allocator_create_destroy_pass` / `allocator_create_destroy_uaf_fail` —
  `allocator.create(T)` returns an error-union pointer backed by `malloc`, and
  `allocator.destroy(ptr)` routes to the shared heap deallocation checks.
- `allocator_realloc_pass` / `allocator_realloc_old_uaf_fail` —
  `allocator.realloc(slice, n)` returns an error-union slice backed by
  `realloc`; old-slice use after successful reallocation is reported by core
  checks.
- `allocator_dupe_pass` / `allocator_dupe_independent_fail` —
  `allocator.dupe(T, src)` returns an error-union slice backed by a fresh
  `malloc` object and guarded `memcpy` copy.
- `allocator_alloc_leak_fail` / `allocator_create_leak_fail` —
  allocator-backed slices and single-object pointers participate in ESBMC's
  existing `--memory-leak-check` diagnostics.
- `sentinel_slice_pass` / `sentinel_slice_oob_fail` — `[:S]T` parameters get a
  sentinel slot at `s[s.len]`; accesses beyond it are still rejected.
- `allocator_alloc_sentinel_pass` / `allocator_alloc_sentinel_oob_fail` —
  `allocator.allocSentinel(T, n, S)` returns a heap-backed sentinel slice with
  an initialized sentinel slot and bounds failures beyond it.
- `allocator_dupez_pass` / `allocator_dupez_oob_fail` — `allocator.dupeZ(T,
  src)` returns an independent heap-backed `[:0]T` slice with an initialized
  zero sentinel slot.
- `alloc_use_after_free_fail`, `alloc_double_free_fail`, `alloc_leak_fail`,
  `alloc_ok_pass` — once Phase 2 lands.
