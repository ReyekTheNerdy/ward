# Ward

**Ward** (v0.1) is a systems programming language and bootstrap compiler written in strict **C11** with zero external dependencies beyond libc and a system C11 compiler (`cc`). Ward compiles `.wd` source files through a typed MIR and lexical borrow checker into portable, warning-clean C11.

## Highlights

- **Memory Safety Without GC:** MIR-based lexical borrow checker enforcing move/initialization analysis, shared (`&T`) vs. exclusive (`&mut T`) aliasing, and lifetime/dangling-reference checks (`<'a>` + elision).
- **Deterministic Resource Cleanup:** Explicit move semantics and MIR drop elaboration with reverse-order scope cleanup, conditional drop flags, and `fn drop(self: &mut Self)` hooks.
- **No `null` Keyword:** Built-in `Option<T>` and `Result<T, E>` with exhaustive `match`, `if let`, and `?` early-return propagation. `Option<&T>` and `Option<&mut T>` apply **Null Pointer Optimization (NPO)** directly to C pointers (`NULL` = `None`).
- **Compile-Time Evaluation & Generics:** Tree-walking `comptime` interpreter with `comptime { ... }`, `comptime if` dead-branch pruning, `comptime assert`, first-class `type` values, type reflection (`T.name()`, `T.size()`, `T.is_c_abi()`, `T.is_option()`, `T.unwrap_type()`, `T.implements(Trait)`), and on-demand monomorphization.
- **Traits & Opt-in Dynamic Dispatch:** `trait` / `impl Trait for Type`, bounded `comptime T: Trait`, and `&dyn Trait` / `&mut dyn Trait` fat pointers with static C11 vtables.
- **First-Class C Interop:** Unmangled `extern "C" fn` and `extern "C" struct`, plus `scroll.toml` project manifests with local path dependencies, compile-time feature flags (`config.feature("...")`), and vendored `[c-dependencies]`.

## Quick Start

### Prerequisites

- A C11 compiler (`cc`, e.g. GCC or Clang)
- GNU `make`

### Build & Test

```sh
# Build the optimized compiler binary (build/bin/ward)
make build

# Run all unit and end-to-end tests under ASan + UBSan
make test
```

### Cross-Compilation

Override `CC` and `TARGET` to isolate cross-compiled artifacts under `build/<target>/`:

```sh
# Linux -> Windows (MinGW-w64)
make build CC=x86_64-w64-mingw32-gcc TARGET=x86_64-w64-mingw32

# Using zig cc (any target)
make build CC="zig cc -target aarch64-linux-musl" TARGET=aarch64-linux-musl
make build CC="zig cc -target aarch64-macos"      TARGET=aarch64-macos

# Package a release archive (build/dist/ward-<VERSION>-<TARGET>.tar.gz)
make dist VERSION=0.1.0 TARGET=x86_64-linux-gnu
```

### Run an Example

```sh
./build/bin/ward run examples/hello_ffi.wd
./build/bin/ward run examples/ring_buffer.wd
./build/bin/ward run examples/dyn_dispatch.wd
```

## CLI Usage

```sh
ward build [file.wd | dir | scroll.toml] [--emit=ast|mir|c] [-o <out>]
ward run   [file.wd | dir | scroll.toml] [--emit=ast|mir|c]
ward check [file.wd | dir | scroll.toml]
ward clean [dir]
```

- `ward build` compiles a `.wd` file or `scroll.toml` project (outputs to `.ward/build/` in scroll mode).
- `ward run` builds and executes the resulting binary.
- `ward check` runs the full frontend and borrow checker without codegen or invoking `cc`.
- `ward clean` removes `.ward/`.
- Set `CC` to override the C11 compiler and `WARD_CC_FLAGS` to pass extra flags (e.g., `-fsanitize=address,undefined`) to both Ward codegen and `[c-dependencies]`.

## Compilation Pipeline

```text
Source (.wd)
  → Lexer & Pratt Parser (lexer.c, parser.c)
  → Comptime Evaluation & Monomorphization (comptime.c, mono.c)
  → Name Resolution & Type Checking (sema.c)
  → MIR Lowering (mir.c)
  → Lexical Borrow Checker (borrowck.c)
  → MIR Move & Drop Elaboration (mir_drop.c)
  → C11 Code Generation (codegen_c.c)
  → System C11 Compiler (driver.c)
```

## Repository Layout

```text
.
├── include/ward/   # Public compiler module headers
├── src/            # C11 compiler implementation
├── tests/
│   ├── unit/       # Module unit tests (ASan/UBSan)
│   ├── e2e/        # End-to-end compiler & runtime tests
│   └── should_fail/# Negative diagnostic test fixtures
├── examples/       # Standalone runnable Ward programs
├── docs/           # Language & toolchain documentation
└── Makefile        # Build and test targets
```

## Documentation

See [`docs/README.md`](docs/README.md) for the full documentation index:

- [`docs/grammar.md`](docs/grammar.md) — Lexical and EBNF syntax grammar, operator precedence, and parser diagnostics.
- [`docs/semantics.md`](docs/semantics.md) — `comptime`, monomorphization, type system, traits, `&dyn Trait`, borrow checking, drop elaboration, and C11 lowering.
- [`docs/scroll.md`](docs/scroll.md) — `scroll.toml` manifest format, `[c-dependencies]`, feature flags, and CLI toolchain.

## License

Dual-licensed under either of:

- **MIT License** ([`LICENSE-MIT`](LICENSE-MIT))
- **Apache License, Version 2.0** ([`LICENSE-APACHE`](LICENSE-APACHE))

at your option.
