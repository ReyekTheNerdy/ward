# Ward Language Compiler (`ward`) — Engineering & Architecture Rules

## Project Identity
- **Language:** Ward (`.wd` source files)
- **Toolchain:** `ward` (single-binary driver; packages are called **scrolls**, manifests are `scroll.toml` / `scroll.lock`)
- **Bootstrap Target:** v0.1 compiler written in **C11** with zero external dependencies beyond libc and a system C compiler (`cc`/`clang`/`gcc`). Transpiles MIR to C11 (LLVM backend deferred to v0.2+).

## Core Compiler Architecture (Strict Pipeline)
Every feature must respect this exact pipeline order:
1. **Lexer & Parser** (hand-written recursive descent + Pratt parser) → **AST**
2. **Name Resolution & `comptime` Evaluator** (compiler-managed arena interpreter; no borrow checker inside `comptime`) → **HIR**
3. **Type Checking & Trait Resolution**
4. **MIR Lowering** (flat CFG of basic blocks `bb0..bbN` with mutable locals `_0.._N`, explicit `copy`/`move`, `Goto`/`SwitchInt`/`Call`/`Drop`/`Return` terminators)
5. **Bootstrap Borrow Checker** (lexical lifetimes on MIR) & **Drop Elaboration** (hidden `bool _drop_x` flags for conditional moves)
6. **Monomorphization** (mangled C symbols, vtables for `&dyn Trait`)
7. **C11 Codegen** → invoked via system `cc`

## Non-Negotiable Language Semantics
- **Ownership:** Rust-style ownership, `let` (immutable) / `var` (mutable), explicit `&T` and `&mut T`, deterministic `Drop`.
- **No `null`:** `Option<T>` (`Some`/`None`) is built into the compiler from day one. Apply **Null Pointer Optimization (NPO)**: `Option<&T>` / `Option<&mut T>` lower directly to C pointers (`NULL` = `None`).
- **Errors:** Built-in `Result<T, E>` with `?` early-return propagation (must run drops via MIR cleanup blocks). Handle Zero-Sized Types (ZSTs) safely in C11 structs/unions.
- **`comptime`:** Zig-style `comptime` parameters in regular argument lists (`fn max(comptime T: Ord, a: T, b: T) -> T`), first-class `type` values, `comptime if`/`assert`. Lifetimes are declarative-only (never branched on in `comptime`).
- **Dynamic Dispatch:** Opt-in `&dyn Trait` / `&mut dyn Trait` lowered to `{ void* data; const VTable* vtable; }` fat pointers.
- **C ABI:** First-class `extern "C"` functions and structs.

## C11 Implementation Standards
- Allocate AST, HIR, and MIR nodes from **bump arenas** (no scattered `malloc`/`free` graphs).
- Intern all identifiers/keywords into integer `SymId`s.
- Track `(file_id, byte_offset, len)` spans on every token/AST node for diagnostics.
- Compile the compiler itself with `-std=c11 -Wall -Wextra -Werror`.

## Strict TDD Workflow (Mandatory)
All development MUST follow a strict **Red → Green → Refactor** loop:
1. **Test First:** Never write production compiler code without first writing a failing test that defines the exact expected behavior.
2. **Verify Failure:** Run the test suite and confirm the new test fails for the right reason before implementing.
3. **Minimal Implementation:** Write the smallest amount of clean C11 code to make the test pass.
4. **Sanitizers Always On:** Run all unit and integration tests with `-fsanitize=address,undefined` (ASan + UBSan) to catch memory bugs in the compiler immediately.
5. **Test Pyramid:**
   - **Unit tests (C):** Arena, interner, lexer, parser, type checker, MIR builder, borrow checker.
   - **Golden / Snapshot tests:** `.wd` fixtures asserting `--emit=ast`, `--emit=mir`, and `--emit=c` output.
   - **End-to-End tests:** Compile `.wd` → native binary via `ward run`, assert exit code and `stdout`.
   - **Negative (`should_fail`) tests:** `.wd` files that MUST fail compilation with a specific diagnostic code/span (mandatory for type errors, use-after-move, aliasing, and dangling references).

## Roadmap Milestones (v0.1)
- **M0:** C11 project layout, TDD test runner, arena allocator, string interner, source map/diagnostics, CLI skeleton (`ward build`, `ward run`, `--emit=ast|mir|c`).
- **M1:** End-to-end vertical slice (primitives, functions, `let`/`var`, `if`/`while`, `extern "C"`, minimal MIR → C11).
- **M2:** Structs, enums, built-in `Option<T>` (with NPO), `Result<T, E>`, `?`, and MIR Drop Elaboration.
- **M3:** Bootstrap lexical borrow checker on MIR + negative test suite.
- **M4:** `comptime` interpreter (arena-backed), first-class `type`, and monomorphization.
- **M5:** Traits, `&dyn Trait` fat pointers/vtables, and `scroll.toml` + `[c-dependencies]`.
