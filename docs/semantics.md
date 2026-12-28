# Ward Language Semantics (Ward v0.1 — Milestone 5 Complete)

This document specifies the compile-time evaluation (`comptime`), traits, monomorphization, static type system, opt-in dynamic dispatch (`&dyn Trait`), MIR lexical borrow-checking, deterministic drop-elaboration, and C11 lowering rules implemented in the `ward` v0.1 compiler (`comptime.c`, `mono.c`, `sema.c`, `mir.c`, `borrowck.c`, `mir_drop.c`, `codegen_c.c`). For lexical and syntactic grammar rules, see [grammar.md](grammar.md). For the `scroll.toml` manifest format and toolchain commands, see [scroll.md](scroll.md).

---

## 1. Compilation Pipeline

```text
Source (.wd)
  → Lexer & Pratt Parser (lexer.c, parser.c)
  → Comptime Evaluation & On-Demand Monomorphization (comptime.c, mono.c)
  → Name Resolution & Type Checking (sema.c)
  → MIR Lowering (mir.c)
  → Lexical Borrow Checker (borrowck.c)
  → MIR Move & Drop Elaboration (mir_drop.c)
  → C11 Code Generation (codegen_c.c)
  → System C11 Compiler (driver.c)
```

---

## 2. Compile-Time Evaluation (`comptime`) & Monomorphization

The `mono_module` / `comptime_eval_module` pass runs **after** Parsing and **before** Sema, MIR lowering, Borrow Checking, Drop Elaboration, and C11 Codegen:

- **Comptime Blocks & Control Flow:** `comptime { ... }` evaluates integer/boolean arithmetic, local `let`/`var` bindings, `if`/`else`, `while`, references, and pure helper function calls at compile time. Division or modulo by zero reports `E0503`; exceeding step or call-depth limits reports `E0504`.
- **Boundary Promotion:**
  - Plain scalar, string, and unit values promote to runtime constant expressions.
  - Shared references `&T` promote to `&'static T` static constants in `.rodata` (`static const <T> ward_rodata_<id> = ...;`).
  - Returning `&mut T`, dangling references, or first-class `type` values to runtime is a compile error (`E0502`).
- **`comptime assert(cond, msg)`:** Fails compilation with `E0501` and the exact source span if `cond` evaluates to `false`.
- **`comptime if` Dead-Branch Pruning:** Untaken branches are completely pruned from the AST prior to Sema and Borrow Checking, so type or borrow errors in dead branches never fire.
- **First-Class `type` Values & Memoized Struct Generation:**
  - Functions returning `-> type` (e.g., `fn RingBuffer(comptime T: type, comptime CAP: usize) -> type { return struct { ... }; }`) are memoized by `(fn_name, comptime_args)` so identical calls produce the same nominal `TypeId` (`Pair(i32) == Pair(i32)`, `Pair(i32) != Pair(u8)`).
  - Anonymous `struct { ... }` expressions emit concrete `AST_ITEM_STRUCT` definitions (and `AST_ITEM_IMPL` blocks for any inline methods) with deterministic mangled names (e.g., `RingBuffer__i32__3`).
- **Type Reflection Intrinsics:**
  - `T.name()` — returns the formatted type name string (`*const u8`).
  - `T.size()` — returns C11-aligned size in bytes (`i32` / `usize`).
  - `T.is_c_abi()` — returns `true` for C-ABI scalars, pointers, `extern "C" struct`, NPO `Option<&T>`, and arrays of C-ABI elements.
  - `T.is_option()` — returns `true` for `Option<U>`.
  - `T.unwrap_type()` — extracts `U` from `Option<U>` (reports `E0504` on non-`Option` types).
  - `T.implements(Trait)` — returns `true` if `T` has an `impl Trait for T` (evaluated after `comptime` struct layouts freeze; reports `E0504` on unknown trait names).
- **Feature Flags (`config.feature("...")`):**
  - `config.feature("name")` evaluates to `true` or `false` at compile time based on the enabled `[features]` in `scroll.toml` (see [scroll.md](scroll.md)) and composes with `comptime if` dead-branch pruning.
