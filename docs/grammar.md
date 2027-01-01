# Ward Language Grammar (Ward v0.2)

This document specifies the exact lexical and syntactic grammar implemented by the `ward` v0.2 C11 frontend (`lexer.c`, `parser.c`). For file-based modules, compile-time evaluation, traits, monomorphization, type checking, borrow checking, drop elaboration, and C11 lowering rules, see [semantics.md](semantics.md). For the `scroll.toml` package manifest and CLI toolchain, see [scroll.md](scroll.md).

---

## 1. Lexical Grammar

### Whitespace & Comments
- **Whitespace:** ASCII space (`' '`), horizontal tab (`'\t'`), carriage return (`'\r'`), newline (`'\n'`).
- **Line comments:** `//` through the end of the line (`'\n'` or EOF).
- **Block comments (non-nesting):** `/*` through the first matching `*/` (may span multiple lines; does not nest). Reaching EOF before `*/` reports `E0102`.

### Keywords
Ward v0.2 reserves **30 keywords**:

```text
fn  extern  struct  enum  trait  impl  for  in  dyn  match  let  var  if  else
while  break  continue  return  true  false  const  static  as  mut  comptime
type  unsafe  mod  pub  use
```

> **Note:** Ward has **no `null` keyword** (`null` lexes as a normal identifier). Primitive type names (`i8`, `i16`, `i32`, `i64`, `isize`, `u8`, `u16`, `u32`, `u64`, `usize`, `f32`, `f64`, `bool`, `str`) and `assert` also lex as identifiers and are resolved by the parser, `comptime` evaluator, or type checker.

### Identifiers & Lifetimes
```ebnf
IDENT    ::= [A-Za-z_] [A-Za-z0-9_]*
LIFETIME ::= "'" IDENT
```
All identifiers, lifetimes (e.g. `'a`, `'static`), keywords, and unescaped string literals are interned into integer `SymId`s. A single-quote `'` followed by an identifier start and NOT closed by `'` lexes as a `LIFETIME`; single-quoted characters (`'a'`, `'\n'`, `'λ'`) lex as `CHAR_LIT`.

### Literals
```ebnf
INT_LIT   ::= [0-9] [0-9_]*
            | ( "0x" | "0X" ) [0-9a-fA-F_]+
            | ( "0b" | "0B" ) [01_]+
FLOAT_LIT ::= [0-9] [0-9_]* "." [0-9] [0-9_]* ( [eE] [+-]? [0-9] [0-9_]* )?
            | [0-9] [0-9_]* [eE] [+-]? [0-9] [0-9_]*
CHAR_LIT  ::= "'" ( UTF8_SCALAR | ESCAPE ) "'"
BYTE_LIT  ::= "b'" ( ASCII_BYTE | ESCAPE ) "'"
BOOL_LIT  ::= "true" | "false"
STR_LIT   ::= '"' ( CHAR | ESCAPE )* '"'
ESCAPE    ::= '\n' | '\t' | '\r' | '\\' | '\"' | "\'" | '\0' | '\x' HEX HEX
```
- Unescaped newlines inside `STR_LIT`, `CHAR_LIT`, or `BYTE_LIT` are rejected (`E0102`).
- Unknown escapes, malformed `\xHH` escapes, non-ASCII bytes in `BYTE_LIT`, or invalid UTF-8 in `CHAR_LIT` are rejected (`E0103`).
- Integer literals exceeding 64-bit unsigned range, missing digits after `0x`/`0b`, malformed/overflowing floats, or empty/multi-character `CHAR_LIT`/`BYTE_LIT` fail lexing (`E0104`). Range checking against the target integer type (`i8`, `i16`, `i32`, `i64`, `isize`, `u8`, `u16`, `u32`, `u64`, `usize`) happens during semantic analysis (`E0304`).

### Punctuation & Operators
```text
(  )  {  }  [  ]  ,  :  ::  .  ..  ;  ->  =>  ?
+  -  *  /  %  !  ~  &  |  ^  <<  >>  =  ==  !=  <  <=  >  >=  &&  ||
```

