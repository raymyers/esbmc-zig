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

## Regression coverage to add

- `slice_symlen_pass` / `_fail` — a property over a symbolic-length slice param.
- `alloc_use_after_free_fail`, `alloc_double_free_fail`, `alloc_leak_fail`,
  `alloc_ok_pass` — once Phase 2 lands.
