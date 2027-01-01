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

TEST(test_parse_v02_bitwise_casts_const_static_and_nested_generics) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "const PAGE_SIZE: usize = 1 << 12;\n"
        "static MAGIC: u64 = 0xDEAD;\n"
        "fn calc(a: u32, b: u32, c: u32, p: *const u8) -> bool {\n"
        "    let x: u32 = a | b ^ c & ~a << 1 + 2;\n"
        "    let y: usize = p as usize;\n"
        "    let z: i64 = -1 as i64 + x as i64;\n"
        "    let opt: Option<Option<i32>> = None;\n"
        "    return x & 1 == 0 && y > 0 && z != 0;\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(const PAGE_SIZE usize (<< 1 12))");
    ASSERT_STR_CONTAINS(buf, "(static MAGIC u64 57005)");
    /* Bitwise precedence: `a | (b ^ (c & ((~a) << (1 + 2))))` */
    ASSERT_STR_CONTAINS(buf, "(| a (^ b (& c (<< (~ a) (+ 1 2)))))");
    /* Cast precedence */
    ASSERT_STR_CONTAINS(buf, "(as p usize)");
    ASSERT_STR_CONTAINS(buf, "(+ (as (neg 1) i64) (as x i64))");
    /* Bitwise tighter than comparison: `(x & 1) == 0` */
    ASSERT_STR_CONTAINS(buf, "(== (& x 1) 0)");
    /* Nested generic closing `>>` split */
    ASSERT_STR_CONTAINS(buf, "(Option (Option i32))");

    fixture_free(&fx);
}

TEST(test_parse_v02_break_continue_for_and_match_or_patterns) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "enum Color { Red, Green, Blue }\n"
        "fn loops(arr: [i32; 4], c: Color) -> i32 {\n"
        "    var acc: i32 = 0;\n"
        "    for i in 0..10 {\n"
        "        if i == 2 { continue; }\n"
        "        if i == 7 { break; }\n"
        "        acc = acc + i;\n"
        "    }\n"
        "    for item in arr {\n"
        "        acc = acc + item;\n"
        "    }\n"
        "    let bonus: i32 = match acc {\n"
        "        1 | 2 | 3 => 10,\n"
        "        _ => 20,\n"
        "    };\n"
        "    let cval: i32 = match c {\n"
        "        Color::Red | Color::Blue => 1,\n"
        "        Color::Green => 2,\n"
        "    };\n"
        "    return acc + bonus + cval;\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(for i (range 0 10)");
    ASSERT_STR_CONTAINS(buf, "(continue)");
    ASSERT_STR_CONTAINS(buf, "(break)");
    ASSERT_STR_CONTAINS(buf, "(for item arr");
    ASSERT_STR_CONTAINS(buf, "(arm (or 1 2 3) 10)");
    ASSERT_STR_CONTAINS(buf, "(arm _ 20)");
    ASSERT_STR_CONTAINS(buf, "(arm (or Color::Red Color::Blue) 1)");

    fixture_free(&fx);
}

TEST(test_parse_v02_slices_and_subslicing) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "fn slice_ops<'a>(a: &'a [i32], b: &mut [u8], s: &str) -> &'a [i32] {\n"
        "    let x = a[1..3];\n"
        "    let y = b[..2];\n"
        "    let z = s[1..];\n"
        "    let w = &a[..];\n"
        "    return x;\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(a (&'a (slice i32)))");
    ASSERT_STR_CONTAINS(buf, "(b (&mut (slice u8)))");
    ASSERT_STR_CONTAINS(buf, "(s (& str))");
    ASSERT_STR_CONTAINS(buf, "(slice a 1 3)");
    ASSERT_STR_CONTAINS(buf, "(slice b _ 2)");
    ASSERT_STR_CONTAINS(buf, "(slice s 1 _)");
    ASSERT_STR_CONTAINS(buf, "(& (slice a _ _))");

    fixture_free(&fx);
}