---

## 2. Syntactic Grammar (EBNF)

```ebnf
Module             ::= Item* EOF

Item               ::= ModDecl
                     | UseDecl
                     | TypeAliasDecl
                     | FnDecl
                     | ExternFnDecl
                     | ConstDecl
                     | StaticDecl
                     | StructDecl
                     | ExternStructDecl
                     | EnumDecl
                     | TraitDecl
                     | ImplBlock

ModDecl            ::= "pub"? "mod" IDENT ";"
UseDecl            ::= "pub"? "use" IDENT ( "::" IDENT )* "::" ( UseItem | "{" UseItemList "}" ) ";"
UseItemList        ::= UseItem ( "," UseItem )* ","?
UseItem            ::= IDENT ( "as" IDENT )?
TypeAliasDecl      ::= "pub"? "type" IDENT LifetimeParams? "=" Type ";"

FnDecl             ::= "pub"? "unsafe"? "fn" IDENT LifetimeParams? "(" ParamList? ")" ( "->" Type )? Block
ExternFnDecl       ::= "pub"? "extern" '"C"' "fn" IDENT LifetimeParams? "(" ParamList? ")" ( "->" Type )? ";"
ConstDecl          ::= "pub"? "const" IDENT ":" Type "=" Expr ";"
StaticDecl         ::= "pub"? "static" "mut"? IDENT ":" Type "=" Expr ";"

StructDecl         ::= "pub"? "struct" IDENT LifetimeParams? "{" FieldDefList? "}"
ExternStructDecl   ::= "pub"? "extern" '"C"' "struct" IDENT LifetimeParams? "{" FieldDefList? "}"
FieldDefList       ::= FieldDef ( "," FieldDef )* ","?
FieldDef           ::= "pub"? IDENT ":" Type

EnumDecl           ::= "pub"? "enum" IDENT "{" VariantList? "}"
VariantList        ::= VariantDef ( "," VariantDef )* ","?
VariantDef         ::= IDENT ( "(" TypeList? ")" )?
TypeList           ::= Type ( "," Type )* ","?

TraitDecl          ::= "pub"? "trait" IDENT "{" TraitMethodSig* "}"
TraitMethodSig     ::= "fn" IDENT LifetimeParams? "(" ParamList? ")" ( "->" Type )? ";"

ImplBlock          ::= "impl" LifetimeParams? ImplComptimeParams? LifetimeParams? ( QualIdent "for" )? Type "{" FnDecl* "}"
ImplComptimeParams ::= "(" ComptimeParam ( "," ComptimeParam )* ","? ")"
ComptimeParam      ::= "comptime" IDENT ":" ComptimeParamType
ComptimeParamType  ::= QualIdent ( "+" QualIdent )+
                     | Type

LifetimeParams     ::= "<" ( LIFETIME ( "," LIFETIME )* ","? )? ">"
GenericArgList     ::= GenericArg ( "," GenericArg )* ","?
GenericArg         ::= LIFETIME | Type

ParamList          ::= Param ( "," Param )* ","?
Param              ::= "&" LIFETIME? "mut"? "self"
                     | ComptimeParam
                     | IDENT ":" Type

Type               ::= "(" ")"
                     | "type"
                     | "unsafe"? ( "extern" '"C"' )? "fn" "(" TypeList? ")" ( "->" Type )?
                     | "dyn" QualIdent
                     | "[" Type ";" Expr "]"
                     | "[" Type "]"
                     | "*" ( "const" | "mut" ) Type
                     | "&" LIFETIME? "mut"? Type
                     | QualIdent "(" ArgList? ")" LifetimeParams?
                     | QualIdent ( "<" GenericArgList? ">" )?
TypeList           ::= Type ( "," Type )* ","?
QualIdent          ::= IDENT ( "::" IDENT )*

Block              ::= "{" Stmt* Expr? "}"

Stmt               ::= LetStmt
                     | VarStmt
                     | AssignStmt
                     | IfStmt
                     | IfLetStmt
                     | ComptimeAssertStmt
                     | WhileStmt
                     | ForStmt
                     | BreakStmt
                     | ContinueStmt
                     | ReturnStmt
                     | ExprStmt
                     | Block

LetStmt            ::= "let" IDENT ( ":" Type )? "=" Expr ";"
VarStmt            ::= "var" IDENT ":" Type ";"
                     | "var" IDENT ( ":" Type )? "=" Expr ";"
AssignStmt         ::= Expr "=" Expr ";"
IfStmt             ::= "comptime"? "if" ExprNoStruct Block ( "else" ( IfStmt | IfLetStmt | Block ) )?
IfLetStmt          ::= "if" "let" Pattern "=" ExprNoStruct Block ( "else" ( IfStmt | IfLetStmt | Block ) )?
ComptimeAssertStmt ::= "comptime" "assert" "(" Expr ( "," Expr )? ","? ")" ";"
WhileStmt          ::= "while" ExprNoStruct Block
ForStmt            ::= "for" IDENT "in" ExprNoStruct ( ".." ExprNoStruct )? Block
BreakStmt          ::= "break" ";"
ContinueStmt       ::= "continue" ";"
ReturnStmt         ::= "return" Expr? ";"
ExprStmt           ::= Expr ";" | MatchExpr | UnsafeBlock

MatchExpr          ::= "match" ExprNoStruct "{" MatchArm* "}"
UnsafeBlock        ::= "unsafe" Block
MatchArm           ::= Pattern "=>" ( Block ","? | Expr ( "," | &"}" ) )

Pattern            ::= AtomPattern ( "|" AtomPattern )*
AtomPattern        ::= "_"
                     | "true" | "false"
                     | "-"? INT_LIT
                     | CHAR_LIT
                     | BYTE_LIT
                     | "None" | "Option" "::" "None"
                     | ( "Some" | "Option" "::" "Some" ) "(" PatBinding ")"
                     | ( "Ok" | "Result" "::" "Ok" | "Err" | "Result" "::" "Err" ) "(" PatBinding ")"
                     | IDENT "::" IDENT ( "(" PatBindingList? ")" )?
PatBindingList     ::= PatBinding ( "," PatBinding )* ","?
PatBinding         ::= "_" | IDENT

AnonStructExpr     ::= "struct" LifetimeParams? "{" ( FieldDef ","? | FnDecl ","? | InlineTraitImpl ","? )* "}"
InlineTraitImpl    ::= "impl" QualIdent "{" FnDecl* "}"
ComptimeBlock      ::= "comptime" Block
ArrayRepeatExpr    ::= "[" Expr ";" Expr "]"
ArrayLitExpr       ::= "[" ( Expr ( "," Expr )* ","? )? "]"
```