- **On-Demand Monomorphization & Bounded `comptime` (`mono.c`):**
  - Generic runtime functions with `comptime` parameters (e.g., `fn max(comptime T: type, a: T, b: T) -> T`) are specialized on demand per unique `(fn_sym, comptime_args)` tuple into concrete functions with deterministic mangled C symbols (e.g., `ward_max__i32`, `ward_max__u8`, `ward_unwrap_or__opt_i32`).
  - **Trait-bounded `comptime` parameters** (`comptime T: Trait`) verify at specialization time that the supplied type `T` implements `Trait` (reporting `E0504` otherwise).
  - Specializations are registered before body expansion so nested and recursive generic calls work cleanly, and every concrete specialization passes through Sema, MIR lowering, Borrow Checking, Drop Elaboration, and C11 Codegen.

---

## 3. Static Type System & Semantics

### Types
- `()` — unit type (Zero-Sized Type / ZST).
- `bool` — boolean (`true` / `false`).
- `i32` — signed 32-bit integer (default type of integer literals; `-2147483648` supported).
- `u8` — unsigned 8-bit integer (integer literals in `0..255` infer `u8` from expected type context).
- `usize` — unsigned pointer-sized integer (lowers to C11 `size_t`; used for array indexing and lengths).
- `[T; N]` — fixed-size array of length `N` (constructed via `[elem; N]`; `[None; N]` is allowed for non-`Copy` `Option<T>`).
- `*const T` / `*mut T` — raw FFI pointers (string literals have type `*const u8`).
- `&T` / `&mut T` — non-null shared and mutable references (enforced by the MIR lexical borrow checker).
- `&dyn Trait` / `&mut dyn Trait` — opt-in dynamic dispatch fat pointers (non-NPO; `&dyn Trait` is `Copy`, `&mut dyn Trait` is move-only).
- `trait` / `impl Trait for Type` — nominal trait interfaces and implementations. Every `impl Trait for Type` is validated for trait existence (`E0302`), duplicate impls (`E0301`), missing required methods (`E0308`), extra unknown methods (`E0308`), parameter count (`E0306`), and exact parameter/return type matching with `Self = Type` (`E0304`).
- `struct` / `extern "C" struct` — nominal product types (native structs with only ZST fields are themselves ZSTs; `extern "C" struct` preserves exact C ABI layout).
- `enum` — nominal tagged sum types with unit variants (`Enum::A`) and tuple payload variants (`Enum::B(T1, T2)`).
- `Option<T>` — built-in generic optional type with constructors `Some(val)` / `Option::Some(val)`, `None` / `Option::None`, and built-in method `opt.take()` (`&mut Option<T> -> Option<T>`, replacing the slot with `None`).
- `Result<T, E>` — built-in generic result type with constructors `Ok(val)` / `Result::Ok(val)` and `Err(err)` / `Result::Err(err)` (inferred from expected `Result<T, E>` context).

### Scoping, Places & Mutability
- Top-level `struct`, `extern "C" struct`, `enum`, `fn`, `extern "C" fn`, and `impl` declarations are resolved across multiple passes, supporting arbitrary forward references.
- Local variables live in lexically nested block scopes. Redeclaring a binding in the same block is an error (`E0301`); shadowing in an inner block is allowed.
- `let` bindings and function parameters are **immutable**; only `var` bindings (or places accessed through `&mut T` / `*mut T`) may be mutated or mutably borrowed (`&mut`) (`E0305`).
- Field access (`base.field`) and array indexing (`base[idx]`) automatically dereference `&T` and `&mut T` references.
- Associated functions (`Type::method(args...)`, `Self::method(args...)`) and instance methods (`obj.method(args...)`, with automatic `&obj` / `&mut obj` receiver borrowing) resolve against `impl` blocks.
- Valid assignment targets (`lhs = rhs;`) are mutable places: `var` identifiers, mutable struct fields (`p.x`), mutable array elements (`arr[i]`), auto-deref fields/elements on `&mut` references, and dereferences of `&mut T` / `*mut T` (`*r`).