TEST(test_parse_v02_unsafe_fn_and_blocks) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "unsafe fn write_at(p: *mut i32, idx: usize, v: i32) {\n"
        "    *p.add(idx) = v;\n"
        "}\n"
        "fn safe_caller(p: *mut i32) -> i32 {\n"
        "    unsafe { write_at(p, 0, 42); }\n"
        "    let x: i32 = unsafe { *p };\n"
        "    return x;\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(unsafe fn write_at");
    ASSERT_STR_CONTAINS(buf, "(unsafe (block");

    fixture_free(&fx);
}

TEST(test_parse_v02_mod_pub_use_and_qualified_paths) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "mod math;\n"
        "pub mod util;\n"
        "use math::add;\n"
        "pub use util::{Point, Helper};\n"
        "pub const LIMIT: i32 = 10;\n"
        "pub struct Box {\n"
        "    pub x: i32,\n"
        "    secret: i32,\n"
        "}\n"
        "impl Box {\n"
        "    pub fn get(&self) -> i32 { return self.x; }\n"
        "    fn raw(&self) -> i32 { return self.secret; }\n"
        "}\n"
        "pub fn make(p: util::Point) -> util::Point {\n"
        "    return util::Point { x: p.x, y: p.y };\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(mod math)");
    ASSERT_STR_CONTAINS(buf, "(pub mod util)");
    ASSERT_STR_CONTAINS(buf, "(use math::add)");
    ASSERT_STR_CONTAINS(buf, "(pub use util::{Point, Helper})");
    ASSERT_STR_CONTAINS(buf, "(pub const LIMIT i32 10)");
    ASSERT_STR_CONTAINS(buf, "(pub struct Box");
    ASSERT_STR_CONTAINS(buf, "(pub x i32)");
    ASSERT_STR_CONTAINS(buf, "(pub fn get");
    ASSERT_STR_CONTAINS(buf, "(pub fn make");

    fixture_free(&fx);
}

TEST(test_parse_anon_struct_lifetimes_trait_impl_and_type_call_impl) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "trait Display { fn fmt(self: &Self) -> i32; }\n"
        "fn SliceIter(comptime T: type) -> type {\n"
        "    return struct<'a> {\n"
        "        slice: &'a [T],\n"
        "        idx: usize,\n"
        "        pub fn new(s: &'a [T]) -> Self {\n"
        "            return Self { slice: s, idx: 0 };\n"
        "        }\n"
        "        impl Display {\n"
        "            fn fmt(self: &Self) -> i32 { return 1; }\n"
        "        }\n"
        "    };\n"
        "}\n"
        "impl<'a> Display for SliceIter(i32)<'a> {\n"
        "    fn fmt(self: &Self) -> i32 { return 2; }\n"
        "}\n"
        "fn make<'a>(s: &'a [i32]) -> Option<SliceIter(i32)<'a>> {\n"
        "    return None;\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(mod->item_count, 4);

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(impl Display)");
    ASSERT_STR_CONTAINS(buf, "(impl Display for (type-call SliceIter i32 'a)");
    ASSERT_STR_CONTAINS(buf, "(Option (type-call SliceIter i32 'a))");

    fixture_free(&fx);
}