### Parsing Notes
- Omitting `-> Type` on a function declaration defaults its return type to `()` (unit).
- Only `"C"` is accepted as the `extern` ABI string (`E0203`), for both `extern "C" fn` and `extern "C" struct`.
- `ExprNoStruct` disallows unparenthesized top-level struct literals (`IDENT { ... }` and `TypeCall(...) { ... }`) in `if`, `if let`, `while`, `for`, and `match` headers so `if flag { ... }` and `if check(x) { ... }` parse unambiguously as blocks. Struct literals inside parentheses `(...)`, call arguments, and `[...]` remain allowed anywhere.
- A `Block` may end with an optional trailing expression (`tail_expr`) without a semicolon. In a function body, the tail expression acts as the function's return value; a diverging `unsafe { ... }` or exhaustive `match` tail expression in any nested block (including `comptime if` and `if`/`else` branches) counts as returning on all paths.
- `else if ...` and `else comptime if ...` chains are parsed directly as nested `IfStmt`s without requiring extra braces.
- Raw pointer types (`*const Type`, `*mut Type`), function pointer types (`[unsafe] [extern "C"] fn(...) -> ...`), generic `Option<T>`, `Result<T, E>`, slice types `&[T]` / `&mut [T]`, and `comptime -> type` calls (`Boxed(i32)`, `Slot(K, V)`) may appear in expression position as first-class `type` values (e.g., `Option<i32>.is_option()`, `(*const u8).size()`, `Slot(K, V).size()`, `size_of(&[i32])`, `Boxed(*const u8)::new(...)`, `Boxed(*const u8) { val: p }`).

