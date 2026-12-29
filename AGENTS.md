# AGENTS.md

Guidance for AI coding agents working in the **Ward** (`ward`) compiler repository.

## Project Overview

- **Language:** Ward (`.wd` source files); packages are **scrolls** (`scroll.toml`).
- **Implementation:** Bootstrap v0.1 compiler written in strict **C11** with zero external dependencies beyond libc and a system C11 compiler (`cc`).
- **Backend:** Lowers typed, borrow-checked MIR to portable, warning-clean C11 and invokes `cc`.

## Build & Test Commands

```sh
make build       # Build optimized compiler binary -> build/bin/ward
make test        # Build & run all unit + E2E tests under ASan + UBSan
make test-unit   # Run only tests/unit/test_*.c under ASan + UBSan
make test-e2e    # Run only tests/e2e/test_*.c against build/san/bin/ward
make clean       # Remove build/
```

- The `Makefile` auto-discovers `src/*.c` (excluding `src/main.c` for library linkage), `tests/unit/test_*.c`, and `tests/e2e/test_*.c`.
- Run a single sanitized test binary directly after building it, e.g.:
  ```sh
  make build/san/tests/unit/test_sema && UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 ./build/san/tests/unit/test_sema
  ```
- Always verify both `make test` (ASan/UBSan) and `make build` (`-O2` release) pass cleanly before finishing a task.

## Mandatory TDD Workflow

All compiler changes must follow **Red → Green → Refactor**:

1. **Test First:** Write a failing test defining the expected behavior before writing production code.
2. **Verify Failure:** Run the test suite to confirm the new test fails for the expected reason.
3. **Minimal Implementation:** Write the smallest clean C11 change needed to make the test pass.
4. **Sanitizers Always On:** Every unit and E2E test compiles and runs with:
   `-std=c11 -Wall -Wextra -Werror -Wpedantic -fsanitize=address,undefined -fno-sanitize-recover=all`.
5. **Test Pyramid:**
   - **Unit tests (`tests/unit/`):** Zero-dependency `tests/test_harness.h` tests per compiler stage.
   - **Golden / snapshot assertions:** Verify `--emit=ast`, `--emit=mir`, and `--emit=c` output.
   - **End-to-End tests (`tests/e2e/`):** Compile and run `.wd` programs / `scroll.toml` workspaces via `ward run` / `ward build` / `ward check`.
   - **Negative tests (`tests/should_fail/` & unit tests):** Assert exact diagnostic codes and source spans for invalid programs (type errors, borrowck violations, `comptime` errors, malformed TOML/manifests).

## Compiler Pipeline & Module Map

Changes must respect this pipeline order:

```text
Source (.wd)
  → Lexer & Pratt Parser           (lexer.c, parser.c, ast.c)
  → File-Based Module Loader       (module.c)
  → Comptime & Monomorphization    (comptime.c, mono.c)
  → Name Resolution & Type Check   (sema.c)
  → MIR Lowering                   (mir.c)
  → Lexical Borrow Checker         (borrowck.c)
  → MIR Move & Drop Elaboration    (mir_drop.c)
  → C11 Code Generation            (codegen_c.c)
  → System C11 Compiler            (driver.c, main.c)
```