### Operator & Control-Flow Type Rules
- `+`, `-`, `*`, `/`, `%`: both operands must have the same integer type (`i32`, `u8`, or `usize`); result has that type.
- `<`, `<=`, `>`, `>=`: both operands must have the same integer type (`i32`, `u8`, or `usize`); result is `bool`.
- `==`, `!=`: both operands must have identical types and support equality (`()`, `bool`, `i32`, `u8`, `usize`, raw pointers, `Option<T>`, and unit-only `enum`s); result is `bool`.
- `&&`, `||`, `!`: operands must be `bool`; result is `bool`. `&&` and `||` short-circuit in MIR.
- Unary `-`: operand must be `i32`; result is `i32`.
- Unary `*`: operand must be `&T`, `&mut T`, `*const T`, or `*mut T`; result is `T`.
- Array indexing `arr[idx]`: `idx` must have type `usize`; result has element type `T`.
- Struct literals (`Struct { ... }` and `Self { ... }`) must initialize every declared field exactly once with matching types (`E0301`, `E0304`, `E0308`); field initializers are evaluated left-to-right in source order.
- `if` and `while` conditions must have type `bool`.
- `match` expressions require **exhaustive** arm coverage (`E0309`): all variants of `Option`, `Result`, `bool`, or user `enum` must be handled (or a `_` wildcard arm provided); integer matches require a `_` wildcard arm. Non-diverging arms must agree on type; if all arms return, the `match` itself satisfies definite-return checking. Matching on `&Option<T>`, `&Result<T, E>`, or `&Enum` (or `&mut ...`) borrows payloads as `&Payload` / `&mut Payload` without moving the outer value.
- `if let Pattern = Expr { ... } [else ...]` binds pattern variables inside the `then` block scope when the pattern matches (also supporting borrowing on `&Expr`).
- `?` unwraps `Option<T>` → `T` inside functions returning `Option<U>` (early-returning `None`), and unwraps `Result<T, E>` → `T` inside functions returning `Result<U, E>` with matching error type `E` (early-returning `Err(e)`) (`E0304`).
- Non-unit functions must return a value of their declared return type on all control-flow paths (`E0307`).

---

## 4. Ownership, Borrowing & Deterministic Drops

### Opt-in Dynamic Dispatch (`&dyn Trait` / `&mut dyn Trait`)
- **Implicit Unsized Coercion (MIR `Unsize`):** `&T` coerces to `&dyn Trait` and `&mut T` coerces to `&mut dyn Trait` or `&dyn Trait` whenever `T` implements `Trait` (otherwise `E0304`). Coercing `&T` to `&mut dyn Trait` is rejected (`E0304`).
- **Dynamic Method Dispatch (`MIR_TERM_CALL_DYN`):** Calling an object-safe trait method (`&Self` or `&mut Self` receiver) on `&dyn Trait` / `&mut dyn Trait` lowers to an indirect call through the fat pointer's vtable. Calling an `&mut Self` method through a shared `&dyn Trait` is rejected (`E0305`). Sequential method calls on `&mut dyn Trait` automatically reborrow the fat pointer without moving it.
- **Borrow Checking on `dyn` References:** `MIR_RVAL_UNSIZE` propagates active loans and lifetime origins from the source `&T`/`&mut T` to the fat pointer, enforcing identical aliasing (`E0403`), mutation-while-borrowed (`E0404`), and dangling-reference (`E0405`) rules as concrete references.

### `impl` Blocks, `Self`, and `Copy` vs Move
- `impl StructName { ... }` associates methods with a declared `struct`. Inside an `impl` block, `Self` resolves to the enclosing struct type (in types, `Self { ... }` literals, and `Self::method(...)` calls).
- **Destructor hook:** `fn drop(self: &mut Self)` (returning `()`) registers a deterministic destructor on the struct. Any `fn drop` with a different parameter count/type or non-unit return type is rejected (`E0304`, `E0306`).
- **Copy vs Move classification:**
  - `Copy`: primitives (`()`, `bool`, `i32`, `u8`, `usize`), raw pointers (`*const T`, `*mut T`), shared references (`&T`), arrays `[T; N]` of `Copy` elements, and composite types (`struct`, `enum`, `Option<T>`, `Result<T, E>`) that have no `drop` hook and contain only `Copy` fields/payloads.
  - Non-`Copy` / Owned: mutable references (`&mut T`), structs with a `drop` method, and any composite/array type transitively containing a droppable field, element, or payload.

### MIR Scope Markers & Lexical Borrow Checker (`borrowck.c`)
MIR lowering emits `StorageLive(_x)` / `StorageDead(_x)` at lexical block boundaries for all user locals (and ref scrutinees) and records each local's lexical `scope_depth`. Before Drop Elaboration and C11 codegen, `borrowck_check_module` runs three CFG dataflow passes on every concrete function (including monomorphized specializations):

