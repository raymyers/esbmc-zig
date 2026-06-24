{
  description =
    "ESBMC with the Zig 0.15.2 / LLVM 20 frontend toolchain (devShell + build/run apps)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    flake-utils.url = "github:numtide/flake-utils";
  };

  outputs = { self, nixpkgs, flake-utils }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = import nixpkgs { inherit system; };

        # Zig 0.15.2 and LLVM 20 come straight from nixpkgs:
        #   nixpkgs#zig_0_15            -> 0.15.2
        #   nixpkgs#llvmPackages_20.llvm -> 20.1.x
        # The `.zig` frontend shells out to this exact `zig` at parse time, and
        # ESBMC's clang-based C/C++ frontends link against this LLVM/Clang 20.
        zig = pkgs.zig_0_15;
        llvm = pkgs.llvmPackages_20;

        nativeDeps = [
          pkgs.cmake
          pkgs.ninja
          pkgs.flex
          pkgs.bison
          pkgs.pkg-config
          pkgs.git
        ];

        buildDeps = [
          zig
          llvm.llvm
          llvm.clang
          llvm.libclang
          pkgs.boost
          pkgs.gmp
          pkgs.z3
          pkgs.python3 # existing Python frontend / regression tests
          # nix's LLVM 20 exported CMake targets reference these as imported
          # targets (ZLIB::ZLIB, LibXml2::LibXml2, zstd, ...); they must be
          # findable or find_package(LLVM) fails resolving the link interface.
          pkgs.zlib
          pkgs.zstd
          pkgs.libxml2
          pkgs.ncurses
          pkgs.libffi
        ];

        # Search prefixes so CMake's find modules locate Boost/zlib/zstd/libxml2
        # (nixpkgs splits headers into `.dev`, libraries into `.out`). Without a
        # stdenv these setup hooks never run, so we set the prefix path by hand.
        cmakePrefixPath = pkgs.lib.concatStringsSep ":" [
          llvm.llvm.dev
          llvm.libclang.dev
          "${pkgs.boost.dev}"
          "${pkgs.boost.out}"
          "${pkgs.zlib.dev}"
          "${pkgs.zlib.out}"
          "${pkgs.zstd.dev}"
          "${pkgs.zstd.out}"
          "${pkgs.libxml2.dev}"
          "${pkgs.libxml2.out}"
          "${pkgs.ncurses.dev}"
          "${pkgs.libffi.dev}"
          "${pkgs.z3.lib}"
          "${pkgs.z3.dev}"
        ];

        # Common environment for every shell/app: give Zig a writable cache (it
        # refuses to run without one, e.g. in CI sandboxes) and expose the CMake
        # search prefixes.
        commonEnv = ''
          export CMAKE_PREFIX_PATH="${cmakePrefixPath}''${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
          export ZIG_GLOBAL_CACHE_DIR="''${TMPDIR:-/tmp}/esbmc-zig-cache"
          export ZIG_LOCAL_CACHE_DIR="$ZIG_GLOBAL_CACHE_DIR"
          mkdir -p "$ZIG_GLOBAL_CACHE_DIR"
        '';

        configureFlags = [
          "-GNinja"
          "-Bbuild"
          "-S."
          "-DDOWNLOAD_DEPENDENCIES=On"
          # Use nix's LLVM/Clang 20 instead of letting ESBMC download a prebuilt
          # toolchain. SetupLocalLLVM.cmake only downloads LLVM when LLVM_DIR is
          # empty, so these -D flags (CMake variables, not env vars) pin it.
          "-DLLVM_DIR=${llvm.llvm.dev}/lib/cmake/llvm"
          "-DClang_DIR=${llvm.libclang.dev}/lib/cmake/clang"
          # nixpkgs keeps Clang's builtin resource headers (stddef.h, …) in
          # clang-unwrapped's `lib` output, not under the libclang prefix ESBMC
          # probes, so point it there explicitly.
          "-DOVERRIDE_CLANG_HEADER_DIR=${llvm.clang-unwrapped.lib}/lib/clang/20/include"
          "-DENABLE_ZIG_FRONTEND=On"
          "-DENABLE_PYTHON_FRONTEND=On"
          "-DENABLE_Z3=On"
          # ESBMC's 32-bit libc operational models are compiled with an x86
          # target; on aarch64 the native glibc headers pull ARM-only SVE types
          # (bits/math-vector.h) that fail under that target. The 64-bit models
          # build fine and are all the Zig (64-bit) verification needs.
          "-DENABLE_BUNDLE_LIBC_32BIT=Off"
          # Use nix's (native-arch) Z3 rather than letting DOWNLOAD_DEPENDENCIES
          # fetch an x86_64 prebuilt (wrong arch on aarch64). src/solvers/z3
          # skips the download when Z3_DIR is defined; the lib lives in the `lib`
          # output, headers reach FindZ3 via CMAKE_PREFIX_PATH (z3.dev).
          "-DZ3_DIR=${pkgs.z3.lib}"
          "-DBUILD_TESTING=On"
          "-DENABLE_REGRESSION=On"
          "-DCMAKE_BUILD_TYPE=RelWithDebInfo"
        ];

        # Impure build/run wrapper. ESBMC's DOWNLOAD_DEPENDENCIES fetches a few
        # archives at configure time, so we run inside an FHS-ish dev env via
        # `nix run` rather than a pure derivation.
        mkApp = name: body:
          let
            script = pkgs.writeShellApplication {
              inherit name;
              runtimeInputs = nativeDeps ++ buildDeps;
              text = ''
                ${commonEnv}
                ${body}
              '';
            };
          in {
            type = "app";
            program = "${script}/bin/${name}";
          };
      in {
        devShells.default = pkgs.mkShell {
          packages = nativeDeps ++ buildDeps;
          shellHook = ''
            ${commonEnv}
            echo "esbmc zig-frontend dev shell: zig $(zig version), llvm ${llvm.llvm.version}"
          '';
        };

        apps = {
          # nix run .#build  -> configure + build with the Zig frontend enabled
          build = mkApp "esbmc-zig-build" ''
            cmake ${pkgs.lib.concatStringsSep " " configureFlags}
            ninja -C build
          '';

          # nix run .#test   -> run only the Zig regression suite
          test = mkApp "esbmc-zig-test" ''
            ( cd build && ctest -L zig --output-on-failure )
          '';

          # nix run .#esbmc -- <args>  -> run the built esbmc binary
          esbmc = mkApp "esbmc-zig-run" ''
            exec ./build/src/esbmc/esbmc "$@"
          '';
        };
      });
}