| Module (`include/ward/` + `src/`) | Responsibility |
| :--- | :--- |
| `arena` | Bump allocator with alignment support (`arena_alloc`, `arena_free_all`). |
| `intern` | Arena-backed string interner mapping strings to `SymId` (`SYM_INVALID == 0`). |
| `diag` | Source map, `Span { file_id, offset, len }`, line/column lookup, buffered diagnostic formatting. |
| `lexer` | Tokenizer with exact spans, interned identifiers/keywords/lifetimes/strings. |
| `ast`, `parser` | Recursive-descent items/statements + Pratt expression parser; AST printing & cloning. |
| `module` | File-based module loader (`mod`, `pub`, `use`), cycle detection, visibility resolution, and module-qualified mangling. |
| `comptime` | Arena-backed tree-walking `comptime` evaluator, reflection, `.rodata` promotion, `config.feature(...)`. |
| `mono` | On-demand specialization of generic functions and memoized `-> type` structs. |
| `sema` | Scoped name resolution, type checking, trait/impl validation, lifetime/elision checking. |
| `mir` | Flat CFG basic blocks (`bb0..bbN`), locals (`_0.._N`), `StorageLive`/`StorageDead`, `Unsize`, `CallDyn`. |
| `borrowck` | MIR dataflow move/init analysis, lexical loan/aliasing checker, lifetime/dangling-ref checker. |
| `mir_drop` | Explicit `copy`/`move` tagging, reverse-order scope drops, conditional `_drop_x` flags, array/enum drops. |
| `codegen_c` | Flat C11 emitter (labels/`goto`, NPO pointers, ZST elision, array wrappers, static vtable thunks). |
| `toml`, `manifest` | Zero-dependency TOML parser and `scroll.toml` loader (`[scroll]`, `[dependencies]`, `[features]`, `[c-dependencies]`). |
| `platform` | OS abstraction shim (POSIX & Win32) for process execution, temp dirs, canonical paths, and directory traversal. |
| `driver`, `main` | CLI (`build`, `run`, `check`, `clean`, `--emit=ast|mir|c`), scroll resolution, `cc` invocation. |

## C11 Engineering Standards & Invariants

- **Strict C11:** No compiler extensions, no warnings (`-std=c11 -Wall -Wextra -Werror -Wpedantic`), no UB under UBSan, no leaks under ASan/LSan.
- **Memory Management:** Allocate AST, TOML, Manifest, Comptime, Sema, and MIR nodes in bump arenas; avoid scattered `malloc`/`free` graphs.
- **Interning & Spans:** Intern all identifiers, keywords, and lifetimes into `SymId`s; preserve accurate `Span`s on every token, AST node, and diagnostic.
- **Language Invariants:**
  - **No `null` keyword.** `Option<&T>` and `Option<&mut T>` use **Null Pointer Optimization (NPO)** (`const T*` / `T*` with `NULL` = `None`); `Option<&dyn Trait>` does **not** use NPO (fat pointers are 2-pointer structs).
  - **ZST safety:** Never emit empty C11 structs or `void` struct/union members for `()` or zero-sized structs.
  - **Fixed-size arrays `[T; N]`:** Lower to C11 wrapper structs (`ward_arr_<N>_<T>_t { T data[N]; }`) so value semantics work without array decay.
  - **VTables (`&dyn Trait`):** Emit type-safe `static` thunks (`void *` → concrete `*`) rather than function-pointer casts to avoid UBSan UB and `-Wpedantic` errors, and emit vtables only for `(Trait, Target)` pairs actually used in `MIR_RVAL_UNSIZE`.

## Diagnostic Code Ranges

When adding or updating diagnostics, follow the existing code ranges:

- `E0000`: Driver, I/O, or `cc` invocation errors
- `E0101`–`E0104`: Lexer errors
- `E0201`–`E0203`: Parser errors
- `E0301`–`E0312`: Semantic analysis, trait validation, lifetime/elision, visibility (`E0311`), and module resolution (`E0312`) errors
- `E0401`–`E0405`: Borrow checker errors (uninit, use-after-move, aliasing, mutate/move-while-borrowed, dangling/lifetime escape)
- `E0501`–`E0504`: `comptime` and monomorphization errors (assert, boundary escape, div/mod-by-zero, eval/bounds/reflection)
- `E0601`–`E0602`: TOML parser (`E0601`) and `scroll.toml` manifest/dependency errors (`E0602`)

## Documentation Conventions

Keep documentation cleanly separated across these three files in `docs/` and update them whenever syntax, semantics, diagnostics, or CLI behavior change:

- `docs/grammar.md` — Core lexical & EBNF grammar, operator precedence, lexer/parser diagnostics.
- `docs/semantics.md` — Pipeline, `comptime`, monomorphization, type system, traits, `&dyn Trait`, borrowck, drop elaboration, C11 lowering, semantic diagnostics.
- `docs/scroll.md` — `scroll.toml` manifest format, `[c-dependencies]`, feature flags, CLI commands, manifest diagnostics.
