# Zig frontend — status

Tracks the incremental build-out of ESBMC's Zig frontend. Goal: the experience
of running ESBMC on C — point it at a function and verify it over *all* inputs.

Primary UX: `esbmc file.zig --function f` (default entry: `main`, or the sole
function) verifies `f` with nondeterministic arguments.

Legend: `[x]` done & test-covered · `[~]` implemented, not yet test-covered ·
`[ ]` not started.

---

## Milestone 1 — Toolchain + scaffold  ✅
- [x] Nix flake pins Zig 0.15.2 + LLVM 20.1.8; `nix run .#build` / `.#test`
- [x] Build-system wiring (`ENABLE_ZIG_FRONTEND`, `.zig` ext, mode table, `--zig`)
- [x] Vendored dumper shelled out via `zig run` (Boost.Process)
- [x] Flat `__ESBMC_main`, int decls, `assert` over integer arithmetic
- [x] Regression: `assert_pass`, `assert_fail`

## Milestone 2 — Real parser + typed core + functions + nondet harness  ✅ (core)
**Foundation**
- [x] Dumper rewritten to `std.zig.Ast` (real parse tree, full M2 grammar)
- [x] Source line numbers emitted for counterexamples
- [x] Unsupported nodes surfaced explicitly (`{"kind":"unsupported"}`)

**Types**
- [x] `iN` / `uN` (any width), `usize` / `isize`, `bool`, `void`
- [x] Opaque `std.mem.Allocator` value type for allocator method lowering
      (regression: `constructs_owned_optional_pass`)
- [ ] `comptime_int` proper coercion (currently defaults to C `int`)
- [ ] `f16` / `f32` / `f64` floats *(Milestone 5)*

**Functions & calls**
- [x] `fn` decls with typed params + return type
- [x] Calls — statement position and expression position
- [x] `return` (value + bare)
- [x] Forward references (two-pass signature/body)

**Control flow**
- [x] `if` / `else`
- [x] `while`
- [x] `break` / `continue`
- [x] `assign` statements (`x = expr;`)
- [ ] `for` loops *(Milestone 3)*
- [ ] `switch` *(Milestone 4)*

**Expressions**
- [x] int / bool literals, identifiers
- [x] arithmetic `+ - * / %`, comparisons, `and` / `or`
- [x] unary `-` / `!`
- [x] wrapping `+% -% *%` *(currently same as plain — see safety note)*
- [x] `@as(T, x)` / `@intCast(x)` / `@truncate(x)` casts

**Verification harness**
- [x] `__ESBMC_main` calls entry with nondeterministic arguments
- [x] Entry selection: `--function`, else `main`, else sole function
- [x] Property proven over all inputs (`func_pass`) / counterexample found (`func_fail`)

**Regression**
- [x] `func_pass`, `func_fail`, `control_flow`, `while_loop`, `break_continue`,
      `unary_ops`, `wrapping`, `casts` (+ M1 tests) — 10/10 passing

## Milestone 3 — Aggregates & memory  🟡
- [x] Arrays `[N]T` + indexing (`index_exprt`) → free bounds checks; `.len`
      (regression: `array_bounds_fail`, `array_bounds_pass`, `array_len`)
- [x] Array literals `[_]T{...}` / `[N]T{...}` (regression: `array_literal`)
- [x] `for` loops over arrays (`for (a) |x|`) and ranges (`for (lo..hi) |i|`),
      desugared to indexed while-loops (regression: `for_array`, `for_range`)
- [x] Pointers `*T` / `*const T`, `&` (address-of), `.*` (deref read + write)
      → free pointer-safety (regression: `pointer_pass`, `pointer_write`)
- [x] Structs — named type decl, struct literal `Name{ .f = v }`, field
      read + write (regression: `struct_pass`, `struct_write`)
- [x] Expected-type anonymous struct literals `.{ .f = v }`, static
      zero-initializer method calls such as `Owned.init()`, and resulting field
      reads (regression: `constructs_owned_optional_pass`)
- [x] Array index widened to a full-width index type — fixes the length
      `& 0xFF` truncation that made `[256]` byte-indexed lookup tables report
      every access out of bounds (regression: `array_lookup256`,
      `array_lookup_oob`)
- [ ] Slices `[]T` / `[*]T` — promoted to **P0** below (the gateway)

---

## Target: the Bun leaf cluster