TEST(test_parse_static_mut_and_reject_const_mut) {
    ParseFixture fx;
    fixture_init(&fx,
                 "static mut COUNTER: i32 = 0;\n"
                 "pub static mut BUF: [u8; 4] = [0; 4];\n"
                 "static LIMIT: i32 = 10;\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(mod->item_count, 3);

    char buf[2048];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(static mut COUNTER i32 0)");
    ASSERT_STR_CONTAINS(buf, "(pub static mut BUF (array u8 4)");
    ASSERT_STR_CONTAINS(buf, "(static LIMIT i32 10)");
    fixture_free(&fx);

    /* `const mut` must be rejected */
    fixture_init(&fx, "const mut BAD: i32 = 1;\n");
    (void)parser_parse_module(&fx.parser);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0201");
    fixture_free(&fx);
}

TEST(test_parse_fn_pointer_types) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "struct VTable {\n"
        "    op: fn(i32, i32) -> i32,\n"
        "    notify: fn(),\n"
        "    raw_cb: unsafe fn(*const u8) -> i32,\n"
        "    c_cmp: extern \"C\" fn(*const u8, *const u8) -> i32,\n"
        "    hook: Option<fn(i32) -> i32>\n"
        "}\n"
        "fn apply(f: fn(i32) -> i32, x: i32) -> i32 {\n"
        "    return f(x);\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(mod->item_count, 2);

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(fn (i32 i32) -> i32)");
    ASSERT_STR_CONTAINS(buf, "(fn () -> ())");
    ASSERT_STR_CONTAINS(buf, "(unsafe fn ((*const u8)) -> i32)");
    ASSERT_STR_CONTAINS(buf, "(Option (fn (i32) -> i32))");
    fixture_free(&fx);
}

TEST(test_parse_char_byte_and_float_literals_and_patterns) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "fn check<'a>(r: &'a u8, x: f64) -> i32 {\n"
        "    let c = 'a';\n"
        "    let b = b'\\n';\n"
        "    let f: f32 = -3.25;\n"
        "    let g: f64 = 1.5e2;\n"
        "    match *r {\n"
        "        b'a' | b'z' => 1,\n"
        "        b'\\0' => 2,\n"
        "        _ => 0,\n"
        "    }\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(mod->item_count, 1);

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "'a");
    ASSERT_STR_CONTAINS(buf, "3.25");
    fixture_free(&fx);
}

TEST(test_parse_explicit_array_literals_and_empty_array) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "static HEX: [u8; 4] = [b'0', b'1', b'2', b'3',];\n"
        "fn make() -> [i32; 3] {\n"
        "    let _empty: [i32; 0] = [];\n"
        "    let _single = [42];\n"
        "    let _rep = [0; 4];\n"
        "    return [1, 2, 3];\n"
        "}\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(mod->item_count, 2);

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(array)");
    ASSERT_STR_CONTAINS(buf, "(array 42)");
    ASSERT_STR_CONTAINS(buf, "(array 1 2 3)");
    ASSERT_STR_CONTAINS(buf, "(array-repeat 0 4)");
    fixture_free(&fx);
}

TEST(test_parse_type_aliases_and_use_as_renaming) {
    ParseFixture fx;
    fixture_init(
        &fx,
        "use dep_a::Item as ItemA;\n"
        "pub use dep_b::{Item as ItemB, Helper, Tag as TagB};\n"
        "type Byte = u8;\n"
        "pub type Callback = fn(i32, i32) -> i32;\n"
        "type StrRef<'a> = &'a str;\n");

    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_EQ_SIZE(mod->item_count, 5);

    char buf[4096];
    ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "(use dep_a::Item as ItemA)");
    ASSERT_STR_CONTAINS(buf, "(pub use dep_b::{Item as ItemB, Helper, Tag as TagB})");
    ASSERT_STR_CONTAINS(buf, "(type Byte u8)");
    ASSERT_STR_CONTAINS(buf, "(pub type Callback (fn (i32 i32) -> i32))");
    ASSERT_STR_CONTAINS(buf, "(type StrRef");
    fixture_free(&fx);
}

