# ESBMC Zig frontend

Verifies [Zig](https://ziglang.org) source with ESBMC. The primary use case is
the same as running ESBMC on C: point it at a function and it explores **all**
inputs, reporting safety violations (array bounds, pointer safety, division by
zero, overflow) and assertion failures.

> Status / roadmap: see [status.md](status.md). This is an evolving subset of
> Zig, not the whole language.

## How it works

```
file.zig ──(zig run dump_ast.zig)──▶ JSON AST ──(zig_converter)──▶ IRep2 ──▶ GOTO ──▶ SMT
```

1. `zig_languaget::parse` (`zig_language.cpp`) shells out, via Boost.Process, to
   the Zig compiler running the vendored dumper `dumper/dump_ast.zig`. The dumper
   walks `std.zig.Ast` (the real parse tree) and prints a compact JSON AST.
2. `zig_converter` (`zig_converter.cpp`) lowers that JSON to ESBMC's IRep2:
   typed function symbols, control flow, and a `__ESBMC_main` harness that calls
   the entry function with nondeterministic arguments.
3. From there it is ESBMC's normal pipeline — and because the safety checks run
   on the GOTO IR, the Zig frontend gets array-bounds and pointer-safety checks
   for free, exactly like C.

The dumper is embedded in the `esbmc` binary at build time (flailed into
`zigastgen.{c,h}` by `CMakeLists.txt`) and written to a temp dir at parse time,
so no extra files need to ship. ESBMC still needs a `zig` executable on `PATH`
(or `--zig <path>`) at run time.

## Requirements

- **Zig 0.15.2** on `PATH` (the dumper targets this version's `std.zig.Ast`).
- ESBMC built with `-DENABLE_ZIG_FRONTEND=On`.

Both are provided by the repo's `flake.nix`. Building outside Nix also works as
long as a matching `zig` is available.

## Building

ESBMC's full build needs LLVM/Clang; the easiest reproducible path is the Nix
flake. nixpkgs' Zig links natively only on **Linux**, and ESBMC's 32-bit libc
models don't build against macOS/aarch64 system headers — so on an Apple Silicon
Mac, build inside a Linux container (the flake handles the toolchain):

```sh
# One-time: a Linux VM via colima (or Docker Desktop) + persistent volumes.
colima start --cpu 8 --memory 16
docker volume create esbmc-nix
docker volume create esbmc-build

# Build + run the Zig regression suite (incremental: objects cached in the volume).
docker run --rm \
  -v "$PWD":/work:ro -v esbmc-nix:/nix -v esbmc-build:/build \
  -e NIX_CONFIG="experimental-features = nix-command flakes" \
  nixos/nix bash -c '
    # libc headers for the C operational models
    cp -rsf "$(nix build --no-link --print-out-paths nixpkgs#glibc.dev)"/include/. /usr/include/ 2>/dev/null || true
    nix shell nixpkgs#rsync --command rsync -a --delete \
      --exclude=.git --exclude=/build/ /work/ /build/esbmc/
    cd /build/esbmc
    nix run .#build     # configure (LLVM 20 + Zig 0.15.2) + ninja
    nix run .#test      # ctest -L zig
  '
```

On **Linux** you can skip the container and run directly:

```sh
nix run .#build
nix run .#test
```

CI runs the same flow on `ubuntu-latest` via `.github/workflows/build-zig.yml`.

The flake pins **Zig 0.15.2** and **LLVM/Clang 20.1.8**. `nix run .#build`
configures with `-DENABLE_ZIG_FRONTEND=On` (plus the LLVM/Z3/header settings the
external toolchain needs) and runs Ninja into `build/`.

## Running

```sh
# Verify a specific function over all inputs (nondet arguments):
esbmc file.zig --function foo

# Or the whole program (entry defaults to `main`, or the only function):
esbmc file.zig

# Turn on extra checks, exactly as for C:
esbmc file.zig --function foo --overflow-check --unwind 8
```

Entry-point selection: `--function f` if given, else `main` if present, else the
sole function in the file.

### Example

```zig
fn get(a: [5]i32, i: u32) i32 {
    return a[i];           // out-of-bounds for some i
}
```

```
$ esbmc bounds.zig
...
[Counterexample]
...
VERIFICATION FAILED
```

Guarding the index (`if (i < 5) return a[i];`) makes it `VERIFICATION
SUCCESSFUL` — the bounds check came from the IR, with no explicit assertion.

## Layout

| File | Purpose |
|------|---------|
| `dumper/dump_ast.zig` | Vendored Zig tool: `std.zig.Ast` → JSON AST (with source lines) |
| `zig_language.{h,cpp}` | `languaget` impl: shells out to the dumper, drives the converter |
| `zig_converter.{h,cpp}` | JSON AST → IRep2 (types, functions, control flow, harness) |
| `CMakeLists.txt` | Builds `zigfrontend`; embeds the dumper via `mangle` |
| `status.md` | Per-milestone progress and what remains |

## Debugging

- `esbmc file.zig --goto-functions-only` — inspect the lowered GOTO (look for
  `__ESBMC_main` and the per-function bodies).
- `zig build-obj dumper/dump_ast.zig` — semantic-check the dumper alone (no link;
  works on macOS where linking a Zig binary otherwise fails).
- Run the dumper by hand: `zig run dumper/dump_ast.zig -- file.zig /tmp/out.json`
  then read `/tmp/out.json` to see exactly what the converter receives.
