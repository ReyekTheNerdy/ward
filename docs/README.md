# Ward Documentation

This directory contains the reference documentation for **Ward v0.1**, split into three focused documents matching the compiler's boundaries.

## Reference Documents

| Document | Scope |
| :--- | :--- |
| [`grammar.md`](grammar.md) | Lexical rules (tokens, keywords, lifetimes, literals), EBNF syntax grammar, Pratt expression precedence, and lexer/parser diagnostics (`E0101`–`E0203`). |
| [`semantics.md`](semantics.md) | Compilation pipeline, `comptime` interpreter & reflection, on-demand monomorphization, type system, traits & `&dyn Trait` dynamic dispatch, MIR lexical borrow checker, deterministic drop elaboration, C11 lowering rules, and diagnostics (`E0000`, `E0301`–`E0504`). |
| [`scroll.md`](scroll.md) | CLI commands (`ward build`, `run`, `check`, `clean`), `scroll.toml` manifest schema, local path `[dependencies]`, `[features]` (`config.feature(...)`), vendored `[c-dependencies]`, and manifest diagnostics (`E0601`–`E0602`). |

## Topic Guide

- **Syntax, operators, and literals:** [`grammar.md`](grammar.md)
- **`comptime`, first-class `type`, reflection, and monomorphization:** [`semantics.md`](semantics.md) (§2)
- **Types, `Option<T>` NPO, `Result<T, E>`, ZST safety, traits, and `&dyn Trait`:** [`semantics.md`](semantics.md) (§3)
- **Ownership, MIR borrow checking, `<'a>` lifetimes, and drop elaboration:** [`semantics.md`](semantics.md) (§4)
- **C11 ABI lowering and vtable layout:** [`semantics.md`](semantics.md) (§5)
- **Diagnostic code reference:** [`grammar.md`](grammar.md) (`E0101`–`E0203`), [`semantics.md`](semantics.md) (§6, `E0000`, `E0301`–`E0504`), [`scroll.md`](scroll.md) (`E0601`–`E0602`)
- **Multi-file projects, feature flags, and C library builds:** [`scroll.md`](scroll.md)

## Runnable Examples

The [`../examples/`](../examples/) directory contains self-contained `.wd` programs demonstrating each milestone of Ward v0.1:

- [`sum_loop.wd`](../examples/sum_loop.wd), [`fibonacci.wd`](../examples/fibonacci.wd), [`logic_and_types.wd`](../examples/logic_and_types.wd) — Core control flow, functions, and primitive types.
- [`hello_ffi.wd`](../examples/hello_ffi.wd) — Calling C `puts` via `extern "C" fn`.
- [`structs_and_enums.wd`](../examples/structs_and_enums.wd), [`option_npo.wd`](../examples/option_npo.wd), [`match_and_try.wd`](../examples/match_and_try.wd) — Composite types, NPO `Option<&T>`, `match`, `if let`, and `?` propagation.
- [`deterministic_drops.wd`](../examples/deterministic_drops.wd) — Custom `drop(&mut Self)` hooks, reverse-order cleanup, and conditional drop flags.
- [`borrowck_lifetimes.wd`](../examples/borrowck_lifetimes.wd) — Lexical borrowing and explicit `<'a>` lifetimes.
- [`ring_buffer.wd`](../examples/ring_buffer.wd), [`comptime_reflection.wd`](../examples/comptime_reflection.wd) — Type-generating `comptime` functions, `comptime assert`, and `comptime if` reflection.
- [`dyn_dispatch.wd`](../examples/dyn_dispatch.wd) — Traits and `&dyn Trait` dynamic dispatch.