TEST(test_parse_ward04_nesting_depth_limits) {
    /* Verify deeply nested expressions, unary chains, binary chains, blocks,
     * else-if chains, and nested types are rejected cleanly with E0201 rather
     * than overflowing the call stack. */
    const size_t N = 2000;

    /* 1. Nested parentheses: (((...1...))) */
    {
        size_t cap = N * 2 + 64;
        char *src = malloc(cap);
        ASSERT_NOT_NULL(src);
        size_t pos = (size_t)snprintf(src, cap, "fn f() -> i32 { return ");
        for (size_t i = 0; i < N; i++) {
            src[pos++] = '(';
        }
        src[pos++] = '1';
        for (size_t i = 0; i < N; i++) {
            src[pos++] = ')';
        }
        (void)snprintf(src + pos, cap - pos, "; }\n");

        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
        free(src);
    }

    /* 2. Unary chain: ---...1 */
    {
        size_t cap = N + 64;
        char *src = malloc(cap);
        ASSERT_NOT_NULL(src);
        size_t pos = (size_t)snprintf(src, cap, "fn f() -> i32 { return ");
        for (size_t i = 0; i < N; i++) {
            src[pos++] = '-';
        }
        (void)snprintf(src + pos, cap - pos, "1; }\n");

        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
        free(src);
    }

    /* 3. Binary chain: 1 + 1 + 1 + ... */
    {
        size_t cap = N * 4 + 64;
        char *src = malloc(cap);
        ASSERT_NOT_NULL(src);
        size_t pos = (size_t)snprintf(src, cap, "fn f() -> i32 { return 1");
        for (size_t i = 0; i < N; i++) {
            memcpy(src + pos, " + 1", 4);
            pos += 4;
        }
        (void)snprintf(src + pos, cap - pos, "; }\n");

        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
        free(src);
    }

    /* 4. Nested blocks: {{{...}}} */
    {
        size_t cap = N * 2 + 64;
        char *src = malloc(cap);
        ASSERT_NOT_NULL(src);
        size_t pos = (size_t)snprintf(src, cap, "fn f() ");
        for (size_t i = 0; i < N; i++) {
            src[pos++] = '{';
        }
        for (size_t i = 0; i < N; i++) {
            src[pos++] = '}';
        }
        src[pos] = '\0';

        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
        free(src);
    }

    /* 5. Nested else-if chain */
    {
        size_t cap = N * 20 + 64;
        char *src = malloc(cap);
        ASSERT_NOT_NULL(src);
        size_t pos =
            (size_t)snprintf(src, cap, "fn f(c: bool) { if c {}");
        for (size_t i = 0; i < N; i++) {
            pos += (size_t)snprintf(src + pos, cap - pos, " else if c {}");
        }
        (void)snprintf(src + pos, cap - pos, " }\n");

        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
        free(src);
    }

    /* 6. Deeply nested reference type: & & & ... i32 */
    {
        size_t cap = N * 2 + 64;
        char *src = malloc(cap);
        ASSERT_NOT_NULL(src);
        size_t pos = (size_t)snprintf(src, cap, "type Deep = ");
        for (size_t i = 0; i < N; i++) {
            src[pos++] = '&';
            src[pos++] = ' ';
        }
        (void)snprintf(src + pos, cap - pos, "i32;\n");

        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        ASSERT_STR_CONTAINS(fx.diags.items[0].message, "nesting depth");
        fixture_free(&fx);
        free(src);
    }
}