The concrete target is [Bun](https://github.com/oven-sh/bun). BMC's reachable
surface there is the **self-contained leaf cluster**: codecs (hex / base64 /
UTF-8↔UTF-16 / WTF-8 / percent), parsers/lexers (URL, path, MIME), and index/bit
math (allocators, ring buffers, bitsets). These have silent, bounded-checkable
bugs (OOB, overflow, off-by-one) and no runtime entanglement — the compiler's
own safety checks are the spec.

**Out of scope by design:** anything touching `JSValue`, the GC, or the event
loop — that needs a closed JSC runtime model (a research project, not a frontend
feature). The honest target is every pure codec / parser / index-math leaf in
`src/string`, `src/url.zig`, the allocators, and the transcoders.

The roadmap below is sequenced by that target and replaces the earlier generic
"safety types / floats" milestones.

### P0 — the gateway
- [x] **Array-length `≥256` truncation fix** (above) — restores soundness of
      every `[256]+` lookup table, the core of every decoder.
- [x] **Slices `[]T`** — fat-pointer `{ptr, len}` model, `.len`, bounded
      indexing with a hoisted `i < len` check (regression: `slice_len`,
      `slice_index_pass`, `slice_index_fail`). Slice parameters get a nondet
      length and heap backing via ESBMC's core `malloc` model; `s[i]` lowers to
      `*(ptr + i)` (deref, not index-over-pointer, which crashed Z3 on
      merged/symbolic indices — regression: `slice_mutidx`) and the Zig length
      bound is asserted separately.
- [x] Slicing `a[i..j]` / `a[i..]` of an array or slice → a sub-slice, with
      `i <= j <= len` asserted (regression: `slice_subslice`,
      `slice_subslice_oob`)
- [x] Symbolic-length slice backing with a bounded harness length (drop the
      fixed-cap backing array) — **Design: [heap-model.md](heap-model.md)**.
- [~] Zig allocators on ESBMC's shared core heap model
      (`symex_malloc`/`code_free`): `allocator.free(slice)` lowers to
      `free(slice.ptr)` and `try allocator.alloc(T, n)` returns an error-union
      slice backed by `malloc(n * sizeof(T))` (regression:
      `allocator_free_pass`, `allocator_free_uaf_fail`,
      `allocator_free_double_fail`, `allocator_alloc_pass`,
      `allocator_alloc_oob_fail`). `allocator.create(T)` returns an
      error-union pointer backed by `malloc(sizeof(T))`, and
      `allocator.destroy(ptr)` lowers to `free(ptr)` (regression:
      `allocator_create_destroy_pass`,
      `allocator_create_destroy_uaf_fail`). `allocator.realloc(slice, n)`
      returns an error-union slice backed by `realloc(n * sizeof(T))`
      (regression: `allocator_realloc_pass`,
      `allocator_realloc_old_uaf_fail`). `allocator.dupe(T, src)` returns an
      independent malloc-backed slice copy (regression: `allocator_dupe_pass`,
      `allocator_dupe_independent_fail`). Leak regressions cover both
      allocator-backed slices and single-object pointers (regression:
      `allocator_alloc_leak_fail`, `allocator_create_leak_fail`). This gives
      use-after-free, double-free, bounds, and leak checks for allocator-backed
      slices/pointers. Sentinel slices `[:S]T` get an extra backed slot at
      `s[s.len]` (regression: `sentinel_slice_pass`,
      `sentinel_slice_oob_fail`). `allocator.allocSentinel(T, n, S)` returns a
      heap-backed sentinel slice with an initialized sentinel slot (regression:
      `allocator_alloc_sentinel_pass`,
      `allocator_alloc_sentinel_oob_fail`). `allocator.dupeZ(T, src)` returns
      an independent heap-backed `[:0]T` slice with initialized sentinel
      semantics; payload copying is not modelled yet (regression:
      `allocator_dupez_pass`, `allocator_dupez_oob_fail`).

### P1 — turn slices into verifiable transcoders (codec content)
- [x] **Bitwise + shifts** `& | ^ ~ << >>` — direct bitvector ops; `>>` is
      logical on unsigned, arithmetic on signed (regression: `bitwise_ops`,
      `bitwise_nondet`).
- [x] **`switch` + ranges + exhaustiveness** — statement-position switch
      lowered to an if-else chain (values, `a, b`, `a...b` ranges, `else`); a
      missing `else` becomes `assert(false)` so a non-exhaustive switch is
      reported. Works in statement *and* expression position (`x = switch (..)
      {..}` / `return switch (..) {..}`, lowered to a result temp; unblocks the
      `nonASCIISequenceLength` byte-class shape) (regression: `switch_pass`,
      `switch_exhaustive_fail`, `switch_expr_pass`, `switch_expr_seqlen`).
      *(Capture payloads `=> |x|` not yet.)*

### P2 — safety-type tier (new property classes BMC earns over fuzzing)
- [x] **Error unions `E!T`, `try` / `catch`, `error.X`** — modelled as
      `{ bool is_err; T val; }`; `try x` propagates the error via a hoisted
      early-return (else `x.val`), `x catch d` is `x.is_err ? d : x.val`, and
      `catch unreachable` asserts no error (can't-fail / unhandled-error)
      (regression: `error_union_pass`, `error_catch_unreachable_fail`).
      *(Error identity is not tracked — only error-ness; `catch |e|` payload
      and error-set switching not yet.)*
- [x] **Optionals `?T`, `.?`, `orelse`, `null`** — modelled as
      `{ bool has; T val; }`; `.?` asserts `has` (null-unwrap safety); a plain
      `T` wraps to a present optional (regression: `optional_pass`,
      `optional_unwrap_fail`). `if (o) |x|` value capture binds `x` to the
      optional payload in the then branch (regression:
      `constructs_owned_optional_pass`, `constructs_optional_capture_fail`).
- [x] **Enums** — `enum { a, b, c }` as a tagged uint with named values; `.tag`
      literals, comparison, and `switch` dispatch; enum parameters are assumed
      in-range (regression: `enum_pass`, `enum_nonexhaustive_fail`). Switch case
      values now take the scrutinee's type, so typed-switch dispatch resolves.
- [ ] **Tagged unions** `union(enum)` — `{ tag; payload }`; `v.field` asserts
      the active tag (wrong-variant access). *(The remaining P2 property.)*

### P3 — integration (extract → point at `src/` in CI)
- [x] **comptime value params** — a `comptime` value parameter is verified over
      *all* instantiations at once (the harness makes it nondeterministic),
      stronger than Zig's per-call specialization; `comptime expr` in value
      position folds to its inner expression. A `comptime T: type` (generic)
      parameter is rejected with a clear diagnostic — monomorphization is out of
      scope (regression: `comptime_pass`, `comptime_fail`,
      `comptime_typeparam_reject`).
- [x] **`@import("bun")` Environment models** — comptime platform flags
      (`bun.Environment.isWindows`, …) are folded to a concrete bool by the
      extractor's `env` map (default posix; `env:NAME=true|false` overrides), so
      platform-gated leaves verify on the chosen target. *(Tooling-side, in
      `verify/extract-fn.zig`.)*
- [ ] **`std` / `bun` runtime operational models** — stub `strings.indexOf`,
      `mem.eql`, allocators, … like ESBMC's libc models. Extends reach past pure
      leaves that call cross-module helpers.

## Bun coverage — empirical blockers (wider-corpus test)

Batch-extracting leaf functions from Bun's string/codec files found the
reachable set is "pure table / arithmetic / slice leaves" — small, because the
hot codec loops are SIMD-vectorized and `comptime`-parameterized. Prioritized
*coverage* unlocks (most impactful first):

1. **SIMD** — the single biggest blocker; most codec inner loops are vectorized.
   - [x] Scalar bit builtins `@popCount` / `@byteSwap` / `@bitCast`
         (regression: `bit_builtins`).
   - [ ] Vectors `@Vector(N,T)` / `@splat` / `@reduce` + element-wise ops — the
         core unlock (vectorized scan loops); `@ctz` / `@clz` (no ESBMC
         primitive — needs modeling) for find-first-match tails.
2. [x] **Char literals** `'0'`, `'A'` — done (`char_literal`).
3. [x] **`comptime` value params** — done (`comptime_pass` / `_fail` /
       `_typeparam_reject`); generic `type` params are rejected, not modelled.
4. [~] **`@import("bun")` / `std` operational models** (P3) — Environment
       comptime flags folded by the extractor (`env` map); `std`/`bun` *runtime*
       helpers (mem.eql, strings.indexOf) still TODO.

Tooling-side (in `verify/extract-fn.zig`): **whole-call-graph extraction** +
**comptime monomorphization** are done — a referenced top-level fn is pulled in
transitively, and a generic helper (`fn fooT(comptime T: type, …)`) called with a
concrete type is specialized (comptime param dropped, `T` substituted, type arg
dropped at call sites). Composed generic leaves now verify end-to-end:
`startsWithDiskDiscriminator` → `isDriveLetter` → `isDriveLetterT` is
**VERIFICATION SUCCESSFUL** (corpus now 4).

## Cross-cutting / refinements
- [x] Free safety checks via IR (bounds / overflow / div-by-zero / null)
- [x] **Faithful overflow semantics** — checked `+ - *` assert no overflow
      (Zig's Debug/ReleaseSafe panic); wrapping `+% -% *%` keep two's-complement
      wraparound (regression: `overflow_fail`, `overflow_wrap_pass`). Fires
      independently of `--overflow-check`.
- [ ] `unreachable` / `@panic` → `assert(false)`
- [ ] Floats `f16` / `f32` / `f64` (IEEE → free `--nan-check`) — low priority for
      the byte-oriented Bun target
- [ ] Split converter into `converter/{types,expr,stmt,func}.cpp` as it grows
- [ ] Document the Zig-default safety → ESBMC checker-flag mapping

---

## How to build & test
All via the flake in a Linux container (nixpkgs Zig links natively there; macOS
cannot link Zig binaries or compile the 32-bit libc models):

```sh
docker run --rm -v <repo>:/work:ro -v esbmc-nix:/nix -v esbmc-build:/build \
  -e NIX_CONFIG="experimental-features = nix-command flakes" nixos/nix \
  bash -c 'rsync -a /work/ /build/esbmc/ && cd /build/esbmc && nix run .#build && nix run .#test'
```

CI runs the same on `ubuntu-latest` via `.github/workflows/build-zig.yml`.
Quick semantic check of the dumper alone (no link): `zig build-obj dumper/dump_ast.zig`.