1. **Move & Initialization Analysis (`E0401`, `E0402`):** Tracks `{Uninit, Init, Moved, MaybeMoved, MaybeUninit}` across branches and `while` loops; rejects reading uninitialized `var` bindings, use-after-move (including conditional and loop moves, moving out of `Option`/`Result`, and moving out of borrowed `*ref`); permits `Copy` reuse and re-initializing a `var` after move.
2. **Lexical Aliasing & Mutability (`E0403`, `E0404`, `E0305`):** Tracks active `Shared` (`&T`) and `Mutable` (`&mut T`) loans per local until `StorageDead`; allows multiple simultaneous `&T` or a single `&mut T`, forbids `&mut` alongside any other borrow (including conflicting call args), forbids assigning to or moving a borrowed local, and forbids reading a mutably-borrowed local. `&mut T` is move-only to prevent aliasing via copy.
3. **Lifetimes & Dangling Reference Prevention (`E0310`, `E0405`):** Sema validates `<'a>` lifetime declarations on `fn`/`struct`/`impl` and enforces lifetime elision (`&self`/`&mut self` → `self`, single input ref → that ref, 2+ input refs without `<'a>` → `E0310`). On MIR, `borrowck_lifetimes` rejects returning references (or structs holding references) to stack locals, by-value parameters, or incompatible lifetime parameters, and rejects escaping inner borrows to outer variables or same-scope reverse-order dangling references (`E0405`).

### MIR Move & Drop Elaboration (`mir_drop.c`)
- MIR operands on non-`Copy` places are tagged `move` (vs `copy` for `Copy` places).
- After borrow checking and before C11 codegen, a forward 3-state dataflow pass (`INIT` / `MOVED` / `MAYBE`) elaborates lexical scope exits, reassignments, early `return`s, and `?` error paths into explicit `drop(<place>) -> bbN;` terminators in **reverse declaration order** (preserving `StorageLive` / `StorageDead` in `--emit=mir`).
- Conditionally moved locals (reaching a scope drop in `MAYBE` state) receive a hidden `bool` drop flag (`_drop_<name>`) set on initialization, cleared on `move`, and checked via `switchInt` before running `drop`.
- Composite drops run `Self::drop` (if defined) followed by droppable fields; arrays `[T; N]` emit a MIR index loop (`0..N-1`) dropping each element; `Option<T>`, `Result<T, E>`, and `enum` values switch on `discriminant(...)` so destructors only run on the active variant.

---

## 5. C11 Lowering Conventions

- **Native & monomorphized functions:** mangled as `static <ret> ward_<name>(...)` (with monomorphized suffixes like `ward_max__i32`, `ward_unwrap_or__opt_i32`) with forward declarations; a C `int main(void)` wrapper invokes `ward_main()`.
- **`extern "C"` items:** `extern "C" fn` and `extern "C" struct` are emitted unmangled to preserve C ABI compatibility.
- **Comptime `.rodata` statics:** shared references promoted from `comptime` blocks emit `static const <T> ward_rodata_<id> = <init>;` and lower to `(&ward_rodata_<id>)`.
- **Native & generated `struct`:** emitted as `ward_struct_<Name>` (e.g., `ward_struct_RingBuffer__i32__3`). ZST fields are omitted; an empty/all-ZST struct gets a single `uint8_t _zst;` dummy member for ISO C11 compliance.
- **Fixed-size arrays `[T; N]`:** wrapped in `typedef struct ward_arr_<N>_<T>_t { <T> data[N]; } ward_arr_<N>_<T>_t;` so arrays support C11 value assignment, struct embedding, and by-value passing/return cleanly without C array-decay restrictions.
- **Tagged `enum`:** emitted as `ward_enum_<Name>` with `uint32_t tag;` and, when at least one variant has non-ZST payloads, a `union { struct { ... } v<tag>; } data;` omitting ZST-only variants and ZST payload fields.
- **References (`&T` / `&mut T`):** lowered to `const T *` / `T *`.
- **Dynamic Dispatch VTables & Fat Pointers (`&dyn Trait` / `&mut dyn Trait`):**
  - Each `trait Name` emits `typedef struct ward_VTable_<Name> { size_t size; size_t align; void (*drop_in_place)(void *); ...method_ptrs... } ward_VTable_<Name>;` and fat pointer structs `ward_dyn_<Name>_ref_t` (`const void *data; const ward_VTable_<Name> *vtable;`) / `ward_dyn_<Name>_mut_t` (`void *data; const ward_VTable_<Name> *vtable;`).
  - Each `(Trait, ConcreteType)` pair used in an `Unsize` coercion emits a `drop_in_place` shim (invoking `ward_<Type>__drop` if defined), type-safe `static` method thunks (avoiding undefined function-pointer casts under strict C11/UBSan), and a `static const ward_VTable_<Trait> ward_vtable_<Trait>__<Type>` instance using `sizeof` and `_Alignof`.
  - Dynamic calls lower directly to `recv.vtable->method(recv.data, ...)`.
