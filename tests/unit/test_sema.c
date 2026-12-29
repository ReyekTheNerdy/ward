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
                "        unsafe { puts(\"Hello from Ward\"); }\n"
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
                "    let env: Option<&u8> = unsafe { getenv(\"PATH\") };\n"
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

TEST(test_sema_v02_primitives_bitwise_casts_const_static_valid) {
    SemaFixture fx;
    fixture_run(
        &fx,
        "const MASK: u32 = 0xFF;\n"
        "const SHIFT: usize = 3;\n"
        "static BASE: u64 = 100;\n"
        "fn get_base() -> &u64 {\n"
        "    return &BASE;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let a: u32 = 0x0F;\n"
        "    let b: u32 = (a | MASK) ^ (a & ~0);\n"
        "    let c: u64 = (b as u64) << SHIFT;\n"
        "    let d: i64 = (c >> 1) as i64;\n"
        "    let e: isize = -((d as isize) - 10);\n"
        "    let f: usize = e as usize;\n"
        "    let raw: *const u8 = f as *const u8;\n"
        "    let raw2: *mut u32 = raw as *mut u32;\n"
        "    let addr: usize = raw2 as usize;\n"
        "    let flag: u8 = true as u8;\n"
        "    let r: &u64 = get_base();\n"
        "    let _sum: u64 = *r + (addr as u64) + (flag as u64);\n"
        "    return 0;\n"
        "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);
}

TEST(test_sema_v02_should_fail_invalid_casts_and_bitwise) {
    SemaFixture fx;

    /* 1. struct as i32 */
    fixture_run(
        &fx,
        "struct Pair { a: i32, b: i32 }\n"
        "fn main() -> i32 {\n"
        "    let p = Pair { a: 1, b: 2 };\n"
        "    return p as i32;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 2. i32 as bool */
    fixture_run(
        &fx,
        "fn main() -> i32 {\n"
        "    let _b: bool = 1 as bool;\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 3. bitwise op on bool */
    fixture_run(
        &fx,
        "fn main() -> i32 {\n"
        "    let _x = true & false;\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 4. unary ~ on bool */
    fixture_run(
        &fx,
        "fn main() -> i32 {\n"
        "    let _x = ~true;\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 5. mutate const / static */
    fixture_run(
        &fx,
        "const K: i32 = 5;\n"
        "fn main() -> i32 {\n"
        "    K = 6;\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    /* 6. unary - on unsigned integer */
    fixture_run(
        &fx,
        "fn main() -> i32 {\n"
        "    let x: u32 = 5;\n"
        "    let _y: u32 = -x;\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 7. raw pointer as safe reference (rejected without unsafe cast rule) */
    fixture_run(
        &fx,
        "fn main() -> i32 {\n"
        "    let p: *const u8 = 0 as *const u8;\n"
        "    let _r: &u8 = p as &u8;\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);
}

TEST(test_sema_v02_break_continue_for_and_or_patterns_valid) {
    SemaFixture fx;
    fixture_run(
        &fx,
        "enum Color { Red, Green, Blue }\n"
        "fn test_loops(n: usize, arr: [i32; 3], c: Color) -> i32 {\n"
        "    var total: i32 = 0;\n"
        "    for i in 0..n {\n"
        "        if i == 1 { continue; }\n"
        "        if i == 4 { break; }\n"
        "        total = total + (i as i32);\n"
        "    }\n"
        "    for v in arr {\n"
        "        total = total + v;\n"
        "    }\n"
        "    for r in &arr {\n"
        "        total = total + *r;\n"
        "    }\n"
        "    let c_code: i32 = match c {\n"
        "        Color::Red | Color::Blue => 1,\n"
        "        Color::Green => 2,\n"
        "    };\n"
        "    let n_code: i32 = match total {\n"
        "        0 | 1 | 2 => 10,\n"
        "        _ => 20,\n"
        "    };\n"
        "    while true {\n"
        "        let _x: i32 = match c {\n"
        "            Color::Red => { break; }\n"
        "            Color::Green | Color::Blue => 5,\n"
        "        };\n"
        "        continue;\n"
        "    }\n"
        "    return total + c_code + n_code;\n"
        "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);
}

TEST(test_sema_v02_should_fail_control_flow_and_or_pattern_errors) {
    SemaFixture fx;

    /* 1. break outside loop */
    fixture_run(&fx, "fn main() -> i32 { break; return 0; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 2. continue outside loop */
    fixture_run(&fx, "fn main() -> i32 { continue; return 0; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 3. mismatched range endpoint types */
    fixture_run(
        &fx,
        "fn main() -> i32 {\n"
        "    let a: u8 = 0;\n"
        "    let b: i32 = 5;\n"
        "    for i in a..b {}\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 4. non-integer range endpoints */
    fixture_run(
        &fx,
        "fn main() -> i32 {\n"
        "    for i in false..true {}\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 5. mutating immutable for-loop variable */
    fixture_run(
        &fx,
        "fn main() -> i32 {\n"
        "    for i in 0..5 { i = 10; }\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    /* 6. non-exhaustive match with or-pattern missing a variant */
    fixture_run(
        &fx,
        "enum Color { Red, Green, Blue }\n"
        "fn bad(c: Color) -> i32 {\n"
        "    return match c {\n"
        "        Color::Red | Color::Green => 1,\n"
        "    };\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0309");
    fixture_free(&fx);

    /* 7. binding inside or-pattern rejected */
    fixture_run(
        &fx,
        "fn bad(o: Option<i32>) -> i32 {\n"
        "    return match o {\n"
        "        Some(x) | None => 0,\n"
        "    };\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);
}

TEST(test_sema_v02_slices_and_str_valid) {
    SemaFixture fx;
    fixture_run(
        &fx,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn sum_slice(s: &[i32]) -> i32 {\n"
        "    var acc: i32 = 0;\n"
        "    for x in s { acc = acc + x; }\n"
        "    return acc;\n"
        "}\n"
        "fn inc_slice(ms: &mut [i32]) -> usize {\n"
        "    let n: usize = ms.len();\n"
        "    for m in ms { *m = *m + 1; }\n"
        "    return n;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var arr: [i32; 4] = [1; 4];\n"
        "    let s: &[i32] = &arr;\n"
        "    let sub: &[i32] = s[1..3];\n"
        "    let n1: usize = arr.len() + sub.len();\n"
        "    let a: i32 = sum_slice(&arr) + sum_slice(sub);\n"
        "    let ms: &mut [i32] = &mut arr;\n"
        "    ms[0] = 5;\n"
        "    let _p: *mut i32 = ms.as_mut_ptr();\n"
        "    let _n2: usize = inc_slice(ms);\n"
        "    let _b: i32 = sum_slice(&mut arr);\n"
        "    let greeting = \"hello\";\n"
        "    let g_sub: &str = greeting[0..2];\n"
        "    let _c: u8 = g_sub[0];\n"
        "    let _gl: usize = greeting.len();\n"
        "    unsafe { puts(greeting.as_ptr()); }\n"
        "    let opt_s: Option<&str> = Some(greeting);\n"
        "    let _ = opt_s;\n"
        "    return a + (n1 as i32);\n"
        "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);
}

TEST(test_sema_v02_should_fail_slice_errors) {
    SemaFixture fx;

    /* 1. Mutating through shared slice */
    fixture_run(
        &fx,
        "fn bad(s: &[i32]) {\n"
        "    s[0] = 1;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    /* 2. Taking &mut sub-slice of immutable slice */
    fixture_run(
        &fx,
        "fn bad(s: &[i32]) -> &mut [i32] {\n"
        "    return &mut s[0..1];\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    /* 3. Taking &mut slice of immutable `let` array */
    fixture_run(
        &fx,
        "fn bad() {\n"
        "    let arr: [i32; 3] = [0; 3];\n"
        "    let _ms: &mut [i32] = &mut arr[0..2];\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    /* 4. Non-usize slice range bound */
    fixture_run(
        &fx,
        "fn bad(s: &[i32]) {\n"
        "    let i: i32 = 0;\n"
        "    let _sub = s[i..2];\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 5. Passing `&str` variable directly to `*const u8` extern fn without .as_ptr() */
    fixture_run(
        &fx,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn bad() {\n"
        "    let s = \"hi\";\n"
        "    puts(s);\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 6. Coercing shared slice to mutable slice */
    fixture_run(
        &fx,
        "fn take_mut(ms: &mut [i32]) {}\n"
        "fn bad(s: &[i32]) {\n"
        "    take_mut(s);\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);
}

TEST(test_sema_v02_unsafe_blocks_fn_and_raw_ptr_ops_valid) {
    SemaFixture fx;
    fixture_run(
        &fx,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "unsafe fn read_offset(p: *const i32, n: usize) -> i32 {\n"
        "    let q: *const i32 = p.add(n);\n"
        "    let back: *const i32 = q.sub(n);\n"
        "    return *back;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var arr: [i32; 3] = [10; 3];\n"
        "    let p: *mut i32 = arr.as_mut_ptr();\n"
        "    let v: i32 = unsafe {\n"
        "        puts(\"hi\");\n"
        "        *p.add(1) = 20;\n"
        "        let r: &i32 = (p as *const i32) as &i32;\n"
        "        let mr: &mut i32 = p as &mut i32;\n"
        "        *mr = *r + 1;\n"
        "        let s: &[i32] = p.as_slice(3);\n"
        "        let ms: &mut [i32] = p.as_mut_slice(3);\n"
        "        ms[2] = s[0];\n"
        "        read_offset(p as *const i32, 1)\n"
        "    };\n"
        "    return v;\n"
        "}\n");

    ASSERT_NOT_NULL(fx.sema);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);
}

TEST(test_sema_v02_should_fail_unsafe_violations) {
    SemaFixture fx;

    /* 1. Raw pointer deref read outside unsafe */
    fixture_run(
        &fx,
        "fn bad(p: *const i32) -> i32 {\n"
        "    return *p;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 2. Raw pointer deref write outside unsafe */
    fixture_run(
        &fx,
        "fn bad(p: *mut i32) {\n"
        "    *p = 42;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 3. extern "C" call outside unsafe */
    fixture_run(
        &fx,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn bad() -> i32 {\n"
        "    return puts(\"no unsafe\");\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 4. unsafe fn call outside unsafe */
    fixture_run(
        &fx,
        "unsafe fn danger() -> i32 { return 1; }\n"
        "fn bad() -> i32 {\n"
        "    return danger();\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 5. ptr.add outside unsafe */
    fixture_run(
        &fx,
        "fn bad(p: *const i32) -> *const i32 {\n"
        "    return p.add(1);\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 6. ptr.sub outside unsafe */
    fixture_run(
        &fx,
        "fn bad(p: *const i32) -> *const i32 {\n"
        "    return p.sub(1);\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 7. ptr.as_slice outside unsafe */
    fixture_run(
        &fx,
        "fn bad(p: *const i32) -> &[i32] {\n"
        "    return p.as_slice(2);\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 8. *const T cast to &mut T rejected even inside unsafe */
    fixture_run(
        &fx,
        "fn bad(p: *const i32) -> &mut i32 {\n"
        "    return unsafe { p as &mut i32 };\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* 9. *const T.as_mut_slice rejected even inside unsafe */
    fixture_run(
        &fx,
        "fn bad(p: *const i32) -> &mut [i32] {\n"
        "    return unsafe { p.as_mut_slice(2) };\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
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
    RUN_TEST(test_sema_v02_primitives_bitwise_casts_const_static_valid);
    RUN_TEST(test_sema_v02_should_fail_invalid_casts_and_bitwise);
    RUN_TEST(test_sema_v02_break_continue_for_and_or_patterns_valid);
    RUN_TEST(test_sema_v02_should_fail_control_flow_and_or_pattern_errors);
    RUN_TEST(test_sema_v02_slices_and_str_valid);
    RUN_TEST(test_sema_v02_should_fail_slice_errors);
    RUN_TEST(test_sema_v02_unsafe_blocks_fn_and_raw_ptr_ops_valid);
    RUN_TEST(test_sema_v02_should_fail_unsafe_violations);
    return TEST_REPORT("sema");
}
