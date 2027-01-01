# Ward Language Semantics (Ward v0.2)

This document specifies file-based modules (`mod`, `pub`, `use`), compile-time evaluation (`comptime`), traits, monomorphization, static type system, opt-in dynamic dispatch (`&dyn Trait`), MIR lexical borrow-checking, deterministic drop-elaboration, and C11 lowering rules implemented in the `ward` v0.2 compiler (`module.c`, `comptime.c`, `mono.c`, `sema.c`, `mir.c`, `borrowck.c`, `mir_drop.c`, `codegen_c.c`). For lexical and syntactic grammar rules, see [grammar.md](grammar.md). For the `scroll.toml` manifest format and toolchain commands, see [scroll.md](scroll.md).

---

## 1. Compilation Pipeline

```text
Source (.wd)
  → Lexer & Pratt Parser (lexer.c, parser.c)
  → File-Based Module Loader & Visibility Resolution (module.c)
  → Comptime Evaluation & On-Demand Monomorphization (comptime.c, mono.c)
  → Name Resolution & Type Checking (sema.c)
  → MIR Lowering (mir.c)
  → Lexical Borrow Checker (borrowck.c)
  → MIR Move & Drop Elaboration (mir_drop.c)
  → C11 Code Generation (codegen_c.c)
  → System C11 Compiler (driver.c)
```