- **`Option<T>` Null Pointer Optimization (NPO):** `Option<&T>` and `Option<&mut T>` (for concrete non-`dyn` `T`) lower directly to `const T *` / `T *` (zero wrapper struct; `sizeof(Option<&T>) == sizeof(void *)`), with `None` represented as `NULL` and `== None` / `!= None` lowered to direct `== NULL` / `!= NULL` checks. `Option<&dyn Trait>` uses the tagged struct representation.
- **Non-NPO `Option<T>`:** emitted as `ward_opt_<T>_t { bool is_some; <T> value; }`. When `T` is a ZST (e.g. `Option<()>`), the `value` field is elided (`{ bool is_some; }`).
- **`Result<T, E>`:** emitted as `ward_res_<T>_<E>_t` with `uint8_t tag;` (`0` = `Ok`, `1` = `Err`) and ZST-safe payload layout:
  - Both `T` and `E` non-ZST: `union { <T> ok; <E> err; } data;`
  - `T` ZST, `E` non-ZST (e.g. `Result<(), i32>`): `{ uint8_t tag; <E> err; }` (no `void` union member)
  - `T` non-ZST, `E` ZST (e.g. `Result<i32, ()>`): `{ uint8_t tag; <T> ok; }`
  - Both ZST: `{ uint8_t tag; }`
- **Control flow & drops:** flat MIR basic blocks lower directly to `bbN:` labels and `goto` / `if (...) goto ...; else goto ...;`. `impl` methods mangle as `static <ret> ward_<Struct>__<method>(...)`, and `drop(<place>)` lowers to `ward_<Struct>__drop(&<place>); goto bbN;`. Generated C11 suppresses unused parameter/local/label warnings so output compiles cleanly under `-std=c11 -Wall -Wextra -Werror -Wpedantic`.

---

## 6. Semantic, Borrowck, Comptime & Driver Diagnostics

| Code | Stage | Meaning |
| :--- | :--- | :--- |
| `E0000` | Driver | I/O error, temporary file error, or C compiler failure |
| `E0301` | Sema | Duplicate type, function, field, variant, parameter, or same-scope local binding |
| `E0302` | Sema | Unknown type or struct name |
| `E0303` | Sema | Undefined variable, function, associated function, or enum |
| `E0304` | Sema | Type mismatch, invalid deref/equality/index, or out-of-range integer literal |
| `E0305` | Sema | Assignment or `&mut` borrow of an immutable place, or invalid assignment target |
| `E0306` | Sema | Call to non-function or function/method/enum-variant argument count mismatch |
| `E0307` | Sema | Non-unit function missing return value on some path |
| `E0308` | Sema | Missing/unknown struct field, field/method access on non-struct, or unknown enum variant |
| `E0309` | Sema | Non-exhaustive `match` expression |
| `E0310` | Sema | Undeclared lifetime name, missing struct field lifetime, lifetime arity mismatch, or ambiguous lifetime elision |
| `E0401` | Borrowck | Use of uninitialized or possibly-uninitialized variable |
| `E0402` | Borrowck | Use of moved or possibly-moved value, or moving out of borrowed content |
| `E0403` | Borrowck | Aliasing conflict (`&mut` with `&` or `&mut`, or reading while mutably borrowed) |
| `E0404` | Borrowck | Assigning to or moving out of a value while it is actively borrowed |
| `E0405` | Borrowck | Dangling reference, lifetime escape to outer scope/return, or incompatible return lifetime |
| `E0501` | Comptime | `comptime assert` failed |
| `E0502` | Comptime | Invalid comptime-to-runtime boundary escape (`&mut T`, dangling ref, or `type` value) |
| `E0503` | Comptime | Division or modulo by zero during comptime evaluation |
| `E0504` | Comptime | General comptime evaluation, reflection, or monomorphization error |
