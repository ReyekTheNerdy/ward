# Ward Scroll Manifest & Toolchain (`scroll.toml`)

This document specifies the `scroll.toml` package manifest format, multi-file scroll resolution, `[c-dependencies]` compilation, feature flags, and CLI toolchain commands implemented in `ward` v0.1 (`toml.c`, `manifest.c`, `driver.c`). For core language syntax and semantics, see [grammar.md](grammar.md) and [semantics.md](semantics.md).

---

## 1. CLI Commands

```text
ward build [file.wd | dir | scroll.toml] [--emit=ast|mir|c] [-o <out>]
ward run   [file.wd | dir | scroll.toml] [--emit=ast|mir|c]
ward check [file.wd | dir | scroll.toml]
ward clean [dir]
```

- **`ward build`:** Compiles a single `.wd` file or a `scroll.toml` project. In scroll mode, generated C11, compiled `[c-dependencies]` object files, and the linked binary are written to `<scroll_dir>/.ward/build/` (unless `-o <out>` overrides the output binary path).
- **`ward run`:** Builds and immediately executes the resulting binary, returning the binary's exit code.
- **`ward check`:** Runs the full frontend and safety pipeline (Lexer → Parser → Comptime/Monomorphization → Sema → MIR → Lexical Borrow Checker) **without** C11 codegen or invoking `cc`. Exits `0` on success or `1` on diagnostics.
- **`ward clean`:** Recursively deletes `.ward/` in the current directory (or `[dir]`). Safe no-op if `.ward/` does not exist.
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

#### `[scroll]` (Required)
- `name = "..."` *(required)*: Scroll package name; used as the default binary filename in `.ward/build/<name>`.
- `version = "..."` *(optional)*: Semantic version string (defaults to `"0.1.0"`).
- `entry = "..."` *(optional)*: Relative path to the scroll's entry `.wd` file. When omitted, Ward defaults to `src/main.wd` if present, otherwise `src/lib.wd`.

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
- `sources = [...]`: C source files (resolved relative to the declaring `scroll.toml` directory), compiled to `.ward/build/cdep_<dep>_<idx>.o` with `-std=c11` and `WARD_CC_FLAGS`.
- `include = [...]`: Include search directories passed as `-I<dir>` when compiling the C dependency's sources.
- `defines = [...]`: Preprocessor macros passed as `-D<macro>` (e.g., `"WARD_SCALE=2"`).
- `link = [...]`: Libraries passed as `-l<lib>` during the final link step (e.g., `"m"`).

---

## 3. Manifest & TOML Diagnostics

| Code | Stage | Meaning |
| :--- | :--- | :--- |
| `E0601` | TOML Parser | Malformed TOML syntax (unterminated header/string/array/inline table, missing `=`, duplicate key, invalid escape) |
| `E0602` | Manifest Loader | Invalid `scroll.toml` schema (missing `[scroll]` or `name`, invalid dependency/feature/`c-dependencies` field type, or cyclic scroll dependency) |
