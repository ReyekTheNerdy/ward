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

TEST(test_sema_main_argc_argv_valid_and_invalid) {
    SemaFixture fx;

    /* Valid: fn main(argc: i32, argv: *const *const u8) -> i32 */
    fixture_run(
        &fx,
        "fn main(argc: i32, argv: *const *const u8) -> i32 {\n"
        "    if argc > 1 {\n"
        "        let arg1: *const u8 = unsafe { argv.add(1 as usize).read() };\n"
        "        let b: u8 = unsafe { *arg1 };\n"
        "        return b as i32;\n"
        "    }\n"
        "    return argc;\n"
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Valid: fn main(argc: i32, argv: *const *const u8) -> () */
    fixture_run(
        &fx,
        "fn main(argc: i32, argv: *const *const u8) {\n"
        "    let _n: i32 = argc;\n"
        "    let _p: *const *const u8 = argv;\n"
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Invalid: wrong parameter count (1 param) -> E0306 */
    fixture_run(
        &fx,
        "fn main(argc: i32) -> i32 {\n"
        "    return argc;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0306");
    fixture_free(&fx);

    /* Invalid: wrong first parameter type -> E0304 */
    fixture_run(
        &fx,
        "fn main(argc: usize, argv: *const *const u8) -> i32 {\n"
        "    let _ = argc;\n"
        "    let _ = argv;\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: wrong second parameter type -> E0304 */
    fixture_run(
        &fx,
        "fn main(argc: i32, argv: *const u8) -> i32 {\n"
        "    let _ = argc;\n"
        "    let _ = argv;\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: wrong return type -> E0304 */
    fixture_run(
        &fx,
        "fn main() -> bool {\n"
        "    return true;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: lifetime params on main -> E0310 */
    fixture_run(
        &fx,
        "fn main<'a>() -> i32 {\n"
        "    return 0;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0310");
    fixture_free(&fx);
}

TEST(test_sema_enum_impl_inherent_trait_self_and_drop) {
    SemaFixture fx;

    /* Valid: inherent impl on enum with Self::Variant in exprs/calls/match,
     * &self, &mut self, by-value self, associated constructor, fn drop, and
     * trait impl. */
    fixture_run(
        &fx,
        "trait Scorable {\n"
        "    fn score(self: &Self) -> i32;\n"
        "}\n"
        "enum Shape {\n"
        "    Empty,\n"
        "    Circle(i32),\n"
        "    Rect(i32, i32)\n"
        "}\n"
        "impl Shape {\n"
        "    fn unit_circle() -> Self {\n"
        "        return Self::Circle(1);\n"
        "    }\n"
        "    fn empty() -> Self {\n"
        "        return Self::Empty;\n"
        "    }\n"
        "    fn area(self: &Self) -> i32 {\n"
        "        return match self {\n"
        "            Self::Empty => 0,\n"
        "            Self::Circle(r) => (*r) * (*r),\n"
        "            Self::Rect(w, h) => (*w) * (*h),\n"
        "        };\n"
        "    }\n"
        "    fn reset(self: &mut Self) {\n"
        "        *self = Self::Empty;\n"
        "    }\n"
        "    fn into_code(self: Self) -> i32 {\n"
        "        return self.area();\n"
        "    }\n"
        "    fn drop(self: &mut Self) {\n"
        "        let _ = self;\n"
        "    }\n"
        "}\n"
        "impl Scorable for Shape {\n"
        "    fn score(self: &Self) -> i32 {\n"
        "        return self.area() + 1;\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var s: Shape = Shape::unit_circle();\n"
        "    let a: i32 = s.area();\n"
        "    let sc: i32 = s.score();\n"
        "    s.reset();\n"
        "    let e: Shape = Shape::empty();\n"
        "    return a + sc + e.into_code();\n"
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Invalid: calling &mut self method on immutable enum -> E0305 */
    fixture_run(
        &fx,
        "enum Mode { A, B }\n"
        "impl Mode {\n"
        "    fn flip(self: &mut Self) { *self = Self::B; }\n"
        "}\n"
        "fn main() {\n"
        "    let m: Mode = Mode::A;\n"
        "    m.flip();\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);

    /* Invalid: unknown method on enum -> E0308 */
    fixture_run(
        &fx,
        "enum Mode { A, B }\n"
        "fn main() -> i32 {\n"
        "    let m: Mode = Mode::A;\n"
        "    return m.missing();\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0308");
    fixture_free(&fx);

    /* Invalid: missing trait method in impl Trait for Enum -> E0308 */
    fixture_run(
        &fx,
        "trait Foo { fn bar(self: &Self) -> i32; }\n"
        "enum Mode { A, B }\n"
        "impl Foo for Mode {}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0308");
    fixture_free(&fx);

    /* Invalid: wrong drop signature on enum -> E0306 */
    fixture_run(
        &fx,
        "enum Mode { A, B }\n"
        "impl Mode {\n"
        "    fn drop(self: &mut Self, extra: i32) { let _ = extra; }\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0306");
    fixture_free(&fx);
}

TEST(test_sema_static_mut_unsafe_gating_and_places) {
    SemaFixture fx;

    /* Valid: static mut read, write, &mut, field mutation, array index,
     * raw pointer & Option initializers inside unsafe block and unsafe fn */
    fixture_run(
        &fx,
        "struct State { count: i32 }\n"
        "impl State {\n"
        "    fn bump(self: &mut Self) { self.count = self.count + 1; }\n"
        "}\n"
        "static mut COUNTER: i32 = 0;\n"
        "static mut STATE: State = State { count: 0 };\n"
        "static mut BUF: [u8; 4] = [0; 4];\n"
        "static mut PTR: *mut u8 = (0 as usize) as *mut u8;\n"
        "static mut OPT: Option<i32> = None;\n"
        "unsafe fn bump_all() -> i32 {\n"
        "    COUNTER = COUNTER + 1;\n"
        "    STATE.count = STATE.count + 2;\n"
        "    STATE.bump();\n"
        "    BUF[0] = 7;\n"
        "    PTR = (&mut BUF[0]) as *mut u8;\n"
        "    OPT = Some(COUNTER);\n"
        "    let r: &mut i32 = &mut COUNTER;\n"
        "    *r = *r + 1;\n"
        "    return *r + STATE.count;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    return unsafe { bump_all() };\n"
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Invalid: reading static mut outside unsafe -> E0304 */
    fixture_run(
        &fx,
        "static mut COUNTER: i32 = 0;\n"
        "fn main() -> i32 { return COUNTER; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: writing static mut outside unsafe -> E0304 */
    fixture_run(
        &fx,
        "static mut COUNTER: i32 = 0;\n"
        "fn main() { COUNTER = 1; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: taking &mut of static mut outside unsafe -> E0304 */
    fixture_run(
        &fx,
        "static mut COUNTER: i32 = 0;\n"
        "fn main() { let _r: &mut i32 = &mut COUNTER; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: mutating immutable static even inside unsafe -> E0305 */
    fixture_run(
        &fx,
        "static IMMUT: i32 = 5;\n"
        "fn main() { unsafe { IMMUT = 6; } }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0305");
    fixture_free(&fx);
}

TEST(test_sema_fn_pointer_types_calls_and_safety) {
    SemaFixture fx;

    /* Valid: safe fn ptr, unsafe fn ptr, extern "C" fn ptr, struct field fn
     * ptr, Option<fn(...)>, associated fn ptr, safe->unsafe coercion, == */
    fixture_run(
        &fx,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "struct Ops { f: fn(i32, i32) -> i32 }\n"
        "impl Ops {\n"
        "    fn sub(a: i32, b: i32) -> i32 { return a - b; }\n"
        "}\n"
        "fn add(a: i32, b: i32) -> i32 { return a + b; }\n"
        "unsafe fn raw_op(x: i32) -> i32 { return x + 1; }\n"
        "fn apply(cb: fn(i32, i32) -> i32, a: i32, b: i32) -> i32 {\n"
        "    return cb(a, b);\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let f1: fn(i32, i32) -> i32 = add;\n"
        "    let f2: fn(i32, i32) -> i32 = Ops::sub;\n"
        "    let same: bool = f1 == f2;\n"
        "    let ops: Ops = Ops { f: f1 };\n"
        "    let a: i32 = ops.f(10, 20);\n"
        "    let b: i32 = (ops.f)(1, 2);\n"
        "    let c: i32 = apply(f2, 10, 3);\n"
        "    let opt: Option<fn(i32, i32) -> i32> = Some(add);\n"
        "    let d: i32 = match opt {\n"
        "        Some(g) => g(1, 2),\n"
        "        None => 0,\n"
        "    };\n"
        "    let uf1: unsafe fn(i32) -> i32 = raw_op;\n"
        "    let uf2: unsafe fn(i32, i32) -> i32 = add;\n"
        "    let ef: unsafe fn(*const u8) -> i32 = puts;\n"
        "    let e: i32 = unsafe { uf1(5) + uf2(1, 2) + ef(\"ok\") };\n"
        "    if same { return 0; }\n"
        "    return a + b + c + d + e;\n"
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Invalid: coercing unsafe fn to safe fn pointer -> E0304 */
    fixture_run(
        &fx,
        "unsafe fn danger(x: i32) -> i32 { return x; }\n"
        "fn main() { let _f: fn(i32) -> i32 = danger; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: coercing extern "C" fn to safe fn pointer -> E0304 */
    fixture_run(
        &fx,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn main() { let _f: fn(*const u8) -> i32 = puts; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: calling unsafe fn pointer outside unsafe -> E0304 */
    fixture_run(
        &fx,
        "unsafe fn danger(x: i32) -> i32 { return x; }\n"
        "fn main() -> i32 {\n"
        "    let f: unsafe fn(i32) -> i32 = danger;\n"
        "    return f(1);\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: wrong argument count on fn pointer call -> E0306 */
    fixture_run(
        &fx,
        "fn add(a: i32, b: i32) -> i32 { return a + b; }\n"
        "fn main() -> i32 {\n"
        "    let f: fn(i32, i32) -> i32 = add;\n"
        "    return f(1);\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0306");
    fixture_free(&fx);

    /* Invalid: mismatched fn pointer signature -> E0304 */
    fixture_run(
        &fx,
        "fn inc(x: i32) -> i32 { return x + 1; }\n"
        "fn main() { let _f: fn(u8) -> i32 = inc; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);
}

TEST(test_sema_new_primitives_and_char_byte_float_literals) {
    SemaFixture fx;

    /* Valid: i8, i16, u16, f32, f64, char/byte/float literals, casts, match */
    fixture_run(
        &fx,
        "extern \"C\" struct Packed {\n"
        "    a: i8,\n"
        "    b: i16,\n"
        "    c: u16,\n"
        "    d: f32,\n"
        "    e: f64,\n"
        "}\n"
        "fn classify(b: u8, w: u16) -> i32 {\n"
        "    let s8: i8 = -128;\n"
        "    let p8: i8 = 127;\n"
        "    let s16: i16 = -32768;\n"
        "    let u16v: u16 = 65535;\n"
        "    let f1: f32 = -1.5;\n"
        "    let f2: f64 = 2.25;\n"
        "    let sumf: f64 = (f1 as f64) + f2 * 2.0 - 0.5 / 2.0;\n"
        "    let cmpf: bool = sumf > 1.0 && f1 < 0.0 && f2 == 2.25;\n"
        "    let cp = 'a';\n"
        "    let cp_u32: u32 = cp;\n"
        "    let utf16: u16 = 'Z';\n"
        "    let byte_v = b'\\n';\n"
        "    let byte_u8: u8 = byte_v;\n"
        "    let _p = Packed { a: s8 + (p8 - p8), b: s16, c: u16v, d: f1, e: f2 };\n"
        "    if cmpf && b == b'a' && w == utf16 && byte_u8 == b'\\n' {\n"
        "        return (cp_u32 as i32) + (sumf as i32);\n"
        "    }\n"
        "    match b {\n"
        "        b'0' | b'9' => 1,\n"
        "        b'\\t' => 2,\n"
        "        _ => 0,\n"
        "    }\n"
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Invalid: i8 literal overflow -> E0304 */
    fixture_run(&fx, "fn main() { let _x: i8 = 128; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: u16 literal overflow -> E0304 */
    fixture_run(&fx, "fn main() { let _x: u16 = 65536; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: bitwise op on float -> E0304 */
    fixture_run(&fx, "fn main() { let _x: f64 = 1.0 & 2.0; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: modulo on float -> E0304 */
    fixture_run(&fx, "fn main() { let _x: f64 = 5.0 % 2.0; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: byte literal assigned to i32 without cast -> E0304 */
    fixture_run(&fx, "fn main() { let _x: i32 = b'a'; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: non-ASCII char literal into u8 -> E0304 */
    fixture_run(&fx, "fn main() { let _x: u8 = '\xCE\xBB'; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: bool cast to f64 -> E0304 */
    fixture_run(&fx, "fn main() { let _x: f64 = true as f64; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);
}

TEST(test_sema_explicit_array_literals_valid_and_invalid) {
    SemaFixture fx;

    /* Valid: inferred, annotated, empty, nested, trailing comma, non-Copy */
    fixture_run(
        &fx,
        "struct Res { id: i32 }\n"
        "impl Res { fn drop(self: &mut Self) {} }\n"
        "static HEX: [u8; 4] = [b'0', b'1', b'a', b'f'];\n"
        "const POW2: [i32; 4] = [1, 2, 4, 8];\n"
        "fn main() -> i32 {\n"
        "    let a = [10, 20, 30];\n"
        "    let b: [u8; 3] = [1, 2, 3,];\n"
        "    let _empty: [i32; 0] = [];\n"
        "    let grid: [[i32; 2]; 2] = [[1, 2], [3, 4]];\n"
        "    let _owned: [Res; 2] = [Res { id: 1 }, Res { id: 2 }];\n"
        "    let _h: u8 = HEX[2];\n"
        "    return a[0] + (b[1] as i32) + grid[1][0] + POW2[3];\n"
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Invalid: mismatched element types -> E0304 */
    fixture_run(&fx, "fn main() { let _a = [1, true]; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: wrong array length -> E0304 */
    fixture_run(&fx, "fn main() { let _a: [i32; 4] = [1, 2, 3]; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);

    /* Invalid: empty array without type annotation -> E0304 */
    fixture_run(&fx, "fn main() { let _a = []; }\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0304");
    fixture_free(&fx);
}

TEST(test_sema_type_aliases_valid_chains_constructors_and_errors) {
    SemaFixture fx;

    /* Valid: primitive, struct, enum, fn-ptr, Option/Result, chained, impl */
    fixture_run(
        &fx,
        "type Byte = u8;\n"
        "type MyInt = AliasInt;\n"
        "type AliasInt = i32;\n"
        "type Op = fn(MyInt, AliasInt) -> i32;\n"
        "type OptInt = Option<MyInt>;\n"
        "struct Point { x: MyInt, y: MyInt }\n"
        "impl Point {\n"
        "    fn origin() -> Self { return Self { x: 0, y: 0 }; }\n"
        "}\n"
        "type Pt = Point;\n"
        "enum Color { Red, Rgb(Byte, Byte, Byte) }\n"
        "type Col = Color;\n"
        "trait Measure { fn val(self: &Self) -> i32; }\n"
        "impl Measure for Pt {\n"
        "    fn val(self: &Self) -> i32 { return self.x + self.y; }\n"
        "}\n"
        "fn add(a: i32, b: i32) -> i32 { return a + b; }\n"
        "fn main() -> i32 {\n"
        "    let p1: Pt = Pt { x: 3, y: 4 };\n"
        "    let p2: Point = Pt::origin();\n"
        "    let f: Op = add;\n"
        "    let o: OptInt = Some(f(p1.val(), p2.x));\n"
        "    let c: Col = Col::Rgb(1, 2, 3);\n"
        "    let cv: i32 = match c {\n"
        "        Col::Red => 0,\n"
        "        Col::Rgb(r, g, b) => (r as i32) + (g as i32) + (b as i32),\n"
        "    };\n"
        "    let ov: i32 = match o { Some(v) => v, None => 0 };\n"
        "    return ov + cv;\n"
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Invalid: direct cyclic type alias -> E0302 */
    fixture_run(&fx, "type Loop = Loop;\nfn main() {}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0302");
    fixture_free(&fx);

    /* Invalid: mutually cyclic type aliases -> E0302 */
    fixture_run(&fx, "type A = B;\ntype B = A;\nfn main() {}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0302");
    fixture_free(&fx);

    /* Invalid: duplicate type alias colliding with struct -> E0301 */
    fixture_run(&fx, "struct Foo { x: i32 }\ntype Foo = i32;\nfn main() {}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0301");
    fixture_free(&fx);
}

TEST(test_sema_diverging_tail_expr_unsafe_and_match_in_blocks) {
    SemaFixture fx;

    /* Valid: unsafe { return ...; } as tail expr of block / if branch / nested unsafe */
    fixture_run(
        &fx,
        "fn f1(p: *const i32) -> *const i32 {\n"
        "    {\n"
        "        unsafe {\n"
        "            return p;\n"
        "        }\n"
        "    }\n"
        "}\n"
        "fn f2(cond: bool, p: *const i32) -> *const i32 {\n"
        "    if cond {\n"
        "        unsafe {\n"
        "            unsafe {\n"
        "                return p;\n"
        "            }\n"
        "        }\n"
        "    } else {\n"
        "        match cond {\n"
        "            true => { return p; },\n"
        "            false => { return p; },\n"
        "        }\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 { return 0; }\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Negative: non-returning unsafe tail expr in non-unit fn still triggers E0307 */
    fixture_run(
        &fx,
        "fn bad(x: i32) -> i32 {\n"
        "    {\n"
        "        unsafe { let _y: i32 = x; }\n"
        "    }\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0307");
    fixture_free(&fx);
}

TEST(test_sema_wildcard_underscore_discard_and_params) {
    SemaFixture fx;

    /* Valid: repeated `let _`, typed `let _: T`, `var _`, `for _`, and `_` params */
    fixture_run(
        &fx,
        "fn ignore_two(_: i32, _: i32) -> i32 {\n"
        "    let _ = 1;\n"
        "    let _ = 2;\n"
        "    let _: bool = true;\n"
        "    var _ = 3;\n"
        "    for _ in 0..3 {\n"
        "        let _ = 4;\n"
        "    }\n"
        "    return 0;\n"
        "}\n"
        "fn main() -> i32 { return ignore_two(10, 20); }\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Negative: reading `_` as a variable fails with E0303 */
    fixture_run(
        &fx,
        "fn main() -> i32 {\n"
        "    let _ = 42;\n"
        "    return _;\n"
        "}\n");
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0303");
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
    RUN_TEST(test_sema_main_argc_argv_valid_and_invalid);
    RUN_TEST(test_sema_enum_impl_inherent_trait_self_and_drop);
    RUN_TEST(test_sema_static_mut_unsafe_gating_and_places);
    RUN_TEST(test_sema_fn_pointer_types_calls_and_safety);
    RUN_TEST(test_sema_new_primitives_and_char_byte_float_literals);
    RUN_TEST(test_sema_explicit_array_literals_valid_and_invalid);
    RUN_TEST(test_sema_type_aliases_valid_chains_constructors_and_errors);
    RUN_TEST(test_sema_diverging_tail_expr_unsafe_and_match_in_blocks);
    RUN_TEST(test_sema_wildcard_underscore_discard_and_params);
    return TEST_REPORT("sema");
}
