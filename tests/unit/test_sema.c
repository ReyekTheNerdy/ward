#include "test_harness.h"
#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/diag.h"
#include "ward/intern.h"
#include "ward/parser.h"
#include "ward/sema.h"

#include <string.h>

typedef struct SemaFixture {
    Arena arena;
    Interner interner;
    SourceMap sm;
    DiagBag diags;
    AstModule *ast;
    SemaModule *sema;
} SemaFixture;

static void fixture_run(SemaFixture *fx, const char *src) {
    arena_init(&fx->arena, 0);
    interner_init(&fx->interner, &fx->arena, 64);
    source_map_init(&fx->sm, &fx->arena);
    diag_bag_init(&fx->diags, &fx->arena);

    FileId fid = source_map_add(&fx->sm, "test.wd", src, strlen(src));
    Parser parser;
    parser_init(&parser, fid, &fx->sm, &fx->arena, &fx->interner, &fx->diags);
    fx->ast = parser_parse_module(&parser);
    fx->sema =
        sema_check_module(fx->ast, &fx->arena, &fx->interner, &fx->diags);
}

static void fixture_free(SemaFixture *fx) {
    arena_free_all(&fx->arena);
}

TEST(test_sema_valid_program_with_while_and_forward_call) {
    SemaFixture fx;
    fixture_run(&fx,
                "fn main() -> i32 {\n"
                "    var i: i32 = 0;\n"
                "    var sum = 0;\n"
                "    while i < 10 && !(i == 99) {\n"
                "        let step = add(i, 1);\n"
                "        if step > 0 || false {\n"
                "            let sum = -step;\n" /* inner shadow of `sum` */
                "            let _unused = sum;\n"
                "        } else {\n"
                "            sum = 0;\n"
                "        }\n"
                "        sum = sum + i;\n"
                "        i = i + 1;\n"
                "    }\n"
                "    return sum;\n"
                "}\n"
                "fn add(a: i32, b: i32) -> i32 {\n"
                "    a + b\n"
                "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(fx.sema->fn_count, 2);
    ASSERT_EQ_UINT(fx.sema->fns[0].ret_type, TYPE_I32);
    ASSERT_EQ_UINT(fx.sema->fns[1].ret_type, TYPE_I32);
    ASSERT_EQ_SIZE(fx.sema->fns[1].param_count, 2);

    /* Tail expression `a + b` in `add` resolves to i32. */
    const AstExpr *tail = fx.ast->items[1]->body->tail_expr;
    ASSERT_EQ_UINT(sema_expr_type(fx.sema, tail), TYPE_I32);

    fixture_free(&fx);
}

TEST(test_sema_valid_extern_c_strings_u8_and_unit) {
    SemaFixture fx;
    fixture_run(&fx,
                "extern \"C\" fn puts(s: *const u8) -> i32;\n"
                "extern \"C\" fn touch(p: *mut u8);\n"
                "fn helper() {\n"
                "    let ch: u8 = 65;\n"
                "    let same: bool = ch == 65;\n"
                "    if same {\n"
                "        puts(\"Hello from Ward\");\n"
                "    }\n"
                "    return;\n"
                "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(fx.sema->fn_count, 3);
    ASSERT_TRUE(fx.sema->fns[0].is_extern);
    ASSERT_EQ_UINT(fx.sema->fns[0].param_types[0], TYPE_PTR_CONST_U8);
    ASSERT_EQ_UINT(fx.sema->fns[0].ret_type, TYPE_I32);
    ASSERT_EQ_UINT(fx.sema->fns[1].param_types[0], TYPE_PTR_MUT_U8);
    ASSERT_EQ_UINT(fx.sema->fns[1].ret_type, TYPE_UNIT);

    fixture_free(&fx);
}

TEST(test_sema_should_fail_undefined_variables_and_scoping) {
    SemaFixture fx;

    /* Undefined variable */
    fixture_run(&fx, "fn main() -> i32 { return ghost; }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0303");
    fixture_free(&fx);

    /* Undefined function */
    fixture_run(&fx, "fn main() -> i32 { return missing_fn(1); }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0303");
    fixture_free(&fx);

    /* Out-of-scope block variable */
    fixture_run(&fx,
                "fn main() -> i32 {\n"
                "    if true {\n"
                "        let inner = 5;\n"
                "    }\n"
                "    return inner;\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0303");
    fixture_free(&fx);
}

TEST(test_sema_should_fail_mutate_immutable_let_and_param) {
    SemaFixture fx;

    /* Mutating immutable `let` binding */
    fixture_run(&fx,
                "fn main() -> i32 {\n"
                "    let x = 10;\n"
                "    x = 20;\n"
                "    return x;\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    /* Mutating immutable parameter */
    fixture_run(&fx,
                "fn f(p: i32) -> i32 {\n"
                "    p = 2;\n"
                "    return p;\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);
}

TEST(test_sema_should_fail_type_mismatches) {
    SemaFixture fx;

    /* Annotation mismatch */
    fixture_run(&fx, "fn main() -> i32 { let x: i32 = true; return x; }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Non-bool `if` condition */
    fixture_run(&fx, "fn main() -> i32 { if 1 { return 1; } return 0; }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Non-bool `while` condition */
    fixture_run(&fx, "fn main() -> i32 { while 42 { return 1; } return 0; }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Operator operand mismatch */
    fixture_run(&fx, "fn main() -> i32 { return 1 + true; }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Return type mismatch */
    fixture_run(&fx, "fn main() -> i32 { return false; }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Call argument type mismatch */
    fixture_run(&fx,
                "extern \"C\" fn puts(s: *const u8) -> i32;\n"
                "fn main() -> i32 { return puts(123); }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);
}

TEST(test_sema_should_fail_arity_duplicate_unknown_type_and_missing_return) {
    SemaFixture fx;

    /* Wrong arity */
    fixture_run(&fx,
                "fn add(a: i32, b: i32) -> i32 { return a + b; }\n"
                "fn main() -> i32 { return add(1); }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0306");
    fixture_free(&fx);

    /* Duplicate function */
    fixture_run(&fx, "fn f() {} fn f() {}");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0301");
    fixture_free(&fx);

    /* Unknown type */
    fixture_run(&fx, "fn main() { let x: nope = 1; }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0302");
    fixture_free(&fx);

    /* Missing return in non-unit function */
    fixture_run(&fx, "fn main() -> i32 { let x = 1; }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0307");
    fixture_free(&fx);

    /* Missing return when `if` has no `else` */
    fixture_run(&fx,
                "fn main() -> i32 {\n"
                "    if true { return 1; }\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0307");
    fixture_free(&fx);
}

TEST(test_sema_valid_structs_enums_and_refs) {
    SemaFixture fx;
    fixture_run(&fx,
                "struct Empty {}\n"
                "struct Point { x: i32, y: i32, tag: () }\n"
                "extern \"C\" struct CPoint { x: i32, y: i32 }\n"
                "enum Shape { Unit, Circle(i32), Rect(i32, i32) }\n"
                "fn bump(p: &mut Point) {\n"
                "    p.x = p.x + 1;\n"
                "}\n"
                "fn read_x(p: &Point) -> i32 {\n"
                "    return p.x;\n"
                "}\n"
                "fn main() -> i32 {\n"
                "    var p = Point { x: 10, y: 20, tag: () };\n"
                "    let e = Empty {};\n"
                "    let _u = e;\n"
                "    bump(&mut p);\n"
                "    let s1 = Shape::Unit;\n"
                "    let s2 = Shape::Circle(5);\n"
                "    let s3 = Shape::Rect(3, 4);\n"
                "    let _a = s1;\n"
                "    let _b = s2;\n"
                "    let _c = s3;\n"
                "    return read_x(&p);\n"
                "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(fx.sema->struct_count, 3);
    ASSERT_EQ_SIZE(fx.sema->enum_count, 1);
    ASSERT_TRUE(sema_type_is_zst(fx.sema, fx.sema->structs[0].type_id));
    ASSERT_FALSE(sema_type_is_zst(fx.sema, fx.sema->structs[1].type_id));
    ASSERT_TRUE(fx.sema->structs[2].is_extern_c);

    fixture_free(&fx);
}

TEST(test_sema_should_fail_struct_and_enum_errors) {
    SemaFixture fx;

    /* Missing field in struct literal */
    fixture_run(&fx,
                "struct Point { x: i32, y: i32 }\n"
                "fn main() { let p = Point { x: 1 }; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0308");
    fixture_free(&fx);

    /* Unknown field in struct literal */
    fixture_run(&fx,
                "struct Point { x: i32 }\n"
                "fn main() { let p = Point { x: 1, z: 2 }; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0308");
    fixture_free(&fx);

    /* Unknown field access */
    fixture_run(&fx,
                "struct Point { x: i32 }\n"
                "fn main() -> i32 { let p = Point { x: 1 }; return p.y; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0308");
    fixture_free(&fx);

    /* Field type mismatch */
    fixture_run(&fx,
                "struct Point { x: i32 }\n"
                "fn main() { let p = Point { x: true }; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Mutating field of immutable `let` struct or through `&Point` */
    fixture_run(&fx,
                "struct Point { x: i32 }\n"
                "fn main() { let p = Point { x: 1 }; p.x = 2; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    fixture_run(&fx,
                "struct Point { x: i32 }\n"
                "fn bad(p: &Point) { p.x = 2; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    /* Taking `&mut` of immutable `let` binding */
    fixture_run(&fx,
                "fn main() { let x: i32 = 1; let r = &mut x; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    /* Unknown enum variant and wrong variant arity */
    fixture_run(&fx,
                "enum E { A(i32) }\n"
                "fn main() { let x = E::B; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0308");
    fixture_free(&fx);

    fixture_run(&fx,
                "enum E { A(i32) }\n"
                "fn main() { let x = E::A(1, 2); }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0306");
    fixture_free(&fx);
}

TEST(test_sema_builtin_option_npo_and_result) {
    SemaFixture fx;
    fixture_run(&fx,
                "extern \"C\" fn getenv(name: *const u8) -> Option<&u8>;\n"
                "fn make_ref(x: &i32) -> Option<&i32> {\n"
                "    return Some(x);\n"
                "}\n"
                "fn make_none() -> Option<&mut i32> {\n"
                "    return None;\n"
                "}\n"
                "fn make_ok() -> Result<(), i32> {\n"
                "    return Ok(());\n"
                "}\n"
                "fn make_err() -> Result<(), i32> {\n"
                "    return Err(7);\n"
                "}\n"
                "fn main() -> i32 {\n"
                "    let a = Some(42);\n"
                "    let b: Option<i32> = None;\n"
                "    let u: Option<()> = Some(());\n"
                "    let x: i32 = 1;\n"
                "    let r: Option<&i32> = make_ref(&x);\n"
                "    let is_null: bool = r == None;\n"
                "    let env: Option<&u8> = getenv(\"PATH\");\n"
                "    let _1 = a;\n"
                "    let _2 = b;\n"
                "    let _3 = u;\n"
                "    let _4 = make_none();\n"
                "    let _5 = make_ok();\n"
                "    let _6 = make_err();\n"
                "    let _7 = env;\n"
                "    if is_null { return 1; }\n"
                "    return 0;\n"
                "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(sema_type_is_npo_option(fx.sema, fx.sema->fns[0].ret_type));
    ASSERT_TRUE(sema_type_is_npo_option(fx.sema, fx.sema->fns[1].ret_type));
    ASSERT_TRUE(sema_type_is_npo_option(fx.sema, fx.sema->fns[2].ret_type));

    fixture_free(&fx);
}

TEST(test_sema_should_fail_option_and_result_errors) {
    SemaFixture fx;

    /* Wrong number of type args */
    fixture_run(&fx, "fn f(x: Option<i32, u8>) {}");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0302");
    fixture_free(&fx);

    fixture_run(&fx, "fn f(x: Result<i32>) {}");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0302");
    fixture_free(&fx);

    /* Uninferrable None without annotation */
    fixture_run(&fx, "fn main() { let x = None; }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Uninferrable Ok/Err without annotation */
    fixture_run(&fx, "fn main() { let r = Ok(1); }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Mismatched Ok payload type */
    fixture_run(&fx, "fn main() { let r: Result<i32, bool> = Ok(true); }");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);
}

TEST(test_sema_match_if_let_and_try_valid) {
    SemaFixture fx;
    fixture_run(&fx,
                "enum Shape { Empty, Circle(i32), Rect(i32, i32) }\n"
                "fn area(s: Shape) -> i32 {\n"
                "    return match s {\n"
                "        Shape::Empty => 0,\n"
                "        Shape::Circle(r) => r * r,\n"
                "        Shape::Rect(w, h) => w * h,\n"
                "    };\n"
                "}\n"
                "fn add_opts(a: Option<i32>, b: Option<i32>) -> Option<i32> {\n"
                "    let x: i32 = a?;\n"
                "    let y: i32 = b?;\n"
                "    return Some(x + y);\n"
                "}\n"
                "fn check_res(r: Result<(), i32>) -> Result<i32, i32> {\n"
                "    r?;\n"
                "    if let Ok(_) = r {\n"
                "        return Ok(1);\n"
                "    }\n"
                "    return Err(0);\n"
                "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_sema_should_fail_non_exhaustive_match_and_invalid_try) {
    SemaFixture fx;

    /* Non-exhaustive Option match (missing None) */
    fixture_run(&fx,
                "fn f(o: Option<i32>) -> i32 {\n"
                "    return match o { Some(v) => v };\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0309");
    fixture_free(&fx);

    /* Non-exhaustive Result match (missing Err) */
    fixture_run(&fx,
                "fn f(r: Result<i32, u8>) -> i32 {\n"
                "    return match r { Ok(v) => v };\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0309");
    fixture_free(&fx);

    /* Non-exhaustive enum match (missing Blue) */
    fixture_run(&fx,
                "enum Color { Red, Green, Blue }\n"
                "fn f(c: Color) -> i32 {\n"
                "    return match c { Color::Red => 1, Color::Green => 2 };\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0309");
    fixture_free(&fx);

    /* Non-exhaustive int match without wildcard `_` */
    fixture_run(&fx,
                "fn f(x: i32) -> i32 {\n"
                "    return match x { 0 => 1, 1 => 2 };\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0309");
    fixture_free(&fx);

    /* `?` on Option in function returning i32 */
    fixture_run(&fx,
                "fn f(o: Option<i32>) -> i32 { return o?; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* `?` on Result<i32, u8> in function returning Result<i32, i32> (mismatched Err type) */
    fixture_run(&fx,
                "fn f(r: Result<i32, u8>) -> Result<i32, i32> { return Ok(r?); }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);
}

TEST(test_sema_m5_trait_and_impl_valid) {
    SemaFixture fx;
    fixture_run(
        &fx,
        "trait Formatter {\n"
        "    fn format(self: &Self) -> i32;\n"
        "    fn bump(self: &mut Self, delta: i32) -> i32;\n"
        "}\n"
        "struct Counter { v: i32 }\n"
        "impl Formatter for Counter {\n"
        "    fn format(self: &Self) -> i32 {\n"
        "        return self.v;\n"
        "    }\n"
        "    fn bump(self: &mut Self, delta: i32) -> i32 {\n"
        "        self.v = self.v + delta;\n"
        "        return self.v;\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var c: Counter = Counter { v: 40 };\n"
        "    let x: i32 = c.bump(2);\n"
        "    return c.format() + x - 42;\n"
        "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);
}

TEST(test_sema_m5_trait_should_fail_errors) {
    SemaFixture fx;

    /* 1. Missing required trait method */
    fixture_run(
        &fx,
        "trait Formatter {\n"
        "    fn format(self: &Self) -> i32;\n"
        "    fn extra(self: &Self) -> i32;\n"
        "}\n"
        "struct A { v: i32 }\n"
        "impl Formatter for A {\n"
        "    fn format(self: &Self) -> i32 { return self.v; }\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0308");
    fixture_free(&fx);

    /* 2. Mismatched return type */
    fixture_run(
        &fx,
        "trait Formatter { fn format(self: &Self) -> i32; }\n"
        "struct A { v: u8 }\n"
        "impl Formatter for A {\n"
        "    fn format(self: &Self) -> u8 { return self.v; }\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 3. Mismatched parameter type (&mut Self vs &Self) */
    fixture_run(
        &fx,
        "trait Formatter { fn format(self: &Self) -> i32; }\n"
        "struct A { v: i32 }\n"
        "impl Formatter for A {\n"
        "    fn format(self: &mut Self) -> i32 { return self.v; }\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 4. Mismatched parameter count */
    fixture_run(
        &fx,
        "trait Formatter { fn format(self: &Self) -> i32; }\n"
        "struct A { v: i32 }\n"
        "impl Formatter for A {\n"
        "    fn format(self: &Self, k: i32) -> i32 { return self.v + k; }\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0306");
    fixture_free(&fx);

    /* 5. Implementing an undefined trait */
    fixture_run(
        &fx,
        "struct A { v: i32 }\n"
        "impl NoSuchTrait for A {\n"
        "    fn format(self: &Self) -> i32 { return self.v; }\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0302");
    fixture_free(&fx);

    /* 6. Extra method not declared in trait */
    fixture_run(
        &fx,
        "trait Formatter { fn format(self: &Self) -> i32; }\n"
        "struct A { v: i32 }\n"
        "impl Formatter for A {\n"
        "    fn format(self: &Self) -> i32 { return self.v; }\n"
        "    fn bogus(self: &Self) -> i32 { return 0; }\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0308");
    fixture_free(&fx);

    /* 7. Duplicate trait impl for the same type */
    fixture_run(
        &fx,
        "trait Formatter { fn format(self: &Self) -> i32; }\n"
        "struct A { v: i32 }\n"
        "impl Formatter for A {\n"
        "    fn format(self: &Self) -> i32 { return self.v; }\n"
        "}\n"
        "impl Formatter for A {\n"
        "    fn format(self: &Self) -> i32 { return 0; }\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0301");
    fixture_free(&fx);
}

int main(void) {
    RUN_TEST(test_sema_valid_program_with_while_and_forward_call);
    RUN_TEST(test_sema_valid_extern_c_strings_u8_and_unit);
    RUN_TEST(test_sema_should_fail_undefined_variables_and_scoping);
    RUN_TEST(test_sema_should_fail_mutate_immutable_let_and_param);
    RUN_TEST(test_sema_should_fail_type_mismatches);
    RUN_TEST(
        test_sema_should_fail_arity_duplicate_unknown_type_and_missing_return);
    RUN_TEST(test_sema_valid_structs_enums_and_refs);
    RUN_TEST(test_sema_should_fail_struct_and_enum_errors);
    RUN_TEST(test_sema_builtin_option_npo_and_result);
    RUN_TEST(test_sema_should_fail_option_and_result_errors);
    RUN_TEST(test_sema_match_if_let_and_try_valid);
    RUN_TEST(test_sema_should_fail_non_exhaustive_match_and_invalid_try);
    RUN_TEST(test_sema_m5_trait_and_impl_valid);
    RUN_TEST(test_sema_m5_trait_should_fail_errors);
    return TEST_REPORT("sema");
}
