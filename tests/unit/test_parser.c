#include "test_harness.h"
#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/diag.h"
#include "ward/intern.h"
#include "ward/parser.h"

#include <string.h>

typedef struct ParseFixture {
    Arena arena;
    Interner interner;
    SourceMap sm;
    DiagBag diags;
    FileId fid;
    Parser parser;
} ParseFixture;

static void fixture_init(ParseFixture *fx, const char *src) {
    arena_init(&fx->arena, 0);
    interner_init(&fx->interner, &fx->arena, 64);
    source_map_init(&fx->sm, &fx->arena);
    diag_bag_init(&fx->diags, &fx->arena);
    fx->fid = source_map_add(&fx->sm, "test.wd", src, strlen(src));
    parser_init(&fx->parser, fx->fid, &fx->sm, &fx->arena, &fx->interner,
                &fx->diags);
}

static void fixture_free(ParseFixture *fx) {
    arena_free_all(&fx->arena);
}

TEST(test_parse_pratt_precedence_and_associativity) {
    ParseFixture fx;
    fixture_init(&fx,
                 "fn calc(a: i32, b: i32, c: bool) -> bool {\n"
                 "    return !c || a + b * 2 == 10 - 3 - 1 && -a <= b / 2;\n"
                 "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(mod->item_count, 1);

    char buf[1024];
    size_t n = ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_EQ_SIZE(n, strlen(buf));

    const char *expected =
        "(module\n"
        "  (fn calc ((a i32) (b i32) (c bool)) -> bool\n"
        "    (block\n"
        "      (return (|| (! c) (&& (== (+ a (* b 2)) (- (- 10 3) 1)) (<= (neg a) (/ b 2)))))))\n"
        ")\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_parse_extern_c_and_pointer_types) {
    ParseFixture fx;
    fixture_init(&fx,
                 "extern \"C\" fn puts(s: *const u8) -> i32;\n"
                 "extern \"C\" fn fill(p: *mut u8, n: i32);\n"
                 "fn main() -> i32 {\n"
                 "    puts(\"Hello from Ward\");\n"
                 "    return 0;\n"
                 "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(mod->item_count, 3);

    char buf[1024];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));

    const char *expected =
        "(module\n"
        "  (extern \"C\" fn puts ((s (*const u8))) -> i32)\n"
        "  (extern \"C\" fn fill ((p (*mut u8)) (n i32)) -> ())\n"
        "  (fn main () -> i32\n"
        "    (block\n"
        "      (expr (call puts \"Hello from Ward\"))\n"
        "      (return 0)))\n"
        ")\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_parse_control_flow_and_bindings_golden) {
    ParseFixture fx;
    fixture_init(&fx,
                 "fn sum(n: i32) -> i32 {\n"
                 "    let limit: i32 = n;\n"
                 "    var i: i32 = 0;\n"
                 "    var acc = 0;\n"
                 "    while i < limit {\n"
                 "        if i == 3 {\n"
                 "            acc = acc + 10;\n"
                 "        } else if i > 5 {\n"
                 "            acc = acc + 2;\n"
                 "        } else {\n"
                 "            acc = acc + i;\n"
                 "        }\n"
                 "        i = i + 1;\n"
                 "    }\n"
                 "    return acc;\n"
                 "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[2048];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));

    const char *expected =
        "(module\n"
        "  (fn sum ((n i32)) -> i32\n"
        "    (block\n"
        "      (let limit i32 n)\n"
        "      (var i i32 0)\n"
        "      (var acc _ 0)\n"
        "      (while (< i limit)\n"
        "        (block\n"
        "          (if (== i 3)\n"
        "            (block\n"
        "              (assign acc (+ acc 10)))\n"
        "            (if (> i 5)\n"
        "              (block\n"
        "                (assign acc (+ acc 2)))\n"
        "              (block\n"
        "                (assign acc (+ acc i)))))\n"
        "          (assign i (+ i 1))))\n"
        "      (return acc)))\n"
        ")\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_parse_tail_expr_unit_and_grouping) {
    ParseFixture fx;
    fixture_init(&fx,
                 "fn add(a: i32, b: i32) -> i32 {\n"
                 "    (a + b) * 2\n"
                 "}\n"
                 "fn noop() {\n"
                 "    let u: () = ();\n"
                 "    return;\n"
                 "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[1024];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));

    const char *expected =
        "(module\n"
        "  (fn add ((a i32) (b i32)) -> i32\n"
        "    (block\n"
        "      (tail (* (+ a b) 2))))\n"
        "  (fn noop () -> ()\n"
        "    (block\n"
        "      (let u () ())\n"
        "      (return)))\n"
        ")\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_parse_should_fail_missing_semicolon) {
    ParseFixture fx;
    fixture_init(&fx, "fn main() -> i32 { let x = 1 return x; }");

    (void)parser_parse_module(&fx.parser);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0201");

    fixture_free(&fx);
}

TEST(test_parse_should_fail_bad_expr_and_bad_ptr_type) {
    ParseFixture fx;
    fixture_init(&fx, "fn main() -> i32 { return 1 + / 2; }");
    (void)parser_parse_module(&fx.parser);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0201");
    fixture_free(&fx);

    /* Raw pointer without `const` or `mut` must fail. */
    fixture_init(&fx, "extern \"C\" fn bad(p: *u8) -> i32;");
    (void)parser_parse_module(&fx.parser);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0202");
    fixture_free(&fx);

    /* Non-"C" ABI in extern must fail. */
    fixture_init(&fx, "extern \"Rust\" fn bad() -> i32;");
    (void)parser_parse_module(&fx.parser);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0203");
    fixture_free(&fx);
}

TEST(test_parse_should_fail_unexpected_top_level_token) {
    ParseFixture fx;
    fixture_init(&fx, "let global = 1;");

    (void)parser_parse_module(&fx.parser);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0201");

    fixture_free(&fx);
}

TEST(test_parse_structs_extern_struct_and_enums) {
    ParseFixture fx;
    fixture_init(&fx,
                 "struct Point {\n"
                 "    x: i32,\n"
                 "    y: i32,\n"
                 "}\n"
                 "extern \"C\" struct CPoint {\n"
                 "    x: i32,\n"
                 "    y: i32,\n"
                 "}\n"
                 "enum Shape {\n"
                 "    Empty,\n"
                 "    Circle(i32),\n"
                 "    Rect(i32, i32),\n"
                 "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(mod->item_count, 3);

    char buf[1024];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));

    const char *expected =
        "(module\n"
        "  (struct Point ((x i32) (y i32)))\n"
        "  (extern \"C\" struct CPoint ((x i32) (y i32)))\n"
        "  (enum Shape ((Empty) (Circle i32) (Rect i32 i32)))\n"
        ")\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_parse_refs_field_access_and_constructors) {
    ParseFixture fx;
    fixture_init(&fx,
                 "fn use_types(r: &Point, mr: &mut i32, flag: bool) -> i32 {\n"
                 "    var p = Point { x: 1, y: 2 };\n"
                 "    let c = Shape::Circle(10);\n"
                 "    let e = Shape::Empty;\n"
                 "    let rp = &p;\n"
                 "    let mp = &mut p;\n"
                 "    p.x = *mr + r.y;\n"
                 "    *mr = p.x;\n"
                 "    if flag {\n"
                 "        return p.x;\n"
                 "    }\n"
                 "    return 0;\n"
                 "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[2048];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));

    const char *expected =
        "(module\n"
        "  (fn use_types ((r (& Point)) (mr (&mut i32)) (flag bool)) -> i32\n"
        "    (block\n"
        "      (var p _ (struct-lit Point ((x 1) (y 2))))\n"
        "      (let c _ (call Shape::Circle 10))\n"
        "      (let e _ Shape::Empty)\n"
        "      (let rp _ (& p))\n"
        "      (let mp _ (&mut p))\n"
        "      (assign (. p x) (+ (* mr) (. r y)))\n"
        "      (assign (* mr) (. p x))\n"
        "      (if flag\n"
        "        (block\n"
        "          (return (. p x))))\n"
        "      (return 0)))\n"
        ")\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_parse_should_fail_bad_struct_and_enum) {
    ParseFixture fx;

    fixture_init(&fx, "extern \"Rust\" struct Bad { x: i32 }");
    (void)parser_parse_module(&fx.parser);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0203");
    fixture_free(&fx);

    fixture_init(&fx, "struct Bad { x i32 }");
    (void)parser_parse_module(&fx.parser);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0201");
    fixture_free(&fx);

    fixture_init(&fx, "enum Bad { A( }");
    (void)parser_parse_module(&fx.parser);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0202");
    fixture_free(&fx);
}

TEST(test_parse_generic_option_and_result_types) {
    ParseFixture fx;
    fixture_init(&fx,
                 "extern \"C\" fn getenv(name: *const u8) -> Option<&u8>;\n"
                 "fn nested(x: Option<Option<i32>>, r: Result<(), i32>) -> Option<&mut i32> {\n"
                 "    return None;\n"
                 "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[1024];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));

    const char *expected =
        "(module\n"
        "  (extern \"C\" fn getenv ((name (*const u8))) -> (Option (& u8)))\n"
        "  (fn nested ((x (Option (Option i32))) (r (Result () i32))) -> (Option (&mut i32))\n"
        "    (block\n"
        "      (return None)))\n"
        ")\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_parse_match_if_let_and_try) {
    ParseFixture fx;
    fixture_init(&fx,
                 "fn run(o: Option<i32>) -> Option<i32> {\n"
                 "    let v: i32 = o?;\n"
                 "    if let Some(x) = o {\n"
                 "        let y = match o {\n"
                 "            Some(a) => a + 1,\n"
                 "            None => 0,\n"
                 "        };\n"
                 "        return Some(x + y);\n"
                 "    }\n"
                 "    return Some(v);\n"
                 "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[2048];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(try o)");
    ASSERT_STR_CONTAINS(buf, "(if-let (Some x) o");
    ASSERT_STR_CONTAINS(buf, "(match o");
    ASSERT_STR_CONTAINS(buf, "(arm (Some a) (+ a 1))");
    ASSERT_STR_CONTAINS(buf, "(arm None 0)");

    fixture_free(&fx);
}

TEST(test_parse_m4_comptime_params_blocks_if_assert_and_anon_struct_golden) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "fn Pair(comptime T: type) -> type {\n"
        "    return struct { a: T, b: T };\n"
        "}\n"
        "fn max(comptime T: type, a: T, b: T) -> T {\n"
        "    comptime assert(1 == 1, \"ok\");\n"
        "    comptime if T.is_option() {\n"
        "        return a;\n"
        "    } else {\n"
        "        let k: i32 = comptime { 40 + 2 };\n"
        "        return b;\n"
        "    }\n"
        "}\n"
        "fn use_pair(p: Pair(i32)) -> i32 {\n"
        "    return p.a;\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));

    const char *expected =
        "(module\n"
        "  (fn Pair ((comptime T type)) -> type\n"
        "    (block\n"
        "      (return (struct ((a T) (b T))))))\n"
        "  (fn max ((comptime T type) (a T) (b T)) -> T\n"
        "    (block\n"
        "      (comptime-assert (== 1 1) \"ok\")\n"
        "      (comptime-if (call (. T is_option))\n"
        "        (block\n"
        "          (return a))\n"
        "        (block\n"
        "          (let k i32 (comptime (block (+ 40 2))))\n"
        "          (return b)))))\n"
        "  (fn use_pair ((p (type-call Pair i32))) -> i32\n"
        "    (block\n"
        "      (return (. p a))))\n"
        ")\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_parse_m4_comptime_type_arg_and_should_fail) {
    /* Option<i32> as a first-class type argument in expression position */
    ParseFixture fx;
    fixture_init(&fx,
                 "fn main() -> i32 {\n"
                 "    comptime { let x = 1; }\n"
                 "    return inspect(Option<i32>, Some(1));\n"
                 "}\n");
    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[1024];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(expr (comptime (block");
    ASSERT_STR_CONTAINS(buf, "(call inspect (type-lit (Option i32)) (call Some 1))");
    fixture_free(&fx);

    /* Invalid comptime statement: `comptime 123;` */
    ParseFixture fx2;
    fixture_init(&fx2, "fn bad() { comptime 123; }\n");
    (void)parser_parse_module(&fx2.parser);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0201");
    fixture_free(&fx2);
}

TEST(test_parse_m5_trait_impl_for_and_dyn_type_golden) {
    ParseFixture fx;
    fixture_init(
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
        "fn use_dyn(a: &dyn Formatter, b: &mut dyn Formatter) -> i32 {\n"
        "    return a.format() + b.bump(1);\n"
        "}\n"
        "fn bounded(comptime T: Formatter, x: &T) -> i32 {\n"
        "    return x.format();\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(trait Formatter");
    ASSERT_STR_CONTAINS(buf, "(fn format ((self (& Self))) -> i32)");
    ASSERT_STR_CONTAINS(buf, "(impl Formatter for Counter");
    ASSERT_STR_CONTAINS(buf, "(a (& (dyn Formatter)))");
    ASSERT_STR_CONTAINS(buf, "(b (&mut (dyn Formatter)))");
    ASSERT_STR_CONTAINS(buf, "(comptime T Formatter)");

    fixture_free(&fx);
}

int main(void) {
    RUN_TEST(test_parse_pratt_precedence_and_associativity);
    RUN_TEST(test_parse_extern_c_and_pointer_types);
    RUN_TEST(test_parse_control_flow_and_bindings_golden);
    RUN_TEST(test_parse_tail_expr_unit_and_grouping);
    RUN_TEST(test_parse_should_fail_missing_semicolon);
    RUN_TEST(test_parse_should_fail_bad_expr_and_bad_ptr_type);
    RUN_TEST(test_parse_should_fail_unexpected_top_level_token);
    RUN_TEST(test_parse_structs_extern_struct_and_enums);
    RUN_TEST(test_parse_refs_field_access_and_constructors);
    RUN_TEST(test_parse_should_fail_bad_struct_and_enum);
    RUN_TEST(test_parse_generic_option_and_result_types);
    RUN_TEST(test_parse_match_if_let_and_try);
    RUN_TEST(test_parse_m4_comptime_params_blocks_if_assert_and_anon_struct_golden);
    RUN_TEST(test_parse_m4_comptime_type_arg_and_should_fail);
    RUN_TEST(test_parse_m5_trait_impl_for_and_dyn_type_golden);
    return TEST_REPORT("parser");
}
