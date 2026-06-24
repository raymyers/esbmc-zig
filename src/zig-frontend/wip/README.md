# Parked WIP — Zig frontend prototypes

Unfinished prototypes preserved here so they aren't lost. **Not applied to the
tree; not on by default.** Each compiled but is not test-verified.

## `simd-vectors.patch` — SIMD `@Vector` support (parked)

A prototype lowering Zig SIMD onto ESBMC. **Compiled cleanly** (the C++ object
built) but its **regression tests were never run/verified**, so it was reverted
to keep the suite green and parked here. Deprioritised in favour of comptime
params + the extractor work.

**Design:** model `@Vector(N, T)` as an ESBMC **array** `[N]T` (sidesteps the
uncertain vector-SMT paths — reuses the battle-tested constant-array / `index`
machinery). Covered:
- `@Vector(N, T)` type parsing (→ `array_typet`).
- `@splat(x)` → constant array of `N` copies.
- element-wise binops when both operands are array-typed: arithmetic / bitwise /
  shifts (no overflow assert), and comparisons → bool array (built per-lane,
  since the SMT backend distributes arithmetic but not comparisons).
- `@reduce(.And/.Or/.Xor/.Add/.Mul/.Min/.Max, v)` → unrolled fold over lanes.
- `@as` / `@intCast` per-lane vector widening; `type_from_node` for inline
  `@Vector(...)` type args.
- `v[i]` indexing reuses the existing array `index_exprt` path.

**Deferred inside this prototype:** `@ctz` / `@clz` (no ESBMC primitive — would
need new SMT nodes).

**Base:** the patch was captured from the working tree just before the comptime
work landed, so its `zig_converter.cpp` / `dump_ast.zig` hunks also carry the
(now-committed) comptime `type`-rejection + `comptime`-expr-unwrap lines. Against
current `master` those overlap, so apply with a 3-way merge:

```sh
git apply --3way src/zig-frontend/wip/simd-vectors.patch
# One trivial conflict in zig_converter.cpp::zig_type — keep BOTH the comptime
# `type` rejection (already in HEAD) and the new `@Vector(...)` branch; the SIMD
# hunks (helpers, convert_vector_binop, @splat/@reduce/@as, builtins) and the
# 3 regression tests apply cleanly.
```
(Or apply cleanly onto the pre-comptime commit `f4a8bf592f` and rebase forward.)

Then build + run the zig suite in the container (see status.md "How to build &
test"). The patch adds `regression/zig/simd_reduce_pass | simd_reduce_fail |
simd_dot_pass`. Verify those three pass (and the rest stay green) before
un-parking. Rationale / priority ordering: `bunsen/.../verify/WIDER_CORPUS.md`
(SIMD is the codec-class unlock).