### File-Based Modules (`mod`, `pub`, `use`)
- **`mod foo;` / `pub mod foo;`:** Resolves `foo.wd` or `foo/mod.wd` relative to the declaring file's directory (for non-`mod.wd` child modules `a.wd`, checks `<dir>/a/foo.wd` and `<dir>/a/foo/mod.wd` before sibling `<dir>/foo.wd`). Missing, ambiguous, or circular module declarations fail with `E0312`.
- **Visibility (`pub`):** All items (`fn`, `struct`, `enum`, `trait`, `type`, `const`, `static`, `mod`, `use`), struct fields, and inherent `impl` methods (including fields and methods of `comptime`-generated anonymous structs) are **private** to their defining module by default. Marking them `pub` exports them to external modules; trait `impl` methods follow the trait's interface. Accessing a private item, module, field, struct initializer with private fields, or method from another module fails with `E0311`.
- **Imports (`use`) & Qualified Paths:** `use foo::Bar;`, `use foo::Bar as LocalBar;`, `use foo::{A as X, B};`, nested `use a::b::C;`, `pub use` re-exports (including renamed `pub use a::Foo as Bar;`), `super::` / `scroll::` prefixes (where `scroll::` refers to the current scroll's root module), external scroll dependencies declared in `scroll.toml` (`use <dep>::Item;`, `use <dep>::Item as LocalName;`, `<dep>::sub::fn()`), and direct qualified paths (`foo::bar()`, `foo::Point { ... }`, `foo::Color::Red`) resolve against module export tables with full visibility checks. Importing two distinct items under the same unaliased local name reports `E0301` (use `as` to rename).
- **Module-Qualified Mangling:** Non-root modules and dependency scrolls receive qualified canonical names (`<mod>__<name>` or `<dep>__<name>`, lowering to `ward_<mod>__<name>` in C11) so distinct modules and dependency scrolls may define helpers or types with identical names without collision. `extern "C"` declarations remain unmangled and are deduplicated across modules and scrolls.

---

## 2. Compile-Time Evaluation (`comptime`) & Monomorphization

The `mono_module` / `comptime_eval_module` pass runs **after** Parsing and **before** Sema, MIR lowering, Borrow Checking, Drop Elaboration, and C11 Codegen:

- **Comptime Blocks & Control Flow:** `comptime { ... }` evaluates integer, floating-point, and boolean arithmetic, bitwise operations, `as` casts, local `let`/`var` bindings, `if`/`else`, `while`, range `for x in start..end`, `break`/`continue`, references, and pure helper function calls at compile time. Division or modulo by zero reports `E0503`; exceeding step or call-depth limits reports `E0504`.
- **Boundary Promotion:**
  - Plain scalar, string, and unit values promote to runtime constant expressions.
  - Shared references `&T` promote to `&'static T` static constants in `.rodata` (`static const <T> ward_rodata_<id> = ...;`).
  - Returning `&mut T`, dangling references, or first-class `type` values to runtime is a compile error (`E0502`).
- **`comptime assert(cond, msg)`:** Fails compilation with `E0501` and the exact source span if `cond` evaluates to `false`.
- **`comptime if` Dead-Branch Pruning:** Untaken branches are completely pruned from the AST prior to Sema and Borrow Checking, so type or borrow errors in dead branches never fire.
- **First-Class `type` Values, Lifetimes, & Memoized Struct Generation:**
  - Functions returning `-> type` (e.g., `fn RingBuffer(comptime T: type, comptime CAP: usize) -> type { return struct { ... }; }`) are memoized by `(fn_name, comptime_args)` so identical calls produce the same nominal `TypeId` (`Pair(i32) == Pair(i32)`, `Pair(i32) != Pair(u8)`). Literal `()` passed to a `comptime T: type` or trait-bounded `comptime T: Trait` parameter evaluates to the unit type `()` (memoizing identically with `type Unit = ();`). Raw pointer types (`*const T`, `*mut T`), slice types (`&[T]`, `&mut [T]`), and `comptime -> type` calls (`Slot(K, V)`, `Boxed(*const u8)::new(...)`, `Boxed(*const u8) { val: ... }`) are usable directly in expression position for `comptime` arguments, reflection (`(*const u8).size()`, `Slot(K, V).size()`, `(&[i32]).size()`), associated calls, and direct struct literal construction.
  - Anonymous `struct<'a, ...> { ... }` expressions support lifetime parameters (usable via `SliceIter(T)<'a>` or `let It = SliceIter(T); let x: It<'a> = ...`), emit concrete `AST_ITEM_STRUCT` definitions (preserving field lifetimes), emit inherent `AST_ITEM_IMPL` blocks for inline methods, and emit trait `AST_ITEM_IMPL` blocks for inline `impl Trait { ... }` blocks with deterministic mangled names (e.g., `RingBuffer__i32__3`, `SliceIter__i32`).
  - Top-level `impl [Trait for] TypeCall(...)` blocks (e.g., `impl Display for Wrapper(i32)` or `impl<'a> Iter for SliceIter(i32)<'a>`) resolve their target type during `comptime` evaluation before body checking and trait reflection.
- **Type Reflection Intrinsics:**
  - `T.name()` — returns the formatted type name string (`*const u8`).
  - `T.size()` — returns C11-aligned size in bytes (`i32` / `usize`).
  - `T.align()` — returns C11 alignment requirement in bytes (`i32` / `usize`).
  - `T.is_c_abi()` — returns `true` for C-ABI scalars, pointers, `extern "C" struct`, NPO `Option<&T>`, and arrays of C-ABI elements.
  - `T.needs_drop()` — returns `true` if `T` defines `fn drop(&mut self)` or transitively contains any droppable field, element, or payload.
  - `T.is_copy()` — returns `true` if `T` is `Copy` (returns `false` for `&mut T`, `&mut [T]`, droppable types, and composites containing non-`Copy` members).
  - `T.is_option()` — returns `true` for `Option<U>`.
  - `T.unwrap_type()` — extracts `U` from `Option<U>` (reports `E0504` on non-`Option` types).
  - `T.is_result()` — returns `true` for `Result<U, E>`.
  - `T.ok_type()` / `T.err_type()` — extracts `U` or `E` from `Result<U, E>` (reports `E0504` on non-`Result` types).
  - `T.implements(Trait)` — returns `true` if `T` has an `impl Trait for T` (evaluated after `comptime` struct layouts freeze; reports `E0504` on unknown trait names).
- **Feature Flags & Target Queries (`config.*`):**
  - `config.feature("name")` evaluates to `true` or `false` at compile time based on the enabled `[features]` in `scroll.toml` (see [scroll.md](scroll.md)).
  - `config.target_os()` returns the canonical lowercase target OS string (`"linux"`, `"macos"`, `"windows"`, `"freebsd"`, `"openbsd"`, `"netbsd"`, or `"unknown"`).
  - `config.target_arch()` returns the canonical lowercase target architecture string (`"x86_64"`, `"aarch64"`, `"x86"`, `"arm"`, `"riscv64"`, `"riscv32"`, `"wasm32"`, `"wasm64"`, or `"unknown"`).
  - `config.target_ptr_width()` returns the target pointer width in bits (`64` or `32`).
  - All `config.*` queries compose with `const`, `comptime assert`, `comptime if` dead-branch pruning (allowing platform-specific POSIX vs. Win32 FFI selection), and direct runtime expressions (folding to string/integer/boolean literals). Wrong argument counts report `E0504`.
- **On-Demand Monomorphization & Bounded `comptime` (`mono.c`, `comptime.c`):**
  - Generic runtime functions **and inherent `impl` methods** (including inline methods inside `comptime`-generated `struct { ... }` blocks, capturing outer `comptime` bindings) with `comptime` parameters (e.g., `fn max(comptime T: type, a: T, b: T) -> T`, `arena.alloc(Point, val)`, `Arena::size_of(Point)`) are specialized on demand per unique `(fn_sym, comptime_args)` or `(struct_sym, method_sym, comptime_args)` tuple into concrete functions/methods with deterministic mangled C symbols (e.g., `ward_max__i32`, `ward_BumpArena__alloc__Point`, `ward_Holder__i32__size_sum__u8`). Dot-call instance methods may place `comptime` parameters either before or after `self` as long as `self` is the first non-`comptime` parameter.
  - **Parameterized Generic `impl` Templates (`impl(comptime ...)`):** `impl` blocks may declare `comptime` parameters targeting built-in generics, slices, arrays, or `comptime -> type` constructors (e.g., `impl(comptime T: type) Option<T>`, `impl(comptime T: Eq) Eq for Option<T>`, `impl(comptime T: Eq) Eq for Boxed(T)`, `impl(comptime T: type, comptime E: type) Result<T, E>`, `impl<'a>(comptime T: type) Option<&'a T>`, `impl(comptime T: type) &[T]`, `impl(comptime T: type, comptime N: usize) [T; N]`). Targets are matched structurally against concrete types (including repeated parameters like `Result<T, T>` and memoized `-> type` struct instantiations) and checked against any trait/value bounds (recursively for nested types like `Option<Option<i32>>` and `Boxed(Boxed(i32))`):
    - **Trait `impl` templates** are materialized eagerly in a fixed-point pass for every observed concrete type satisfying the bounds (and on demand during `T.implements(Trait)` or bounded `comptime` checks), enabling `&dyn Trait`, reflection, and direct trait method calls.
    - **Inherent `impl` templates** are materialized lazily per called method (avoiding unused codegen and allowing methods with stricter `comptime assert` preconditions to coexist without failing on uncalled types), and support methods that introduce additional method-level `comptime` parameters (e.g., `opt.ok_or(u8, err)`, `opt.map(i32, f)`).
  - **Trait-bounded `comptime` parameters** (`comptime T: Trait` or multi-trait `comptime T: Trait1 + Trait2 + ...`) verify at specialization / `-> type` evaluation time that every listed bound names a known trait and that the supplied type `T` implements all listed traits (reporting `E0504` otherwise). Parameterized `impl(comptime T: Trait1 + Trait2)` blocks match only when `T` satisfies every bound.
  - Specializations are registered before body expansion so nested and recursive generic calls work cleanly, and every concrete specialization passes through Sema, MIR lowering, Borrow Checking, Drop Elaboration, and C11 Codegen.

---

## 3. Static Type System & Semantics

### Types
- `()` — unit type (Zero-Sized Type / ZST).
- `bool` — boolean (`true` / `false`).
- Signed integers: `i8` (`int8_t`), `i16` (`int16_t`), `i32` (`int32_t`, default integer literal type), `i64` (`int64_t`), `isize` (`ptrdiff_t`).
- Unsigned integers: `u8` (`uint8_t`, type of byte literals `b'a'`), `u16` (`uint16_t`), `u32` (`uint32_t`, default character literal type for `'a'`/`'λ'`, adapting to expected integer types when in range), `u64` (`uint64_t`), `usize` (`size_t`, used for array indexing and lengths).
- Floating-point numbers: `f32` (`float`), `f64` (`double`, default floating-point literal type, adapting to `f32` when checked against `f32`).
- `[T; N]` — fixed-size array of length `N` (constructed via explicit element lists `[e1, e2, ...]`, empty `[]` with an expected `[T; 0]` type, or repeat syntax `[elem; N]`; `[None; N]` is allowed for non-`Copy` `Option<T>`, and explicit element lists `[e1, e2, ...]` support owned/non-`Copy` elements as well as `const` / `static` / `static mut` lookup tables).
- `&[T]` / `&mut [T]` / `&str` — borrowed slices (`&str` is a UTF-8 `&[u8]` slice). String literals default to `&str`, and adapt to `*const u8` when checked against an expected `*const u8` type (such as `extern "C"` C-string parameters). Slices support `.len()`, `.is_empty()`, `.as_ptr()`, `.as_mut_ptr()` (mutable slices/arrays), bounds-checked indexing `s[i]`, and bounds-checked sub-slicing `s[start..end]` / `s[..end]` / `s[start..]` / `s[..]`. Fixed-size array references coerce implicitly (`&[T; N]` → `&[T]`, `&mut [T; N]` → `&mut [T]` / `&[T]`), and `&mut [T]` coerces to `&[T]`. Like `&dyn Trait`, `Option<&[T]>` / `Option<&mut [T]>` / `Option<&str>` do **not** use NPO.
- `*const T` / `*mut T` — raw FFI pointers.
- `fn(T1, T2) -> R` / `unsafe fn(T1, T2) -> R` (and optional `extern "C"` ABI prefix) — non-null, `Copy`, C-ABI function pointer types. Native functions and associated functions coerce directly to matching function pointer types; safe functions also coerce to `unsafe fn(...)`, while `unsafe fn` and `extern "C" fn` require an `unsafe fn(...)` pointer type (`E0304`) and calling an `unsafe fn(...)` pointer requires `unsafe` (`E0304`). Function pointers support equality (`==`/`!=`), struct-field invocation (`vt.alloc(n)` or `(vt.alloc)(n)`), static initializers, and Null Pointer Optimization inside `Option<fn(...)>`.
- `&T` / `&mut T` — non-null shared and mutable references (enforced by the MIR lexical borrow checker).
- `&dyn Trait` / `&mut dyn Trait` — opt-in dynamic dispatch fat pointers (non-NPO; `&dyn Trait` is `Copy`, `&mut dyn Trait` is move-only).
- `trait` / `impl Trait for Type` — nominal trait interfaces and implementations. Trait method signatures may reference `Self` in any parameter or return position (e.g., `fn eq(self: &Self, other: &Self) -> bool;`, `fn clone(self: &Self) -> Self;`). Traits whose methods use `Self` outside a `&Self`/`&mut Self` receiver are not object-safe (`&dyn Trait` is rejected with `E0304`), while remaining usable with `impl Trait for Type`, direct method calls, `T.implements(Trait)`, and bounded `comptime T: Trait`. Every `impl Trait for Type` (for any concrete `Type`, including structs, enums, primitives, `&str`, `()`, slices, and concrete `Option<T>` / `Result<T, E>`) is validated for trait existence (`E0302`), duplicate impls (`E0301`), missing required methods (`E0308`), extra unknown methods (`E0308`), parameter count (`E0306`), and exact parameter/return type matching with `Self = Type` (`E0304`).
- `struct` / `extern "C" struct` — nominal product types (native structs with only ZST fields are themselves ZSTs; `extern "C" struct` preserves exact C ABI layout).
- `enum` — nominal tagged sum types with unit variants (`Enum::A`) and tuple payload variants (`Enum::B(T1, T2)`).
- `Option<T>` — built-in generic optional type with constructors `Some(val)` / `Option::Some(val)`, `None` / `Option::None`, and built-in method `opt.take()` (`&mut Option<T> -> Option<T>`, replacing the slot with `None`).
- `Result<T, E>` — built-in generic result type with constructors `Ok(val)` / `Result::Ok(val)` and `Err(err)` / `Result::Err(err)` (inferred from expected `Result<T, E>` context).
- `[pub] type Alias[<'a, ...>] = TargetType;` — transparent top-level type alias (resolved through chains and `comptime` type calls such as `type IntPair = Pair(i32);`). Type aliases are interchangeable with their underlying type (including in `comptime` reflection and `==`), support struct literals (`Alias { ... }`), associated functions (`Alias::new()`), enum variants/patterns (`Alias::Variant`), and `impl` blocks. Duplicate alias names report `E0301`; direct or mutual cycles report `E0302`.

### Scoping, Places & Mutability
- Top-level `struct`, `extern "C" struct`, `enum`, `trait`, `const`, `static`, `fn`, `extern "C" fn`, and `impl` declarations are resolved across multiple passes, supporting arbitrary forward references.
- **Wildcard discard (`_`):** `let _ = expr;`, `var _ = expr;`, `for _ in ...`, and `_` function parameters may be repeated arbitrarily in the same scope without colliding (`E0301`) and cannot be read as variables (`E0303`). In `let _ = expr;` / `var _ = expr;`, the initializer is evaluated, moved if non-`Copy`, immediately dropped at the statement boundary, and immediately `StorageDead`ed (releasing any borrows before the next statement).
- Top-level `const NAME: T = expr;` is evaluated at compile time via `comptime`, available in compile-time expressions/array lengths, and inlined with exact type `T` at runtime use sites (including `const` array lookup tables). Top-level `static NAME: T = expr;` and `static mut NAME: T = expr;` evaluate constant initializers (scalars, strings, raw-pointer casts, `Option` `None`/`Some`, `[val; N]` / `[e1, e2, ...]` arrays, `struct` literals, and `enum` variants) and emit file-scope C11 `static const` / `static` storage (`ward_static_<NAME>`). Taking `&NAME` (or `&mut NAME` on `static mut`) yields a `'static` reference. Both `const` and immutable `static` are immutable (`E0305` on assignment); any read, write, borrow, field/index access, or method call on `static mut` requires an `unsafe` block or `unsafe fn` (`E0304`).
- Local variables live in lexically nested block scopes. Redeclaring a binding in the same block is an error (`E0301`); shadowing in an inner block is allowed.
- `let` bindings and function parameters are **immutable**; only `var` bindings (or places accessed through `&mut T` / `*mut T`) may be mutated or mutably borrowed (`&mut`) (`E0305`).
- Field access (`base.field`) and array indexing (`base[idx]`) automatically dereference `&T` and `&mut T` references.
- Associated functions (`Type::method(args...)`, `Self::method(args...)`) and instance methods (`obj.method(args...)`, with automatic `&obj` / `&mut obj` receiver borrowing and automatic `&mut (*self)` reborrowing when calling `&mut self` methods on an existing `&mut` reference) resolve against `impl` blocks.
- Valid assignment targets (`lhs = rhs;`) are mutable places: `var` identifiers, mutable struct fields (`p.x`), mutable array elements (`arr[i]`), auto-deref fields/elements on `&mut` references, and dereferences of `&mut T` / `*mut T` (`*r`).

### Operator & Control-Flow Type Rules
- `+`, `-`, `*`, `/`: both operands must have the same numeric type (integer or floating-point `f32`/`f64`); result has that type.
- `%`, `&`, `|`, `^`: both operands must have the same integer type (`i8`, `i16`, `i32`, `i64`, `isize`, `u8`, `u16`, `u32`, `u64`, `usize`); result has that type.
- `<<`, `>>`: both operands must be integer types (RHS may be any integer type); result has the LHS type. Left shifts lower through unsigned width in C11 to avoid signed-shift UB.
- `<`, `<=`, `>`, `>=`: both operands must have the same numeric type (integer or floating-point); result is `bool`.
- `==`, `!=`: both operands must have identical types and support equality (`()`, `bool`, integer and floating-point types, raw pointers, function pointers, `Option<T>`, and unit-only `enum`s); result is `bool`.
- `&&`, `||`, `!`: operands must be `bool`; result is `bool`. `&&` and `||` short-circuit in MIR.
- Unary `-`: operand must be a signed integer (`i8`, `i16`, `i32`, `i64`, `isize`) or floating-point (`f32`, `f64`); result has that type.
- Unary `~`: operand must be any integer type; result has that type.
- Unary `*`: operand must be `&T`, `&mut T`, `*const T`, or `*mut T`; result is `T`. Dereferencing `*const T` or `*mut T` requires an `unsafe` block or `unsafe fn` (`E0304`).
- Explicit casts (`expr as Type`): allowed for numeric-to-numeric (integer ↔ integer, integer ↔ float, float ↔ float), `bool`-to-integer, raw pointer-to-raw pointer, raw pointer ↔ `usize`/`isize`/`u64`, `&T`/`&mut T` → compatible raw pointer, and (inside `unsafe` only) `*const T`/`*mut T` → `&T` and `*mut T` → `&mut T`. Invalid or unguarded unsafe casts report `E0304`.
- **`unsafe` Blocks, `unsafe fn`, & Raw Pointer Operations:**
  - `unsafe { ... }` blocks (usable as expressions or statements) and `unsafe fn` (free functions and `impl` methods) establish an unsafe context.
  - The following operations require an `unsafe` block or `unsafe fn` (`E0304` outside `unsafe`):
    1. Dereferencing raw pointers (`*p` / `*p = val` on `*const T` / `*mut T`).
    2. Raw pointer operations: pointer arithmetic (`ptr.add(n)` / `ptr.sub(n)` where `n: usize`), constructing slices from raw pointers (`ptr.as_slice(len)` → `&[T]`, `ptr.as_mut_slice(len)` → `&mut [T]` on `*mut T`), raw reads (`ptr.read()` → `T`, transferring ownership out of `*const T`/`*mut T` even for non-`Copy` `T`), uninitialized raw writes (`ptr.write(val)` on `*mut T`, moving `val` without dropping the previous slot contents), and in-place destruction (`ptr.drop_in_place()` on `*mut T`, running `T`'s full destructor or a no-op if `T` does not need drop). Calling `as_mut_slice`, `write`, or `drop_in_place` on `*const T` reports `E0305`.
    3. Casting raw pointers to safe references (`ptr as &T`, `mut_ptr as &mut T`).
    4. Calling any `extern "C"` function or `unsafe fn`.
    5. Reading, writing, borrowing, or mutating any `static mut` global variable.
- Array and slice indexing `base[idx]`: `idx` must have type `usize`; result has element type `T`. Out-of-bounds indices abort cleanly at runtime (`ward_bounds_check`).
- Sub-slicing `base[start..end]` (with optional `start` defaulting to `0` and optional `end` defaulting to `base.len()`): bounds must have type `usize`; `&arr[a..b]` / `&mut arr[a..b]` borrow an array as `&[T]` / `&mut [T]`, and `s[a..b]` reborrows a slice. Invalid ranges (`start > end` or `end > len`) abort cleanly at runtime (`ward_slice_check`).
- Struct literals (`Struct { ... }` and `Self { ... }`) must initialize every declared field exactly once with matching types (`E0301`, `E0304`, `E0308`); field initializers are evaluated left-to-right in source order.
- `if` and `while` conditions must have type `bool`.
- `for x in start..end { ... }` evaluates `start` and `end` once, requires matching integer types (inferring an integer literal endpoint from the other endpoint's type, e.g., `0..n` when `n: usize`), binds an immutable loop variable `x` per iteration, and lowers in MIR to a `while`-style CFG with a dedicated step block so `continue;` still advances the index.
- `for item in iter { ... }` iterates over fixed-size arrays `[T; N]` (for `Copy` `T`, binding `item: T`), array references `&[T; N]` / `&mut [T; N]` (binding `item: &T` / `&mut T`), or slices `&[T]` / `&str` (binding `item: T` when `T` is `Copy`, or `&T` otherwise) and `&mut [T]` (binding `item: &mut T`), keeping any borrow active for the duration of the loop and releasing it at loop exit.
- `break;` and `continue;` are valid only inside `while` and `for` loops (`E0304` outside a loop). Both emit reverse-order `drop(...)` and `StorageDead(...)` for all lexical scopes inside the enclosing loop body before branching to the loop exit or continue/step target.
- `match` expressions support wildcard `_` and `|` or-patterns (`1 | 2 | 3 => ...`, `Color::Red | Color::Blue => ...`; named bindings inside `|`-patterns are rejected with `E0304`), and require **exhaustive** arm coverage (`E0309`): all variants of `Option`, `Result`, `bool`, or user `enum` must be handled (or a `_` wildcard arm provided); integer matches require a `_` wildcard arm. Non-diverging arms must agree on type; if all arms return, the `match` itself satisfies definite-return checking. Matching on `&Option<T>`, `&Result<T, E>`, or `&Enum` (or `&mut ...`) borrows payloads as `&Payload` / `&mut Payload` without moving the outer value.
- `if let Pattern = Expr { ... } [else ...]` binds pattern variables inside the `then` block scope when the pattern matches (also supporting borrowing on `&Expr`).
- `?` unwraps `Option<T>` → `T` inside functions returning `Option<U>` (early-returning `None`), and unwraps `Result<T, E>` → `T` inside functions returning `Result<U, E>` with matching error type `E` (early-returning `Err(e)`) (`E0304`).
- Non-unit functions must return a value of their declared return type on all control-flow paths (`E0307`).
- **Entry Point (`fn main`):** A root-module `fn main` must declare no lifetime parameters (`E0310`), take either `0` parameters or `(argc: i32, argv: *const *const u8)` (`E0306` for wrong arity, `E0304` for wrong parameter types), and return either `()` or `i32` (`E0304`).

---

## 4. Ownership, Borrowing & Deterministic Drops

### Opt-in Dynamic Dispatch (`&dyn Trait` / `&mut dyn Trait`)
- **Implicit Unsized Coercion (MIR `Unsize`):** `&T` coerces to `&dyn Trait` and `&mut T` coerces to `&mut dyn Trait` or `&dyn Trait` whenever `T` implements `Trait` (otherwise `E0304`). Coercing `&T` to `&mut dyn Trait` is rejected (`E0304`).
- **Dynamic Method Dispatch (`MIR_TERM_CALL_DYN`):** Calling an object-safe trait method (`&Self` or `&mut Self` receiver) on `&dyn Trait` / `&mut dyn Trait` lowers to an indirect call through the fat pointer's vtable. Calling an `&mut Self` method through a shared `&dyn Trait` is rejected (`E0305`). Sequential method calls on `&mut dyn Trait` automatically reborrow the fat pointer without moving it.
- **Borrow Checking on `dyn` and Slice References:** `MIR_RVAL_UNSIZE`, `MIR_RVAL_SLICE_FROM_ARRAY`, and `MIR_RVAL_SUBSLICE` propagate active loans and lifetime origins from the source array/reference/slice to the fat pointer, enforcing identical aliasing (`E0403`), mutation-while-borrowed (`E0404`), and dangling-reference (`E0405`) rules as concrete references.

### `impl` Blocks, `Self`, and `Copy` vs Move
- `impl Type { ... }` associates inherent methods and associated functions with structs, enums, references (such as `&str` and `&[T]`), fixed-size arrays (`[T; N]`), and `Option<T>` / `Result<T, E>` types (and `impl Trait for Type { ... }` implements traits on any concrete type, including primitives, `&str`, `()`, structs, enums, slices, arrays, and `Option<T>` / `Result<T, E>`). Parameterized `impl(comptime ...)` blocks generalize both inherent and conditional trait implementations across all instantiations of a type pattern. Direct instance method calls (`x.hash()`, `s.byte_len()`, `o.unwrap_or(...)`) match the receiver's exact type first before falling back to auto-dereferencing `&T`/`&mut T`. Inside an `impl` block, `Self` resolves to the enclosing type (in type annotations, `Self { ... }` struct literals, `Self::Variant` / `Self::Variant(...)` enum constructors and `match` patterns, and `Self::method(...)` calls).
- **Destructor hook:** `fn drop(self: &mut Self)` (returning `()`) registers a deterministic destructor on a `struct` or `enum`. Any `fn drop` with a different parameter count/type or non-unit return type is rejected (`E0304`, `E0306`).
- **Copy vs Move classification:**
  - `Copy`: primitives (`()`, `bool`, `i8`, `i16`, `i32`, `i64`, `isize`, `u8`, `u16`, `u32`, `u64`, `usize`, `f32`, `f64`), raw pointers (`*const T`, `*mut T`), function pointers, shared references (`&T`), arrays `[T; N]` of `Copy` elements, and composite types (`struct`, `enum`, `Option<T>`, `Result<T, E>`) that have no `drop` hook and contain only `Copy` fields/payloads.
  - Non-`Copy` / Owned: mutable references (`&mut T`), structs or enums with a `drop` method, and any composite/array type transitively containing a droppable field, element, or payload.

### MIR Scope Markers & Lexical Borrow Checker (`borrowck.c`)
MIR lowering emits `StorageLive(_x)` / `StorageDead(_x)` at lexical block boundaries for all user locals (and ref scrutinees) and records each local's lexical `scope_depth`. Before Drop Elaboration and C11 codegen, `borrowck_check_module` runs three CFG dataflow passes on every concrete function (including monomorphized specializations):

1. **Move & Initialization Analysis (`E0401`, `E0402`):** Tracks `{Uninit, Init, Moved, MaybeMoved, MaybeUninit}` across branches and `while` loops; rejects reading uninitialized `var` bindings, use-after-move (including conditional and loop moves, moving out of `Option`/`Result`, and moving out of borrowed `*ref`); permits `Copy` reuse and re-initializing a `var` after move.
2. **Lexical Aliasing & Mutability (`E0403`, `E0404`, `E0305`):** Tracks active `Shared` (`&T`) and `Mutable` (`&mut T`) loans per local until `StorageDead`; allows multiple simultaneous `&T` or a single `&mut T`, forbids `&mut` alongside any other borrow (including conflicting call args and reborrows `&*r` / `&mut *r`, which freeze `r` for the reborrow's lexical lifetime), forbids assigning to or moving a borrowed local, and forbids reading a mutably-borrowed local. `&mut T` is move-only to prevent aliasing via copy.
3. **Lifetimes & Dangling Reference Prevention (`E0310`, `E0405`):** Sema validates `<'a>` lifetime declarations on `fn`/`struct`/`impl`, enforces lifetime elision (`&self`/`&mut self` → `self`, single input ref → that ref, 2+ input refs without `<'a>` → `E0310`), and computes parameter-to-`&mut`-out-parameter lifetime compatibility (requiring shared explicit lifetimes or `'static` when storing one reference parameter through another `&mut` reference parameter). On MIR, `borrowck_lifetimes` rejects returning references (or structs/arrays/`Option::take()` holding references) to stack locals, by-value parameters, or incompatible lifetime parameters, rejects escaping inner borrows to outer variables, `static mut` storage, or same-scope reverse-order dangling references, and propagates reference origins through dereferenced assignments (`*p = &x`, `**pp = &x`, `h.r = &x`, `s[i] = &x`) and `&mut` out-parameter calls (`E0405`).

### MIR Move & Drop Elaboration (`mir_drop.c`)
- MIR operands on non-`Copy` places are tagged `move` (vs `copy` for `Copy` places).
- After borrow checking and before C11 codegen, a forward 3-state dataflow pass (`INIT` / `MOVED` / `MAYBE`) elaborates lexical scope exits, reassignments, loop `break`/`continue` exits, early `return`s, and `?` error paths into explicit `drop(<place>) -> bbN;` terminators in **reverse declaration order** (preserving `StorageLive` / `StorageDead` in `--emit=mir`).
- Conditionally moved locals (reaching a scope drop in `MAYBE` state) receive a hidden `bool` drop flag (`_drop_<name>`) set on initialization, cleared on `move`, and checked via `switchInt` before running `drop`.
- Composite drops run `Self::drop` (if defined on the `struct` or `enum`) followed by droppable fields or active variant payloads; arrays `[T; N]` emit a MIR index loop (`0..N-1`) dropping each element; `Option<T>`, `Result<T, E>`, and `enum` values switch on `discriminant(...)` so payload destructors only run on the active variant.

---

## 5. C11 Lowering Conventions

- **Native & monomorphized functions:** mangled as `static <ret> ward_<name>(...)` (with monomorphized suffixes like `ward_max__i32`, `ward_unwrap_or__opt_i32`) with forward declarations. For binaries defining root `fn main`, a C `int main(int argc, char **argv)` wrapper saves `argc`/`argv` into internal static storage exposed via C-linkage runtime accessors (`int32_t ward_argc(void)` and `const uint8_t *const *ward_argv(void)`, usable from library code via `extern "C"`) and invokes `ward_main()` (or `ward_main((int32_t)argc, (const uint8_t *const *)argv)` when `main` takes two parameters).
- **`extern "C"` items:** `extern "C" fn` and `extern "C" struct` are emitted unmangled to preserve C ABI compatibility.
- **Multi-level pointers & references:** `*const T` / `*mut T` (and `&T` / `&mut T`) place `const` after the inner `*` when the pointee is itself a C pointer (e.g., `*const *const u8` → `const uint8_t *const *`, `*const *mut u8` → `uint8_t *const *`, `*mut *const u8` → `const uint8_t **`).
- **Comptime `.rodata` & Named `static` / `static mut`:** shared references promoted from `comptime` blocks emit `static const <T> ward_rodata_<id> = <init>;` and lower to `(&ward_rodata_<id>)`. Named `static` items emit `static const` storage (`ward_static_<Name>`); named `static mut` items emit mutable file-scope `static` storage (`ward_static_<Name>`) with strict ISO C11 brace/zero initializers (e.g., `{0}` for zero-filled arrays, `NULL` for null raw pointers / NPO `None`, `{ .field = ... }` for structs).
- **Native & generated `struct`:** emitted as `ward_struct_<Name>` (e.g., `ward_struct_RingBuffer__i32__3`). ZST fields are omitted; an empty/all-ZST struct gets a single `uint8_t _zst;` dummy member for ISO C11 compliance. Reads and writes through dereferenced ZST pointers/references (`*r`, `*r = ...`, `ptr.read()`, `ptr.write()`, `sl[i]`, `&sl[i]`) elide real memory accesses (preserving slice/array bounds checks and pointer identity on `&*r`), making aligned non-null dangling ZST pointers safe without a backing sentinel.
- **Fixed-size arrays `[T; N]`:** wrapped in `typedef struct ward_arr_<N>_<T>_t { <T> data[N]; } ward_arr_<N>_<T>_t;` so arrays support C11 value assignment, struct embedding, and by-value passing/return cleanly without C array-decay restrictions.
- **Slices (`&[T]` / `&mut [T]` / `&str`):** lowered to fat pointer structs `typedef struct ward_slice_<T>_ref_t { const <T> *ptr; size_t len; } ward_slice_<T>_ref_t;` and `typedef struct ward_slice_<T>_mut_t { <T> *ptr; size_t len; } ward_slice_<T>_mut_t;` (with `&str` as `ward_slice_u8_ref_t`). Runtime indexing and sub-slicing validate indices via `static inline` `ward_bounds_check` / `ward_slice_check` helpers that call `abort()` on out-of-bounds access.
- **Tagged `enum`:** emitted as `ward_enum_<Name>` with `uint32_t tag;` and, when at least one variant has non-ZST payloads, a `union { struct { ... } v<tag>; } data;` omitting ZST-only variants and ZST payload fields.
- **References (`&T` / `&mut T`):** lowered to `const T *` / `T *`.
- **Function Pointers (`fn(T1, ...) -> R`):** each distinct signature emits a C11 `typedef <ret> (*ward_fn_<id>_t)(<params...>);` (with `(void)` for 0 params). Native function references emit `ward_<name>` and `extern "C"` function references emit unmangled `<name>`; indirect calls (`MIR_TERM_CALL_INDIRECT`) lower to `(callee)(args...)`.
- **Dynamic Dispatch VTables & Fat Pointers (`&dyn Trait` / `&mut dyn Trait`):**
  - Each `trait Name` emits `typedef struct ward_VTable_<Name> { size_t size; size_t align; void (*drop_in_place)(void *); ...method_ptrs... } ward_VTable_<Name>;` and fat pointer structs `ward_dyn_<Name>_ref_t` (`const void *data; const ward_VTable_<Name> *vtable;`) / `ward_dyn_<Name>_mut_t` (`void *data; const ward_VTable_<Name> *vtable;`).
  - Each `(Trait, ConcreteType)` pair used in an `Unsize` coercion emits a `drop_in_place` shim (invoking `ward_<Type>__drop` if defined), type-safe `static` method thunks (avoiding undefined function-pointer casts under strict C11/UBSan), and a `static const ward_VTable_<Trait> ward_vtable_<Trait>__<Type>` instance using `sizeof` and `_Alignof`.
  - Dynamic calls lower directly to `recv.vtable->method(recv.data, ...)`.
- **`Option<T>` Null Pointer Optimization (NPO):** `Option<&T>`, `Option<&mut T>` (for concrete non-`dyn`, non-slice `T`), and `Option<fn(...) -> ...>` lower directly to `const T *` / `T *` / `ward_fn_<id>_t` (zero wrapper struct), with `None` represented as `NULL` and `== None` / `!= None` lowered to direct `== NULL` / `!= NULL` checks. `Option<&dyn Trait>`, `Option<&[T]>`, `Option<&mut [T]>`, and `Option<&str>` use the tagged struct representation.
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
| `E0311` | Module / Sema | Visibility violation (accessing a private item, module, struct field, or method from another module) |
| `E0312` | Module | Missing module file, ambiguous `foo.wd` + `foo/mod.wd`, or circular module dependency |
| `E0401` | Borrowck | Use of uninitialized or possibly-uninitialized variable |
| `E0402` | Borrowck | Use of moved or possibly-moved value, or moving out of borrowed content |
| `E0403` | Borrowck | Aliasing conflict (`&mut` with `&` or `&mut`, or reading while mutably borrowed) |
| `E0404` | Borrowck | Assigning to or moving out of a value while it is actively borrowed |
| `E0405` | Borrowck | Dangling reference, lifetime escape to outer scope/return, or incompatible return lifetime |
| `E0501` | Comptime | `comptime assert` failed |
| `E0502` | Comptime | Invalid comptime-to-runtime boundary escape (`&mut T`, dangling ref, or `type` value) |
| `E0503` | Comptime | Division or modulo by zero during comptime evaluation |
| `E0504` | Comptime | General comptime evaluation, reflection, or monomorphization error |
