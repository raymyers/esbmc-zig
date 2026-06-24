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
- [ ] Slices `[]T` / `[*]T` (ptr+len), `.len`, bounded indexing
- [x] Pointers `*T` / `*const T`, `&` (address-of), `.*` (deref read + write)
      → free pointer-safety (regression: `pointer_pass`, `pointer_write`)
- [x] Structs — named type decl, struct literal `Name{ .f = v }`, field
      read + write (regression: `struct_pass`, `struct_write`)
- [ ] `for` loops over arrays / ranges

## Milestone 4 — Zig safety types  ⬜
- [ ] Optionals `?T`, `.?` unwrap → null-safety assert, `if (o) |x|`, `orelse`
- [ ] Error unions `E!T`, `try` / `catch`, error sets
- [ ] `switch` + exhaustiveness
- [ ] Enums

## Milestone 5 — Floats & stdlib basics  ⬜
- [ ] `f16` / `f32` / `f64` (IEEE ops → free `--nan-check`)
- [ ] Minimal `std` (`debug.assert`, `testing.expect*`, `math` basics)
- [ ] Builtins `@min` / `@max` / `@abs`
- [ ] Limited `comptime` constant eval (array sizes, const exprs)

## Cross-cutting / refinements  ⬜
- [x] Free safety checks via IR (bounds / overflow / div-by-zero / null) — available through ESBMC flags
- [ ] **Faithful overflow semantics** — checked `+ - *` (Zig panics) vs wrapping
      `+% -% *%`. Today both wrap; checked overflow only via global `--overflow-check`.
- [ ] `unreachable` / `@panic` → `assert(false)`
- [ ] `std.debug.assert` path beyond the bare-`assert` shorthand
- [ ] Split converter into `converter/{types,expr,stmt,func}.cpp` as it grows
- [ ] Verify `--function f` routing does not conflict with ESBMC's own entry handling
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
