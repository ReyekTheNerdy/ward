# Ward Scroll Manifest & Toolchain (`scroll.toml`)

This document specifies the `scroll.toml` package manifest format, multi-file scroll resolution, `[c-dependencies]` compilation, feature flags, and CLI toolchain commands implemented in `ward` v0.1 (`toml.c`, `manifest.c`, `driver.c`). For core language syntax and semantics, see [grammar.md](grammar.md) and [semantics.md](semantics.md).

---

## 1. CLI Commands

```text
ward build [file.wd | dir | scroll.toml] [--emit=ast|mir|c] [-o <out>] [-p <pkg>]
ward run   [file.wd | dir | scroll.toml] [--emit=ast|mir|c] [-p <pkg>] [-- <args...>]
ward check [file.wd | dir | scroll.toml] [-p <pkg>]
ward clean [dir]
ward -h | --help
ward -V | --version
```

- **`ward build`:** Compiles a single `.wd` file, a `scroll.toml` package, or all members of a `[workspace]`. In scroll mode, generated C11, compiled `[c-dependencies]` object files, and linked binaries (or `<name>.o` for library scrolls without `fn main`) are written to `<scroll_dir>/.ward/build/` (or `<workspace_root>/.ward/build/` when part of a workspace, unless `-o <out>` overrides the output path).
- **`ward run`:** Builds and immediately executes the resulting binary, returning the binary's exit code. In a workspace, runs the unique binary member (or the member selected via `-p <pkg>` / `--package <pkg>`). Arguments placed after `--` are forwarded verbatim to the executed binary as `argv[1..]`.
- **`ward check`:** Runs the full frontend and safety pipeline (Lexer → Parser → Comptime/Monomorphization → Sema → MIR → Lexical Borrow Checker) **without** C11 codegen or invoking `cc`. In a workspace, checks all members (or the member selected via `-p <pkg>`). Exits `0` on success or `1` on diagnostics.
- **`ward clean`:** Recursively deletes `.ward/` in the current directory (or `[dir]`), plus any member `.ward/` directories when invoked on a workspace. Safe no-op if `.ward/` does not exist.
- **`-p <pkg>`, `--package <pkg>`:** Selects a specific workspace member by its `[scroll] name` (also accepts `--package=<pkg>`).
- **`-h`, `--help`:** Prints CLI usage, commands, and options to stdout and exits `0` (accepted top-level or after any subcommand).
- **`-V`, `--version`:** Prints the compiler version (e.g., `ward 0.2.0`) to stdout and exits `0`.
- **Mode Detection:**
  - Passing no path looks for `./scroll.toml` in the current working directory.
  - Passing a directory containing `scroll.toml` (or a path ending in `scroll.toml`) enables scroll mode.
  - Passing a `.wd` file runs in single-file mode.
- **Compiler Flags Environment Variables:**
  - `CC`: overrides the system C11 compiler binary (defaults to `cc`).
  - `WARD_CC_FLAGS`: optional whitespace-separated flags forwarded identically to both vendored `[c-dependencies]` compilation and generated Ward C11 compilation/linking (e.g., `WARD_CC_FLAGS="-fsanitize=address,undefined"`).

---

## 2. `scroll.toml` Format

Ward uses a minimal, zero-dependency TOML parser (`toml.c`) supporting `#` line comments, `[section]` and dotted `[section.sub]` headers, strings (with `\n`, `\t`, `\r`, `\\`, `\"`), booleans (`true` / `false`), signed 64-bit integers, multiline arrays `[...]`, and inline tables `{ key = value, ... }`.

### Example `scroll.toml`

```toml
[scroll]
name = "my_app"
version = "0.1.0"
entry = "src/main.wd"

[dependencies]
cwrapper = { path = "../cwrapper" }

[features]
fast = true
logging = false

[c-dependencies.safediv]
sources = ["csrc/safe_div.c"]
include = ["csrc/include"]
defines = ["WARD_SCALE=2"]
link = ["m"]
```

### Sections

#### `[scroll]` (Required unless `[workspace]` is present)
- `name = "..."` *(required)*: Scroll package name; used as the default binary filename in `.ward/build/<name>` (or `<name>.o` for library scrolls without `fn main`). Must start with an ASCII letter, digit, or `_` and contain only ASCII letters, digits, `_`, or `-` (path separators, `..`, and leading `-` are rejected with `E0602`).
- `version = "..."` *(optional)*: Semantic version string (defaults to `"0.1.0"`).
- `entry = "..."` *(optional)*: Relative path to the scroll's entry `.wd` file. When omitted, Ward defaults to `src/main.wd` if present, otherwise `src/lib.wd`.