TEST(test_parse_generic_comptime_impl_blocks) {
    /* Valid generic inherent and trait impls with comptime params and lifetimes */
    {
        const char *src =
            "impl(comptime T: type) Option<T> {\n"
            "    pub fn is_some(self: &Self) -> bool { return true; }\n"
            "}\n"
            "impl(comptime T: Eq) Eq for Option<T> {\n"
            "    fn eq(self: &Self, other: &Self) -> bool { return true; }\n"
            "}\n"
            "impl(comptime T: type, comptime E: type) Result<T, E> {\n"
            "    pub fn is_ok(self: &Self) -> bool { return true; }\n"
            "}\n"
            "impl<'a>(comptime T: type) Option<&'a T> {\n"
            "    pub fn copied(self: Self) -> Option<T> { return None; }\n"
            "}\n"
            "impl(comptime T: type, comptime N: usize) [T; N] {\n"
            "    pub fn count(self: &Self) -> usize { return N; }\n"
            "}\n";
        ParseFixture fx;
        fixture_init(&fx, src);
        AstModule *mod = parser_parse_module(&fx.parser);
        ASSERT_NOT_NULL(mod);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_EQ_UINT(mod->item_count, 5);
        ASSERT_EQ_INT(mod->items[0]->kind, AST_ITEM_IMPL);
        ASSERT_EQ_UINT(mod->items[0]->param_count, 1);
        ASSERT_TRUE(mod->items[0]->params[0].is_comptime);
        ASSERT_NOT_NULL(mod->items[0]->target_type);
        ASSERT_EQ_UINT(mod->items[1]->param_count, 1);
        ASSERT_NE(mod->items[1]->trait_name, SYM_INVALID);
        ASSERT_EQ_UINT(mod->items[2]->param_count, 2);
        ASSERT_EQ_UINT(mod->items[3]->lifetime_param_count, 1);
        ASSERT_EQ_UINT(mod->items[3]->param_count, 1);
        ASSERT_EQ_UINT(mod->items[4]->param_count, 2);

        char dump[2048];
        ast_dump_module(mod, &fx.interner, dump, sizeof(dump));
        ASSERT_STR_CONTAINS(dump, "(impl (comptime T type)");
        ASSERT_STR_CONTAINS(dump, "(impl (comptime T Eq) Eq for");
        fixture_free(&fx);
    }

    /* Negative: non-comptime param in impl(...) */
    {
        const char *src =
            "impl(T: type) Option<T> {\n"
            "    fn is_some(self: &Self) -> bool { return true; }\n"
            "}\n";
        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
    }

    /* Negative: empty impl() */
    {
        const char *src =
            "impl() Option<i32> {\n"
            "    fn is_some(self: &Self) -> bool { return true; }\n"
            "}\n";
        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
    }
}

TEST(test_parse_comptime_multi_trait_bounds) {
    /* Valid: multi-trait bounds on fn, -> type fn, qualified traits, and impl(comptime ...) */
    {
        const char *src =
            "fn Pair(comptime K: Hash + Eq) -> type {\n"
            "    return struct { key: K };\n"
            "}\n"
            "fn check(comptime K: core::hash::Hash + core::cmp::Eq + Copy, x: &K) -> bool {\n"
            "    return true;\n"
            "}\n"
            "impl(comptime K: Hash + Eq) Hash for Option<K> {\n"
            "    fn hash(self: &Self) -> u64 { return 0; }\n"
            "}\n";
        ParseFixture fx;
        fixture_init(&fx, src);
        AstModule *mod = parser_parse_module(&fx.parser);
        ASSERT_NOT_NULL(mod);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_EQ_SIZE(mod->item_count, 3);

        ASSERT_EQ_SIZE(mod->items[0]->param_count, 1);
        ASSERT_EQ_SIZE(mod->items[0]->params[0].extra_bound_count, 1);

        ASSERT_EQ_SIZE(mod->items[1]->param_count, 2);
        ASSERT_EQ_SIZE(mod->items[1]->params[0].extra_bound_count, 2);

        ASSERT_EQ_SIZE(mod->items[2]->param_count, 1);
        ASSERT_EQ_SIZE(mod->items[2]->params[0].extra_bound_count, 1);

        char buf[1024];
        size_t len = ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
        ASSERT_TRUE(len > 0);
        ASSERT_STR_CONTAINS(buf, "(comptime K (+ Hash Eq))");
        ASSERT_STR_CONTAINS(buf, "(comptime K (+ core::hash::Hash core::cmp::Eq Copy))");
        fixture_free(&fx);
    }

    /* Negative: runtime param cannot use `+` trait bounds */
    {
        const char *src = "fn bad(x: Hash + Eq) -> bool { return true; }\n";
        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
    }

    /* Negative: trailing `+` without second trait */
    {
        const char *src = "fn bad(comptime K: Hash +) -> bool { return true; }\n";
        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0202");
        fixture_free(&fx);
    }

    /* Negative: non-trait type before or after `+` */
    {
        const char *src = "fn bad(comptime K: &i32 + Eq) -> bool { return true; }\n";
        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
    }
    {
        const char *src = "fn bad(comptime K: Hash + &i32) -> bool { return true; }\n";
        ParseFixture fx;
        fixture_init(&fx, src);
        (void)parser_parse_module(&fx.parser);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0201");
        fixture_free(&fx);
    }
}