---

## 3. Expression Grammar & Precedence (Pratt Parser)

Expressions are parsed by a Pratt parser with the following precedence table, ordered from **highest** to **lowest** binding power:

| Precedence | Binding Power | Form | Description | Associativity |
| :---: | :---: | :--- | :--- | :---: |
| 1 (highest) | atom | `INT_LIT`, `FLOAT_LIT`, `CHAR_LIT`, `BYTE_LIT`, `BOOL_LIT`, `STR_LIT`, `()`, `type`, `*const Type`, `*mut Type`, `FnPtrType`, `IDENT`, `IDENT "::" IDENT`, `IDENT "{" FieldInitList? "}"`, `ArrayRepeatExpr`, `ArrayLitExpr`, `AnonStructExpr`, `ComptimeBlock`, `UnsafeBlock`, `Option<T>`, `Result<T, E>`, `MatchExpr`, `( Expr )` | Primary, type expressions, `comptime` / `unsafe` blocks, array repeat/literals, struct literals, `match`, grouping | — |
| 2 | `lbp 80` | `Expr "(" ArgList? ")"`, `CallExpr "::" IDENT`, `CallExpr "{" FieldInitList? "}"`, `Expr "." IDENT`, `Expr "[" Expr "]"`, `Expr "[" Expr? ".." Expr? "]"`, `Expr "?"` | Function / method / enum-variant call, `comptime -> type` associated item & struct literal, field access, indexing, sub-slicing, `?` propagation | Left (postfix) |
| 3 | `rbp 70` | `-Expr`, `!Expr`, `~Expr`, `&Expr`, `&mut Expr`, `*Expr` | Unary neg, logical NOT, bitwise NOT, borrow, mut borrow, deref | Right (prefix) |
| 4 | `lbp 65` | `Expr "as" Type` | Explicit type cast | Left (postfix) |
| 5 | `60 / 61` | `*`, `/`, `%` | Multiplication, division, remainder | Left |
| 6 | `50 / 51` | `+`, `-` | Addition, subtraction | Left |
| 7 | `48 / 49` | `<<`, `>>` | Bitwise shift left / right | Left |
| 8 | `46 / 47` | `&` | Bitwise AND | Left |
| 9 | `44 / 45` | `^` | Bitwise XOR | Left |
| 10 | `42 / 43` | `\|` | Bitwise OR | Left |
| 11 | `40 / 41` | `<`, `<=`, `>`, `>=` | Ordering comparisons | Left |
| 12 | `30 / 31` | `==`, `!=` | Equality / inequality | Left |
| 13 | `20 / 21` | `&&` | Logical AND (short-circuiting) | Left |
| 14 (lowest) | `10 / 11` | `\|\|` | Logical OR (short-circuiting) | Left |

```ebnf
ArgList       ::= Expr ( "," Expr )* ","?
FieldInitList ::= FieldInit ( "," FieldInit )* ","?
FieldInit     ::= IDENT ":" Expr
```

---

## 4. Lexer & Parser Diagnostics

| Code | Stage | Meaning |
| :--- | :--- | :--- |
| `E0101` | Lexer | Unexpected / invalid character |
| `E0102` | Lexer | Unterminated string/char/byte literal or block comment |
| `E0103` | Lexer | Invalid escape sequence in string literal |
| `E0104` | Lexer | Integer literal overflow |
| `E0201` | Parser | Unexpected token, syntax error, or maximum nesting depth exceeded (256) |
| `E0202` | Parser | Expected type expression or malformed pointer/reference/array type |
| `E0203` | Parser | Unsupported `extern` ABI (only `"C"` is supported) |