#### `[workspace]` (Optional)
Groups multiple member scrolls under a shared root `scroll.toml` and shared `<workspace_root>/.ward/build/` output directory. A workspace manifest may be either a **virtual workspace** (`[workspace]` only, without `[scroll]`) or a **hybrid root package** (both `[scroll]` and `[workspace]`):

```toml
[workspace]
members = [
    "libs/math",
    "apps/cli",
]
```

- `members = [...]` *(required in `[workspace]`)*: Array of non-empty directory paths relative to the workspace root, each pointing to a member scroll containing its own `scroll.toml` with a `[scroll]` section. Absolute paths, `..` parent segments, and symlink targets resolving outside the canonical workspace root are rejected with `E0602` (including during `ward clean`).
- Virtual workspace manifests (without `[scroll]`) may not declare package-only sections (`[dependencies]`, `[features]`, `[c-dependencies]`).
- Duplicate member paths, missing member `scroll.toml` files, and nested virtual workspaces are rejected with `E0602`.
- Running `ward check` or `ward build` at the workspace root checks or builds all members (plus the root `[scroll]` in hybrid workspaces). Running `ward run` executes the unique binary member, or use `-p <name>` / `--package <name>` to target a specific member.
- Running `ward build` / `ward run` from inside a member directory automatically discovers the enclosing workspace and shares `<workspace_root>/.ward/build/`.

#### `[dependencies]` (Optional)
Declares local path scroll dependencies, resolved recursively relative to the declaring `scroll.toml` directory:
- Inline table form: `helper = { path = "../helper" }`
- String shorthand: `helper = "../helper"`
- Sub-table form:
  ```toml
  [dependencies.helper]
  path = "../helper"
  ```
- Transitive dependencies are deduplicated by canonical directory path, loaded in dependency-first order, and cyclic dependency graphs are rejected (`E0602`). Each loaded `.wd` file keeps its own `FileId` in `SourceMap` so compiler diagnostics report exact dependency file paths and line numbers.
- **Cross-Scroll Imports & Visibility:** Each entry in `[dependencies]` is mounted under its dependency alias name across the declaring scroll, so Ward code imports public items with `use <dep>::Item;`, `use <dep>::{A, B};`, `use <dep>::submod::Item;`, or qualified paths (`<dep>::item()`, `<dep>::Type::assoc()`). Dependency scrolls are isolated into their own mangled namespace (`<scroll>__<item>`) and enforce `pub` visibility (`E0311`) on items, submodules, struct fields, and methods. Inside a dependency scroll, `scroll::` resolves to that dependency's own root module.

#### `[features]` (Optional)
Declares compile-time feature flags exposed to Ward code via `config.feature("name")`:
- Boolean form:
  ```toml
  [features]
  fast = true
  slow = false
  ```
- Array / default-list form:
  ```toml
  [features]
  default = ["fast"]
  fast = []
  ```
- Inside Ward source files, `config.feature("fast")` evaluates to a compile-time `bool` usable in `comptime if config.feature("fast") { ... } else { ... }`, `comptime assert(...)`, `comptime { ... }`, and runtime expressions.

#### `[c-dependencies]` (Optional)
Declares vendored C11 sources to compile and link alongside the generated Ward C11 code. Both flat `[c-dependencies]` and named sub-tables `[c-dependencies.<name>]` (or inline tables) are supported, and `[c-dependencies]` declared in local path dependency scrolls are automatically collected and linked into the root build:
- `sources = [...]`: C source files (resolved relative to the declaring `scroll.toml` directory), compiled to `.ward/build/<scroll>_cdep_<dep>_<idx>.o` with `-std=c11` and `WARD_CC_FLAGS`.
- `include = [...]`: Include search directories passed as `-I<dir>` when compiling the C dependency's sources.
- `defines = [...]`: Preprocessor macros passed as `-D<macro>` (e.g., `"WARD_SCALE=2"`).
- `link = [...]`: Libraries passed as `-l<lib>` during the final link step (e.g., `"m"`).

---

## 3. Manifest & TOML Diagnostics

| Code | Stage | Meaning |
| :--- | :--- | :--- |
| `E0601` | TOML Parser | Malformed TOML syntax (unterminated header/string/array/inline table, missing `=`, duplicate key, invalid escape) |
| `E0602` | Manifest Loader | Invalid `scroll.toml` schema (missing `[scroll]`/`[workspace]` or `name`, invalid `members`/dependency/feature/`c-dependencies` field, missing/duplicate workspace member, or cyclic scroll dependency) |