TEST(test_parse_type_call_assoc_path) {
    const char *src =
        "fn main() -> i32 {\n"
        "    let a = Boxed(i32)::new(42);\n"
        "    let b = alloc::vec::Vec(u8)::with_capacity(8);\n"
        "    return 0;\n"
        "}\n";
    ParseFixture fx;
    fixture_init(&fx, src);
    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[1024];
    size_t len = ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_TRUE(len > 0);
    ASSERT_STR_CONTAINS(buf, "(call (call Boxed i32)::new 42)");
    fixture_free(&fx);
}

TEST(test_parse_raw_ptr_type_expr_and_type_call_struct_lit) {
    const char *src =
        "fn main() -> i32 {\n"
        "    let b: Boxed(*const u8) = Boxed(*const u8) { val: p };\n"
        "    let c = Vec(*mut *const u8)::with_capacity(4);\n"
        "    let d = mod_a::Boxed(*const [u8; 4]) { val: q, };\n"
        "    let e = EmptyBox(*mut i32) {};\n"
        "    let s = (*const u8).size();\n"
        "    let x = *p;\n"
        "    let y = **pp;\n"
        "    if check(x) {\n"
        "        while more(y) {\n"
        "            return 1;\n"
        "        }\n"
        "    }\n"
        "    return 0;\n"
        "}\n";
    ParseFixture fx;
    fixture_init(&fx, src);
    AstModule *mod = parser_parse_module(&fx.parser);
    ASSERT_NOT_NULL(mod);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    char buf[2048];
    size_t len = ast_dump_module(mod, &fx.interner, buf, sizeof(buf));
    ASSERT_TRUE(len > 0);
    ASSERT_STR_CONTAINS(buf, "(type-call Boxed (type-lit (*const u8)))");
    ASSERT_STR_CONTAINS(
        buf, "(struct-lit (call Boxed (type-lit (*const u8))) ((val p)))");
    ASSERT_STR_CONTAINS(
        buf, "(call (call Vec (type-lit (*mut (*const u8))))::with_capacity 4)");
    ASSERT_STR_CONTAINS(buf, "(* p)");
    ASSERT_STR_CONTAINS(buf, "(* (* pp))");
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
    RUN_TEST(test_parse_v02_bitwise_casts_const_static_and_nested_generics);
    RUN_TEST(test_parse_v02_break_continue_for_and_match_or_patterns);
    RUN_TEST(test_parse_v02_slices_and_subslicing);
    RUN_TEST(test_parse_v02_unsafe_fn_and_blocks);
    RUN_TEST(test_parse_v02_mod_pub_use_and_qualified_paths);
    RUN_TEST(test_parse_anon_struct_lifetimes_trait_impl_and_type_call_impl);
    RUN_TEST(test_parse_static_mut_and_reject_const_mut);
    RUN_TEST(test_parse_fn_pointer_types);
    RUN_TEST(test_parse_char_byte_and_float_literals_and_patterns);
    RUN_TEST(test_parse_explicit_array_literals_and_empty_array);
    RUN_TEST(test_parse_type_aliases_and_use_as_renaming);
    RUN_TEST(test_parse_ward04_nesting_depth_limits);
    RUN_TEST(test_parse_generic_comptime_impl_blocks);
    RUN_TEST(test_parse_comptime_multi_trait_bounds);
    RUN_TEST(test_parse_type_call_assoc_path);
    RUN_TEST(test_parse_raw_ptr_type_expr_and_type_call_struct_lit);
    return TEST_REPORT("parser");
}
