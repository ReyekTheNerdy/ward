#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"
#include "ward/arena.h"
#include "ward/borrowck.h"
#include "ward/codegen_c.h"
#include "ward/diag.h"
#include "ward/driver.h"
#include "ward/intern.h"
#include "ward/mir.h"
#include "ward/mir_drop.h"
#include "ward/mono.h"
#include "ward/parser.h"
#include "ward/sema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct MonoFixture {
    Arena arena;
    SourceMap sm;
    Interner interner;
    DiagBag diags;
    AstModule *ast;
    SemaModule *sema;
    MirModule *mir;
    bool mono_ok;
    bool sema_ok;
    bool borrowck_ok;
    bool ok;
} MonoFixture;

static void fixture_run(MonoFixture *fx, const char *src) {
    memset(fx, 0, sizeof(*fx));
    arena_init(&fx->arena, 0);
    source_map_init(&fx->sm, &fx->arena);
    interner_init(&fx->interner, &fx->arena, 128);
    diag_bag_init(&fx->diags, &fx->arena);

    FileId fid = source_map_add(&fx->sm, "mono.wd", src, strlen(src));
    Parser parser;
    parser_init(&parser, fid, &fx->sm, &fx->arena, &fx->interner, &fx->diags);
    fx->ast = parser_parse_module(&parser);
    if (diag_has_errors(&fx->diags) || fx->ast == NULL) {
        return;
    }

    fx->ast = mono_module(fx->ast, &fx->arena, &fx->interner, &fx->diags);
    if (diag_has_errors(&fx->diags) || fx->ast == NULL) {
        return;
    }
    fx->mono_ok = true;

    fx->sema =
        sema_check_module(fx->ast, &fx->arena, &fx->interner, &fx->diags);
    if (diag_has_errors(&fx->diags) || fx->sema == NULL) {
        return;
    }
    fx->sema_ok = true;

    fx->mir = mir_lower_module(fx->sema, &fx->arena, &fx->interner);
    if (fx->mir == NULL) {
        return;
    }

    if (!borrowck_check_module(fx->mir, &fx->diags) ||
        diag_has_errors(&fx->diags)) {
        return;
    }
    fx->borrowck_ok = true;

    mir_drop_elaborate(fx->mir, &fx->interner);
    fx->ok = true;
}

static void fixture_free(MonoFixture *fx) { arena_free_all(&fx->arena); }

static int compile_and_exec_mir(const MirModule *mir, char *c_buf,
                                size_t c_buf_size) {
    (void)codegen_c_module(mir, c_buf, c_buf_size);

    char dir_tmpl[] = "/tmp/ward_mono_test_XXXXXX";
    char *tmp_dir = mkdtemp(dir_tmpl);
    if (tmp_dir == NULL) {
        return -1;
    }
    char c_path[512];
    char bin_path[512];
    (void)snprintf(c_path, sizeof(c_path), "%s/prog.c", tmp_dir);
    (void)snprintf(bin_path, sizeof(bin_path), "%s/prog", tmp_dir);

    FILE *f = fopen(c_path, "wb");
    if (f == NULL) {
        (void)rmdir(tmp_dir);
        return -1;
    }
    (void)fwrite(c_buf, 1, strlen(c_buf), f);
    (void)fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    (void)unlink(c_path);
    if (cc_rc != 0) {
        fprintf(stderr, "cc failed: %s\n", cc_err);
        (void)rmdir(tmp_dir);
        return -1;
    }

    int exit_code = -1;
    (void)ward_exec_binary(bin_path, &exit_code);
    (void)unlink(bin_path);
    (void)rmdir(tmp_dir);
    return exit_code;
}

static size_t count_substr(const char *haystack, const char *needle) {
    size_t count = 0;
    size_t nlen = strlen(needle);
    if (nlen == 0) {
        return 0;
    }
    const char *p = haystack;
    while ((p = strstr(p, needle)) != NULL) {
        count++;
        p += nlen;
    }
    return count;
}

TEST(test_mono_generic_max_i32_and_u8) {
    MonoFixture fx;
    fixture_run(&fx,
                "fn max(comptime T: type, a: T, b: T) -> T {\n"
                "    if a > b {\n"
                "        return a;\n"
                "    }\n"
                "    return b;\n"
                "}\n"
                "fn main() -> i32 {\n"
                "    let x: i32 = max(i32, 10, 40);\n"
                "    let y: i32 = max(i32, 2, 1);\n"
                "    let z: u8 = max(u8, 1, 2);\n"
                "    if z == 2 {\n"
                "        return x + y;\n"
                "    }\n"
                "    return 0;\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[16384];
    int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "ward_max__i32");
    ASSERT_STR_CONTAINS(c_buf, "ward_max__u8");
    /* Memoization: ward_max__i32 must be defined only once despite 2 calls */
    ASSERT_EQ_SIZE(count_substr(c_buf, "int32_t ward_max__i32("), 2); /* proto + def */
    ASSERT_EQ_INT(rc, 42);

    fixture_free(&fx);
}

TEST(test_mono_comptime_value_param_nested_and_recursive) {
    MonoFixture fx;
    fixture_run(
        &fx,
        "fn add_k(comptime K: i32, x: i32) -> i32 {\n"
        "    return x + K;\n"
        "}\n"
        "fn max(comptime T: type, a: T, b: T) -> T {\n"
        "    if a > b { return a; }\n"
        "    return b;\n"
        "}\n"
        "fn clamp(comptime T: type, x: T, lo: T, hi: T) -> T {\n"
        "    let above: T = max(T, x, lo);\n"
        "    if above > hi { return hi; }\n"
        "    return above;\n"
        "}\n"
        "fn sum_down(comptime T: type, n: T) -> T {\n"
        "    if n <= 0 { return 0; }\n"
        "    return n + sum_down(T, n - 1);\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let a: i32 = clamp(i32, 100, 0, 20);\n"     /* 20 */
        "    let b: i32 = add_k(7, 5);\n"                /* 12 */
        "    let c: i32 = sum_down(i32, 4);\n"           /* 10 */
        "    return a + b + c;\n"                        /* 42 */
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[16384];
    int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "ward_add_k__7");
    ASSERT_STR_CONTAINS(c_buf, "ward_clamp__i32");
    ASSERT_STR_CONTAINS(c_buf, "ward_max__i32");
    ASSERT_STR_CONTAINS(c_buf, "ward_sum_down__i32");
    ASSERT_EQ_INT(rc, 42);

    fixture_free(&fx);
}

TEST(test_mono_comptime_if_reflection_dead_branch_pruning) {
    MonoFixture fx;
    fixture_run(
        &fx,
        "fn unwrap_or(comptime T: type, val: T, fallback: i32) -> i32 {\n"
        "    comptime if T.is_option() {\n"
        "        return match val {\n"
        "            Some(x) => x,\n"
        "            None => fallback,\n"
        "        };\n"
        "    } else {\n"
        "        return val;\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let a: i32 = unwrap_or(Option<i32>, Some(30), 0);\n"
        "    let b: i32 = unwrap_or(Option<i32>, None, 5);\n"
        "    let c: i32 = unwrap_or(i32, 7, 99);\n"
        "    return a + b + c;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[16384];
    int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "ward_unwrap_or__opt_i32");
    ASSERT_STR_CONTAINS(c_buf, "ward_unwrap_or__i32");
    ASSERT_EQ_INT(rc, 42);

    fixture_free(&fx);
}

TEST(test_mono_borrowck_copy_ok_non_copy_should_fail) {
    /* 1. Copy instantiation (i32) must pass borrow checking and run cleanly */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "fn dup_use(comptime T: type, x: T) -> T {\n"
            "    let a: T = x;\n"
            "    let b: T = x;\n"
            "    return b;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    return dup_use(i32, 42);\n"
            "}\n");

        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_TRUE(fx.ok);
        char c_buf[8192];
        ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
        fixture_free(&fx);
    }

    /* 2. Non-Copy instantiation (droppable Resource) must fail borrowck E0402 */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "struct Resource { id: i32 }\n"
            "impl Resource {\n"
            "    fn drop(self: &mut Self) {}\n"
            "}\n"
            "fn dup_use(comptime T: type, x: T) -> T {\n"
            "    let a: T = x;\n"
            "    let b: T = x;\n"
            "    return b;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let ok_val: i32 = dup_use(i32, 10);\n"
            "    let r: Resource = dup_use(Resource, Resource { id: ok_val });\n"
            "    return r.id;\n"
            "}\n");

        ASSERT_TRUE(fx.mono_ok);
        ASSERT_TRUE(fx.sema_ok);
        ASSERT_FALSE(fx.borrowck_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0402");
        fixture_free(&fx);
    }
}

TEST(test_mono_drop_elaboration_on_generic_fn) {
    MonoFixture fx;
    fixture_run(
        &fx,
        "struct Res { id: i32 }\n"
        "impl Res {\n"
        "    fn drop(self: &mut Self) {}\n"
        "}\n"
        "fn consume(comptime T: type, v: T) -> i32 {\n"
        "    let held: T = v;\n"
        "    return 42;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    return consume(Res, Res { id: 7 });\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[16384];
    int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "ward_consume__Res");
    ASSERT_STR_CONTAINS(c_buf, "ward_Res__drop(");
    ASSERT_EQ_INT(rc, 42);

    fixture_free(&fx);
}

TEST(test_mono_generic_with_generated_struct_type) {
    MonoFixture fx;
    fixture_run(
        &fx,
        "fn Pair(comptime T: type) -> type {\n"
        "    return struct {\n"
        "        a: T,\n"
        "        b: T,\n"
        "    };\n"
        "}\n"
        "fn sum_pair_generic(comptime P: type, p: P) -> i32 {\n"
        "    return p.a + p.b;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let P = Pair(i32);\n"
        "    let p: P = P { a: 19, b: 23 };\n"
        "    return sum_pair_generic(P, p);\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[16384];
    int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "ward_struct_Pair__i32");
    ASSERT_STR_CONTAINS(c_buf, "ward_sum_pair_generic__Pair__i32");
    ASSERT_EQ_INT(rc, 42);

    fixture_free(&fx);
}

TEST(test_mono_should_fail_bad_comptime_arg_and_arity) {
    /* Non-type passed for `comptime T: type` */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "fn id(comptime T: type, x: T) -> T { return x; }\n"
            "fn main() -> i32 { return id(123, 5); }\n");
        ASSERT_FALSE(fx.mono_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }

    /* Wrong arity on generic call */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "fn id(comptime T: type, x: T) -> T { return x; }\n"
            "fn main() -> i32 { return id(i32); }\n");
        ASSERT_FALSE(fx.mono_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }
}

TEST(test_mono_m5_bounded_comptime_and_implements_reflection) {
    /* 1. Positive: bounded `comptime T: Formatter` + `T.implements(Formatter)` */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Formatter {\n"
            "    fn format(self: &Self) -> i32;\n"
            "}\n"
            "struct Alpha { x: i32 }\n"
            "struct Beta { y: i32 }\n"
            "struct Plain { z: i32 }\n"
            "impl Formatter for Alpha {\n"
            "    fn format(self: &Self) -> i32 { return self.x * 2; }\n"
            "}\n"
            "impl Formatter for Beta {\n"
            "    fn format(self: &Self) -> i32 { return self.y + 10; }\n"
            "}\n"
            "fn call_fmt(comptime T: Formatter, v: &T) -> i32 {\n"
            "    return v.format();\n"
            "}\n"
            "fn maybe_fmt(comptime T: type, v: &T) -> i32 {\n"
            "    comptime if T.implements(Formatter) {\n"
            "        return v.format();\n"
            "    } else {\n"
            "        return 2;\n"
            "    }\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    comptime assert(Alpha.implements(Formatter), \"Alpha impls\");\n"
            "    comptime assert(!Plain.implements(Formatter), \"Plain does not\");\n"
            "    let a: Alpha = Alpha { x: 10 };\n"
            "    let b: Beta = Beta { y: 10 };\n"
            "    let p: Plain = Plain { z: 99 };\n"
            "    return call_fmt(Alpha, &a) + call_fmt(Beta, &b) + maybe_fmt(Plain, &p);\n"
            "}\n");

        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_TRUE(fx.ok);

        char c_buf[16384];
        int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
        ASSERT_STR_CONTAINS(c_buf, "ward_call_fmt__Alpha");
        ASSERT_STR_CONTAINS(c_buf, "ward_call_fmt__Beta");
        ASSERT_EQ_INT(rc, 42); /* 20 + 20 + 2 */
        fixture_free(&fx);
    }

    /* 2. Negative: passing Plain to `comptime T: Formatter` must fail E0504 */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Formatter { fn format(self: &Self) -> i32; }\n"
            "struct Plain { z: i32 }\n"
            "fn call_fmt(comptime T: Formatter, v: &T) -> i32 {\n"
            "    return v.format();\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let p: Plain = Plain { z: 1 };\n"
            "    return call_fmt(Plain, &p);\n"
            "}\n");

        ASSERT_FALSE(fx.mono_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }
}

TEST(test_mono_generic_impl_methods) {
    /* 1. Positive: comptime type/value/trait-bounded impl methods, associated
     *    calls, dot-calls, chained calls, and inline generic methods on
     *    comptime-generated structs. */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Val {\n"
            "    fn val(self: &Self) -> i32;\n"
            "}\n"
            "struct Pair { a: i32, b: i32 }\n"
            "impl Val for Pair {\n"
            "    fn val(self: &Self) -> i32 { return self.a + self.b; }\n"
            "}\n"
            "struct Calc { base: i32 }\n"
            "impl Calc {\n"
            "    fn make(b: i32) -> Self { return Self { base: b }; }\n"
            "    fn type_size(comptime T: type) -> usize { return T.size(); }\n"
            "    fn add_k(self: &Self, comptime K: i32, x: i32) -> i32 {\n"
            "        return self.base + K + x;\n"
            "    }\n"
            "    fn add_size(self: &mut Self, comptime T: type) -> i32 {\n"
            "        let sz: usize = T.size();\n"
            "        self.base = self.base + (sz as i32);\n"
            "        return self.base;\n"
            "    }\n"
            "    fn eval_trait(self: &Self, comptime T: Val, v: &T) -> i32 {\n"
            "        return self.base + v.val();\n"
            "    }\n"
            "}\n"
            "fn Holder(comptime T: type) -> type {\n"
            "    return struct {\n"
            "        item: T,\n"
            "        fn new(v: T) -> Self { return Self { item: v }; }\n"
            "        fn size_sum(self: &Self, comptime U: type) -> i32 {\n"
            "            return (T.size() + U.size()) as i32;\n"
            "        }\n"
            "    };\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    var c = Calc::make(2);\n"
            "    let s1: i32 = Calc::type_size(Pair) as i32;\n"     /* 8 */
            "    let s2: i32 = c.add_size(i32);\n"                  /* c.base = 6 */
            "    let s3: i32 = c.add_k(4, 1);\n"                    /* 6+4+1 = 11 */
            "    let p: Pair = Pair { a: 3, b: 2 };\n"
            "    let s4: i32 = c.eval_trait(Pair, &p);\n"           /* 6+5 = 11 */
            "    let H = Holder(i32);\n"
            "    let h = H::new(99);\n"
            "    let s5: i32 = h.size_sum(u8);\n"                   /* 4+1 = 5 */
            "    let s6: i32 = Calc::make(1).add_k(0, 0);\n"        /* 1 */
            "    return s1 + s2 + s3 + s4 + s5 + s6;\n"             /* 8+6+11+11+5+1 = 42 */
            "}\n");

        if (diag_has_errors(&fx.diags)) {
            char dbuf[2048];
            diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
            fprintf(stderr, "generic impl methods diagnostics:\n%s\n", dbuf);
        }
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_TRUE(fx.ok);

        char c_buf[32768];
        int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
        ASSERT_STR_CONTAINS(c_buf, "ward_Calc__add_size__i32");
        ASSERT_STR_CONTAINS(c_buf, "ward_Calc__type_size__Pair");
        ASSERT_STR_CONTAINS(c_buf, "ward_Holder__i32__size_sum__u8");
        ASSERT_EQ_INT(rc, 42);
        fixture_free(&fx);
    }

    /* 2. Negative: trait bound violation on generic impl method -> E0504 */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Val { fn val(self: &Self) -> i32; }\n"
            "struct Plain { x: i32 }\n"
            "struct Sink { n: i32 }\n"
            "impl Sink {\n"
            "    fn emit(self: &Self, comptime T: Val, v: &T) -> i32 {\n"
            "        return v.val();\n"
            "    }\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let s = Sink { n: 0 };\n"
            "    let p = Plain { x: 1 };\n"
            "    return s.emit(Plain, &p);\n"
            "}\n");

        ASSERT_FALSE(fx.mono_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }

    /* 3. Negative: wrong arity on generic impl method -> E0504 */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "struct Calc { base: i32 }\n"
            "impl Calc {\n"
            "    fn add_k(self: &Self, comptime K: i32, x: i32) -> i32 {\n"
            "        return self.base + K + x;\n"
            "    }\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let c = Calc { base: 1 };\n"
            "    return c.add_k(5);\n"
            "}\n");

        ASSERT_FALSE(fx.mono_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }
}

TEST(test_mono_anon_struct_trait_impls_and_dyn_dispatch) {
    /* 1. Positive: inline `impl Trait { ... }` inside anon struct + top-level
     *    `impl Trait for TypeCall` + reflection + `&dyn Trait` dispatch */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Score {\n"
            "    fn score(self: &Self) -> i32;\n"
            "}\n"
            "trait Extra {\n"
            "    fn bonus(self: &Self) -> i32;\n"
            "}\n"
            "fn Wrapper(comptime T: type) -> type {\n"
            "    return struct {\n"
            "        val: T,\n"
            "        pub fn new(v: T) -> Self { return Self { val: v }; }\n"
            "        impl Score {\n"
            "            fn score(self: &Self) -> i32 {\n"
            "                return (self.val as i32) + (T.size() as i32);\n"
            "            }\n"
            "        }\n"
            "    };\n"
            "}\n"
            "impl Extra for Wrapper(i32) {\n"
            "    fn bonus(self: &Self) -> i32 { return 5; }\n"
            "}\n"
            "impl Wrapper(i32) {\n"
            "    fn doubled(self: &Self) -> i32 { return self.val * 2; }\n"
            "}\n"
            "fn read_dyn(s: &dyn Score) -> i32 { return s.score(); }\n"
            "fn read_bound(comptime S: Score, x: &S) -> i32 { return x.score(); }\n"
            "fn main() -> i32 {\n"
            "    comptime assert(Wrapper(i32).implements(Score), \"i32 Score\");\n"
            "    comptime assert(Wrapper(u8).implements(Score), \"u8 Score\");\n"
            "    comptime assert(Wrapper(i32).implements(Extra), \"i32 Extra\");\n"
            "    comptime assert(!Wrapper(u8).implements(Extra), \"u8 !Extra\");\n"
            "    let W32 = Wrapper(i32);\n"
            "    let W8 = Wrapper(u8);\n"
            "    let a = W32::new(6);\n"         /* score = 6+4 = 10, doubled = 12, bonus = 5 */
            "    let b = W8::new(4);\n"          /* score = 4+1 = 5 */
            "    let d1: i32 = read_dyn(&a);\n"  /* 10 */
            "    let d2: i32 = read_dyn(&b);\n"  /* 5 */
            "    let b1: i32 = read_bound(W32, &a);\n" /* 10 */
            "    return d1 + d2 + b1 + a.bonus() + a.doubled();\n" /* 10+5+10+5+12 = 42 */
            "}\n");

        if (diag_has_errors(&fx.diags)) {
            char dbuf[2048];
            diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
            fprintf(stderr, "anon struct trait impl diagnostics:\n%s\n", dbuf);
        }
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_TRUE(fx.ok);

        char c_buf[32768];
        int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
        ASSERT_EQ_INT(rc, 42);
        fixture_free(&fx);
    }

    /* 2. Negative: inline `impl Trait` missing required method -> Sema E0308 */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Score {\n"
            "    fn score(self: &Self) -> i32;\n"
            "    fn label(self: &Self) -> i32;\n"
            "}\n"
            "fn Bad(comptime T: type) -> type {\n"
            "    return struct {\n"
            "        v: T,\n"
            "        impl Score {\n"
            "            fn score(self: &Self) -> i32 { return 1; }\n"
            "        }\n"
            "    };\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let B = Bad(i32);\n"
            "    let b = B { v: 0 };\n"
            "    return b.v;\n"
            "}\n");

        ASSERT_TRUE(fx.mono_ok);
        ASSERT_FALSE(fx.sema_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0308");
        fixture_free(&fx);
    }
}

TEST(test_mono_anon_struct_lifetimes_and_borrowck) {
    /* 1. Positive: generic SliceIter(T)<'a> with next(&mut self) -> Option<&'a T> */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "fn SliceIter(comptime T: type) -> type {\n"
            "    return struct<'a> {\n"
            "        slice: &'a [T],\n"
            "        idx: usize,\n"
            "        pub fn new(s: &'a [T]) -> Self {\n"
            "            return Self { slice: s, idx: 0 };\n"
            "        }\n"
            "        pub fn next(self: &mut Self) -> Option<&'a T> {\n"
            "            if self.idx >= self.slice.len() {\n"
            "                return Option::None;\n"
            "            }\n"
            "            let item: &'a T = &self.slice[self.idx];\n"
            "            self.idx = self.idx + 1;\n"
            "            return Option::Some(item);\n"
            "        }\n"
            "    };\n"
            "}\n"
            "fn make_i32_iter<'a>(s: &'a [i32]) -> SliceIter(i32)<'a> {\n"
            "    let Iter = SliceIter(i32);\n"
            "    return Iter::new(s);\n"
            "}\n"
            "fn make_opt_iter<'a>(s: &'a [u8]) -> Option<SliceIter(u8)<'a>> {\n"
            "    let Iter = SliceIter(u8);\n"
            "    let it: Iter<'a> = Iter::new(s);\n"
            "    return Option::Some(it);\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    var arr: [i32; 3] = [0; 3];\n"
            "    arr[0] = 10;\n"
            "    arr[1] = 15;\n"
            "    arr[2] = 12;\n"
            "    var it = make_i32_iter(&arr[..]);\n"
            "    var sum: i32 = 0;\n"
            "    while true {\n"
            "        if let Some(v) = it.next() {\n"
            "            sum = sum + *v;\n"
            "        } else {\n"
            "            break;\n"
            "        }\n"
            "    }\n"
            "    var bytes: [u8; 2] = [0; 2];\n"
            "    bytes[0] = 2;\n"
            "    bytes[1] = 3;\n"
            "    if let Some(mut_it) = make_opt_iter(&bytes[..]) {\n"
            "        var bit = mut_it;\n"
            "        while true {\n"
            "            if let Some(b) = bit.next() {\n"
            "                sum = sum + (*b as i32);\n"
            "            } else {\n"
            "                break;\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "    return sum;\n" /* 10 + 15 + 12 + 2 + 3 = 42 */
            "}\n");

        if (diag_has_errors(&fx.diags)) {
            char dbuf[2048];
            diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
            fprintf(stderr, "anon struct lifetimes diagnostics:\n%s\n", dbuf);
        }
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_TRUE(fx.ok);

        char c_buf[32768];
        int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
        ASSERT_EQ_INT(rc, 42);
        fixture_free(&fx);
    }

    /* 2. Negative: returning SliceIter borrowing local array -> borrowck E0405 */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "fn SliceIter(comptime T: type) -> type {\n"
            "    return struct<'a> {\n"
            "        slice: &'a [T],\n"
            "        idx: usize,\n"
            "        pub fn new(s: &'a [T]) -> Self {\n"
            "            return Self { slice: s, idx: 0 };\n"
            "        }\n"
            "    };\n"
            "}\n"
            "fn dangling<'a>() -> SliceIter(i32)<'a> {\n"
            "    let local: [i32; 2] = [1; 2];\n"
            "    let Iter = SliceIter(i32);\n"
            "    return Iter::new(&local[..]);\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let _it = dangling();\n"
            "    return 0;\n"
            "}\n");

        ASSERT_TRUE(fx.mono_ok);
        ASSERT_TRUE(fx.sema_ok);
        ASSERT_FALSE(fx.borrowck_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 3. Negative: undeclared lifetime `'b` inside `struct<'a>` -> Sema E0310 */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "fn BadView(comptime T: type) -> type {\n"
            "    return struct<'a> {\n"
            "        data: &'b T,\n"
            "    };\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let V = BadView(i32);\n"
            "    let x: i32 = 1;\n"
            "    let v = V { data: &x };\n"
            "    return *v.data;\n"
            "}\n");

        ASSERT_TRUE(fx.mono_ok);
        ASSERT_FALSE(fx.sema_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0310");
        fixture_free(&fx);
    }
}

TEST(test_mono_enum_generic_methods_and_bounded_comptime) {
    MonoFixture fx;
    fixture_run(
        &fx,
        "trait Tag {\n"
        "    fn tag_id(self: &Self) -> i32;\n"
        "}\n"
        "enum Val {\n"
        "    Empty,\n"
        "    Num(i32)\n"
        "}\n"
        "impl Val {\n"
        "    fn from_const(comptime V: i32) -> Self {\n"
        "        return Self::Num(V);\n"
        "    }\n"
        "    fn offset(self: &Self, comptime K: i32) -> i32 {\n"
        "        return match self {\n"
        "            Self::Empty => K,\n"
        "            Self::Num(n) => (*n) + K,\n"
        "        };\n"
        "    }\n"
        "}\n"
        "impl Tag for Val {\n"
        "    fn tag_id(self: &Self) -> i32 {\n"
        "        return match self {\n"
        "            Self::Empty => 1,\n"
        "            Self::Num(_) => 2,\n"
        "        };\n"
        "    }\n"
        "}\n"
        "fn get_tag(comptime T: Tag, x: &T) -> i32 {\n"
        "    return x.tag_id();\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let p: Val = Val::from_const(25);\n"
        "    let a: i32 = p.offset(10);\n"
        "    let b: i32 = get_tag(Val, &p);\n"
        "    let c: i32 = Val::Empty.offset(5);\n"
        "    return a + b + c;\n"
        "}\n");

    ASSERT_TRUE(fx.mono_ok);
    ASSERT_TRUE(fx.sema_ok);
    ASSERT_TRUE(fx.borrowck_ok);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
    fixture_free(&fx);
}

TEST(test_mono_generic_impl_option_result_lazy_and_traits) {
    /* Positive: generic inherent impls (lazy per method, with extra method
     * comptime params, chained calls) + conditional trait impls (recursive
     * Option<Option<i32>>, reflection, bounded comptime, and &dyn Trait). */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Eq {\n"
            "    fn eq(self: &Self, other: &Self) -> bool;\n"
            "}\n"
            "trait Score {\n"
            "    fn score(self: &Self) -> i32;\n"
            "}\n"
            "impl Eq for i32 {\n"
            "    fn eq(self: &Self, other: &Self) -> bool { return *self == *other; }\n"
            "}\n"
            "impl Eq for u8 {\n"
            "    fn eq(self: &Self, other: &Self) -> bool { return *self == *other; }\n"
            "}\n"
            "impl Score for i32 {\n"
            "    fn score(self: &Self) -> i32 { return *self; }\n"
            "}\n"
            "struct NoCopy {\n"
            "    id: i32,\n"
            "}\n"
            "impl NoCopy {\n"
            "    fn drop(self: &mut Self) {}\n"
            "}\n"
            "impl(comptime T: type) Option<T> {\n"
            "    pub fn is_some(self: &Self) -> bool {\n"
            "        return match self {\n"
            "            Some(_) => true,\n"
            "            None => false,\n"
            "        };\n"
            "    }\n"
            "    pub fn unwrap_or(self: Self, fallback: T) -> T {\n"
            "        return match self {\n"
            "            Some(v) => v,\n"
            "            None => fallback,\n"
            "        };\n"
            "    }\n"
            "    pub fn ok_or(self: Self, comptime E: type, err: E) -> Result<T, E> {\n"
            "        return match self {\n"
            "            Some(v) => Ok(v),\n"
            "            None => Err(err),\n"
            "        };\n"
            "    }\n"
            "    pub fn copy_only(self: &Self) -> T {\n"
            "        comptime assert(T.is_copy(), \"copy_only requires Copy T\");\n"
            "        return match *self {\n"
            "            Some(v) => v,\n"
            "            None => {\n"
            "                comptime assert(false, \"unreachable\");\n"
            "                return match *self { Some(x) => x, None => x };\n"
            "            },\n"
            "        };\n"
            "    }\n"
            "}\n"
            "impl(comptime T: type, comptime E: type) Result<T, E> {\n"
            "    pub fn is_ok(self: &Self) -> bool {\n"
            "        return match self {\n"
            "            Ok(_) => true,\n"
            "            Err(_) => false,\n"
            "        };\n"
            "    }\n"
            "    pub fn ok(self: Self) -> Option<T> {\n"
            "        return match self {\n"
            "            Ok(v) => Some(v),\n"
            "            Err(_) => None,\n"
            "        };\n"
            "    }\n"
            "}\n"
            "impl(comptime T: Eq) Eq for Option<T> {\n"
            "    fn eq(self: &Self, other: &Self) -> bool {\n"
            "        return match self {\n"
            "            Some(a) => match other {\n"
            "                Some(b) => a.eq(b),\n"
            "                None => false,\n"
            "            },\n"
            "            None => match other {\n"
            "                Some(_) => false,\n"
            "                None => true,\n"
            "            },\n"
            "        };\n"
            "    }\n"
            "}\n"
            "impl(comptime T: Eq, comptime E: Eq) Eq for Result<T, E> {\n"
            "    fn eq(self: &Self, other: &Self) -> bool {\n"
            "        return match self {\n"
            "            Ok(a) => match other {\n"
            "                Ok(b) => a.eq(b),\n"
            "                Err(_) => false,\n"
            "            },\n"
            "            Err(a) => match other {\n"
            "                Ok(_) => false,\n"
            "                Err(b) => a.eq(b),\n"
            "            },\n"
            "        };\n"
            "    }\n"
            "}\n"
            "impl(comptime T: Score) Score for Option<T> {\n"
            "    fn score(self: &Self) -> i32 {\n"
            "        return match self {\n"
            "            Some(v) => v.score(),\n"
            "            None => 0,\n"
            "        };\n"
            "    }\n"
            "}\n"
            "fn check_eq(comptime T: Eq, a: &T, b: &T) -> bool {\n"
            "    return a.eq(b);\n"
            "}\n"
            "fn dyn_score(s: &dyn Score) -> i32 {\n"
            "    return s.score();\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    comptime assert(Option<i32>.implements(Eq), \"Option<i32>: Eq\");\n"
            "    comptime assert(Option<Option<i32>>.implements(Eq), \"nested Option: Eq\");\n"
            "    comptime assert(!Option<NoCopy>.implements(Eq), \"Option<NoCopy>: !Eq\");\n"
            "    comptime assert(Result<i32, u8>.implements(Eq), \"Result<i32, u8>: Eq\");\n"
            "    comptime assert(!Result<i32, NoCopy>.implements(Eq), \"Result<i32, NoCopy>: !Eq\");\n"
            "    let nc: Option<NoCopy> = Some(NoCopy { id: 1 });\n"
            "    if !nc.is_some() { return 1; }\n" /* copy_only is NEVER instantiated! */
            "    let o1: Option<i32> = Some(20);\n"
            "    let o2: Option<i32> = Some(20);\n"
            "    let n1: Option<Option<i32>> = Some(Some(5));\n"
            "    let n2: Option<Option<i32>> = Some(Some(5));\n"
            "    let r1: Result<i32, u8> = Ok(10);\n"
            "    let r2: Result<i32, u8> = Ok(10);\n"
            "    if !check_eq(Option<i32>, &o1, &o2) { return 2; }\n"
            "    if !check_eq(Option<Option<i32>>, &n1, &n2) { return 3; }\n"
            "    if !check_eq(Result<i32, u8>, &r1, &r2) { return 4; }\n"
            "    let s_dyn: i32 = dyn_score(&o1);\n" /* 20 */
            "    let chained: i32 = r1.ok().unwrap_or(0);\n" /* 10 */
            "    let chained2: i32 = Some(12).ok_or(u8, 0).ok().unwrap_or(0);\n" /* 12 */
            "    return s_dyn + chained + chained2;\n" /* 42 */
            "}\n");

        ASSERT_TRUE(fx.mono_ok);
        ASSERT_TRUE(fx.sema_ok);
        ASSERT_TRUE(fx.borrowck_ok);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_NOT_NULL(fx.mir);

        char c_buf[32768];
        ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
        fixture_free(&fx);
    }

    /* Negative: bounded comptime rejects Option<NoEq> when NoEq doesn't impl Eq */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Eq { fn eq(self: &Self, other: &Self) -> bool; }\n"
            "struct NoEq { x: i32 }\n"
            "impl(comptime T: Eq) Eq for Option<T> {\n"
            "    fn eq(self: &Self, other: &Self) -> bool { return true; }\n"
            "}\n"
            "fn check_eq(comptime T: Eq, a: &T, b: &T) -> bool {\n"
            "    return a.eq(b);\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let a: Option<NoEq> = None;\n"
            "    let b: Option<NoEq> = None;\n"
            "    if check_eq(Option<NoEq>, &a, &b) { return 0; }\n"
            "    return 1;\n"
            "}\n");

        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }
}

TEST(test_mono_generic_impl_map_arrays_repeated_params_and_drops) {
    /* Option::map with fn ptr + extra comptime U, generic fn calling Option
     * method, repeated param Result<T, T>, [T; N] comptime len param, and
     * deterministic drops on non-Copy Option<Res>. */
    MonoFixture fx;
    fixture_run(
        &fx,
        "static mut DROPS: i32 = 0;\n"
        "struct Res {\n"
        "    v: i32,\n"
        "}\n"
        "impl Res {\n"
        "    fn drop(self: &mut Self) {\n"
        "        unsafe { DROPS = DROPS + 1; }\n"
        "    }\n"
        "}\n"
        "impl(comptime T: type) Option<T> {\n"
        "    pub fn is_some(self: &Self) -> bool {\n"
        "        return match self {\n"
        "            Some(_) => true,\n"
        "            None => false,\n"
        "        };\n"
        "    }\n"
        "    pub fn unwrap_or(self: Self, fallback: T) -> T {\n"
        "        return match self {\n"
        "            Some(v) => v,\n"
        "            None => fallback,\n"
        "        };\n"
        "    }\n"
        "    pub fn map(self: Self, comptime U: type, f: fn(T) -> U) -> Option<U> {\n"
        "        return match self {\n"
        "            Some(v) => Some(f(v)),\n"
        "            None => None,\n"
        "        };\n"
        "    }\n"
        "}\n"
        "impl(comptime T: type) Result<T, T> {\n"
        "    pub fn into_inner(self: Self) -> T {\n"
        "        return match self {\n"
        "            Ok(v) => v,\n"
        "            Err(e) => e,\n"
        "        };\n"
        "    }\n"
        "}\n"
        "impl(comptime T: type, comptime N: usize) [T; N] {\n"
        "    pub fn arr_len(self: &Self) -> usize {\n"
        "        return N;\n"
        "    }\n"
        "}\n"
        "fn double_i32(x: i32) -> i32 { return x * 2; }\n"
        "fn check_opt(comptime T: type, x: Option<T>) -> bool {\n"
        "    return x.is_some();\n"
        "}\n"
        "fn run_drops() -> i32 {\n"
        "    let o: Option<Res> = Some(Res { v: 10 });\n"
        "    let r: Res = o.unwrap_or(Res { v: 99 });\n" /* fallback dropped inside unwrap_or */
        "    return r.v;\n" /* r dropped at exit */
        "}\n"
        "fn main() -> i32 {\n"
        "    let m: i32 = Some(10).map(i32, double_i32).unwrap_or(0);\n" /* 20 */
        "    let same_res: Result<i32, i32> = Err(7);\n"
        "    let s: i32 = same_res.into_inner();\n" /* 7 */
        "    let arr: [u8; 3] = [1, 2, 3];\n"
        "    let al: i32 = arr.arr_len() as i32;\n" /* 3 */
        "    if !check_opt(i32, Some(1)) { return 1; }\n"
        "    let rv: i32 = run_drops();\n" /* 10, DROPS becomes 2 */
        "    let d: i32 = unsafe { DROPS };\n" /* 2 */
        "    return m + s + al + rv + d;\n" /* 20 + 7 + 3 + 10 + 2 = 42 */
        "}\n");

    ASSERT_TRUE(fx.mono_ok);
    ASSERT_TRUE(fx.sema_ok);
    ASSERT_TRUE(fx.borrowck_ok);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[32768];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
    fixture_free(&fx);
}

TEST(test_mono_comptime_multi_trait_bounds) {
    /* Positive: multi-trait bounds on `-> type` fn, regular generic fn,
     * literal `()` arg coercion, and `impl(comptime T: Hash + Eq)` templates
     * resolved during Pass 0 type alias expansion. */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Hash { fn hash(self: &Self) -> u64; }\n"
            "trait Eq { fn eq(self: &Self, other: &Self) -> bool; }\n"
            "trait Keyed { fn score(self: &Self) -> i32; }\n"
            "impl Hash for i32 {\n"
            "    fn hash(self: &Self) -> u64 { return *self as u64; }\n"
            "}\n"
            "impl Eq for i32 {\n"
            "    fn eq(self: &Self, other: &Self) -> bool { return *self == *other; }\n"
            "}\n"
            "impl Hash for () {\n"
            "    fn hash(self: &Self) -> u64 { return 7; }\n"
            "}\n"
            "impl Eq for () {\n"
            "    fn eq(self: &Self, other: &Self) -> bool { return true; }\n"
            "}\n"
            "impl(comptime T: Hash) Hash for Option<T> {\n"
            "    fn hash(self: &Self) -> u64 {\n"
            "        return match self {\n"
            "            Some(v) => v.hash() + 1,\n"
            "            None => 0,\n"
            "        };\n"
            "    }\n"
            "}\n"
            "impl(comptime T: Eq) Eq for Option<T> {\n"
            "    fn eq(self: &Self, other: &Self) -> bool {\n"
            "        return match self {\n"
            "            Some(a) => match other {\n"
            "                Some(b) => a.eq(b),\n"
            "                None => false,\n"
            "            },\n"
            "            None => match other {\n"
            "                Some(_) => false,\n"
            "                None => true,\n"
            "            },\n"
            "        };\n"
            "    }\n"
            "}\n"
            "impl(comptime T: Hash + Eq) Keyed for Option<T> {\n"
            "    fn score(self: &Self) -> i32 {\n"
            "        return (self.hash() as i32) + 10;\n"
            "    }\n"
            "}\n"
            "fn Pair(comptime K: Hash + Eq) -> type {\n"
            "    return struct {\n"
            "        key: K,\n"
            "        pub fn matches(self: &Self, other: &K) -> bool {\n"
            "            return self.key.hash() == other.hash() && self.key.eq(other);\n"
            "        }\n"
            "    };\n"
            "}\n"
            "fn same_hash_eq(comptime K: Hash + Eq, a: &K, b: &K) -> bool {\n"
            "    return a.hash() == b.hash() && a.eq(b);\n"
            "}\n"
            "type IntPair = Pair(i32);\n"
            "type OptPair = Pair(Option<i32>);\n"
            "fn main() -> i32 {\n"
            "    let p: IntPair = IntPair { key: 20 };\n"
            "    let q: i32 = 20;\n"
            "    if !p.matches(&q) { return 1; }\n"
            "    let o1: Option<i32> = Some(31);\n"
            "    let o2: Option<i32> = Some(31);\n"
            "    let op: OptPair = OptPair { key: o1 };\n"
            "    if !op.matches(&o2) { return 2; }\n"
            "    let u: () = ();\n"
            "    if !same_hash_eq((), &u, &u) { return 3; }\n"
            "    return o2.score();\n" /* (31 + 1) + 10 = 42 */
            "}\n");

        ASSERT_TRUE(fx.mono_ok);
        ASSERT_TRUE(fx.sema_ok);
        ASSERT_TRUE(fx.borrowck_ok);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_NOT_NULL(fx.mir);

        char c_buf[32768];
        ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
        fixture_free(&fx);
    }

    /* Negative: `-> type` fn rejects type missing second trait (`Eq`) */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Hash { fn hash(self: &Self) -> u64; }\n"
            "trait Eq { fn eq(self: &Self, other: &Self) -> bool; }\n"
            "struct OnlyHash { x: i32 }\n"
            "impl Hash for OnlyHash {\n"
            "    fn hash(self: &Self) -> u64 { return self.x as u64; }\n"
            "}\n"
            "fn Pair(comptime K: Hash + Eq) -> type {\n"
            "    return struct { key: K };\n"
            "}\n"
            "type Bad = Pair(OnlyHash);\n"
            "fn main() -> i32 { return 0; }\n");

        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        ASSERT_STR_CONTAINS(fx.diags.items[0].message, "Eq");
        fixture_free(&fx);
    }

    /* Negative: regular generic fn rejects type missing first trait (`Hash`) */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Hash { fn hash(self: &Self) -> u64; }\n"
            "trait Eq { fn eq(self: &Self, other: &Self) -> bool; }\n"
            "struct OnlyEq { x: i32 }\n"
            "impl Eq for OnlyEq {\n"
            "    fn eq(self: &Self, other: &Self) -> bool { return self.x == other.x; }\n"
            "}\n"
            "fn check(comptime K: Hash + Eq, a: &K, b: &K) -> bool {\n"
            "    return a.eq(b);\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let a: OnlyEq = OnlyEq { x: 1 };\n"
            "    let b: OnlyEq = OnlyEq { x: 1 };\n"
            "    if check(OnlyEq, &a, &b) { return 0; }\n"
            "    return 1;\n"
            "}\n");

        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        ASSERT_STR_CONTAINS(fx.diags.items[0].message, "Hash");
        fixture_free(&fx);
    }

    /* Negative: unknown trait in multi-trait bound */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Hash { fn hash(self: &Self) -> u64; }\n"
            "impl Hash for i32 { fn hash(self: &Self) -> u64 { return 0; } }\n"
            "fn check(comptime K: Hash + NoSuchTrait, a: &K) -> u64 {\n"
            "    return a.hash();\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let x: i32 = 1;\n"
            "    return check(i32, &x) as i32;\n"
            "}\n");

        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        ASSERT_STR_CONTAINS(fx.diags.items[0].message, "NoSuchTrait");
        fixture_free(&fx);
    }

    /* Negative: impl(comptime T: Hash + Eq) does not match Option<OnlyHash> */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Hash { fn hash(self: &Self) -> u64; }\n"
            "trait Eq { fn eq(self: &Self, other: &Self) -> bool; }\n"
            "trait Keyed { fn score(self: &Self) -> i32; }\n"
            "struct OnlyHash { x: i32 }\n"
            "impl Hash for OnlyHash { fn hash(self: &Self) -> u64 { return 1; } }\n"
            "impl(comptime T: Hash + Eq) Keyed for Option<T> {\n"
            "    fn score(self: &Self) -> i32 { return 1; }\n"
            "}\n"
            "fn need_keyed(comptime T: Keyed, x: &T) -> i32 { return x.score(); }\n"
            "fn main() -> i32 {\n"
            "    let o: Option<OnlyHash> = None;\n"
            "    return need_keyed(Option<OnlyHash>, &o);\n"
            "}\n");

        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        ASSERT_STR_CONTAINS(fx.diags.items[0].message, "Keyed");
        fixture_free(&fx);
    }
}

TEST(test_mono_type_call_assoc_nested_and_slice_type_expr) {
    /* Combines:
     * - Item #2: `Boxed(i32)::new(20)` + generic assoc `Boxed(i32)::from_as(u8, 6)`
     * - Item #3: nested `Slot(K, V).size()` and `Slot(K, V)::make(...)` inside `Table(K, V)`
     * - Item #7: `&[i32]` and `&mut [u8]` in expression position (comptime args + reflection)
     *            while value `&[1]` still works normally. */
    MonoFixture fx;
    fixture_run(
        &fx,
        "fn Slot(comptime K: type, comptime V: type) -> type {\n"
        "    return struct {\n"
        "        pub key: K,\n"
        "        pub val: V,\n"
        "        pub fn make(k: K, v: V) -> Self {\n"
        "            return Self { key: k, val: v };\n"
        "        }\n"
        "    };\n"
        "}\n"
        "fn Table(comptime K: type, comptime V: type) -> type {\n"
        "    return struct {\n"
        "        pub fn slot_size() -> usize {\n"
        "            return Slot(K, V).size() as usize;\n"
        "        }\n"
        "        pub fn make_key(k: K, v: V) -> K {\n"
        "            let s: Slot(K, V) = Slot(K, V)::make(k, v);\n"
        "            return s.key;\n"
        "        }\n"
        "    };\n"
        "}\n"
        "fn Boxed(comptime T: type) -> type {\n"
        "    return struct {\n"
        "        val: T,\n"
        "        pub fn new(v: T) -> Self { return Self { val: v }; }\n"
        "        pub fn get(self: &Self) -> T { return self.val; }\n"
        "    };\n"
        "}\n"
        "fn size_of(comptime T: type) -> usize {\n"
        "    return T.size() as usize;\n"
        "}\n"
        "fn id_val(comptime T: type, x: T) -> T {\n"
        "    return x;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let b: Boxed(i32) = Boxed(i32)::new(10);\n" /* 10 */
        "    let sz: i32 = Table(i32, u64)::slot_size() as i32;\n" /* 16 */
        "    let k: i32 = Table(i32, u64)::make_key(15, 99);\n" /* 15 */
        "    let s1: usize = size_of(&[i32]);\n"
        "    let s2: usize = (&mut [u8]).size() as usize;\n"
        "    if s1 == 0 || s1 != s2 { return 1; }\n"
        "    let arr: [i32; 1] = [1];\n"
        "    let sl: &[i32] = id_val(&[i32], &arr[..]);\n"
        "    let v: i32 = sl[0 as usize];\n" /* 1 */
        "    return b.get() + sz + k + v;\n" /* 10 + 16 + 15 + 1 = 42 */
        "}\n");

    ASSERT_TRUE(fx.mono_ok);
    ASSERT_TRUE(fx.sema_ok);
    ASSERT_TRUE(fx.borrowck_ok);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[32768];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
    fixture_free(&fx);
}

TEST(test_mono_conditional_impl_on_comptime_struct_and_comptime_before_self) {
    /* Positive:
     * - Item #1: conditional trait impl + inherent impl on `Boxed(T)`, nested
     *            `Boxed(Boxed(i32))`, and multi-arg `FixedBuf(T, N)`.
     * - Item #8: dot-call methods placing `comptime` parameters before `self`
     *            on concrete struct, anon struct, and `impl(comptime ...)`. */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Eq { fn eq(self: &Self, other: &Self) -> bool; }\n"
            "impl Eq for i32 {\n"
            "    fn eq(self: &Self, other: &Self) -> bool { return *self == *other; }\n"
            "}\n"
            "fn Boxed(comptime T: type) -> type {\n"
            "    return struct {\n"
            "        pub val: T,\n"
            "        pub fn tag(comptime U: type, self: &Self, x: U) -> U { return x; }\n"
            "    };\n"
            "}\n"
            "impl(comptime T: Eq) Eq for Boxed(T) {\n"
            "    fn eq(self: &Self, other: &Self) -> bool {\n"
            "        return self.val.eq(&other.val);\n"
            "    }\n"
            "}\n"
            "impl(comptime T: type) Boxed(T) {\n"
            "    pub fn get_copy(self: &Self) -> T { return self.val; }\n"
            "}\n"
            "fn FixedBuf(comptime T: type, comptime N: usize) -> type {\n"
            "    return struct { data: [T; N] };\n"
            "}\n"
            "impl(comptime T: Eq, comptime N: usize) Eq for FixedBuf(T, N) {\n"
            "    fn eq(self: &Self, other: &Self) -> bool {\n"
            "        for i in (0 as usize)..(N as usize) {\n"
            "            if !self.data[i].eq(&other.data[i]) { return false; }\n"
            "        }\n"
            "        return true;\n"
            "    }\n"
            "}\n"
            "struct Bump { base: i32 }\n"
            "impl Bump {\n"
            "    fn bump_val(comptime T: type, self: &mut Self, v: T) -> T {\n"
            "        self.base = self.base + 1;\n"
            "        return v;\n"
            "    }\n"
            "}\n"
            "impl(comptime T: type) Option<T> {\n"
            "    pub fn map_leading(comptime U: type, self: Self, f: fn(T) -> U) -> Option<U> {\n"
            "        return match self {\n"
            "            Some(v) => Some(f(v)),\n"
            "            None => None,\n"
            "        };\n"
            "    }\n"
            "}\n"
            "type BoxI32 = Boxed(i32);\n"
            "type NestBox = Boxed(Boxed(i32));\n"
            "type Buf2 = FixedBuf(i32, 2);\n"
            "fn inc(x: i32) -> i32 { return x + 1; }\n"
            "fn main() -> i32 {\n"
            "    let a: BoxI32 = BoxI32 { val: 10 };\n"
            "    let b: BoxI32 = BoxI32 { val: 10 };\n"
            "    if !a.eq(&b) { return 1; }\n"
            "    let na: NestBox = NestBox { val: a };\n"
            "    let nb: NestBox = NestBox { val: b };\n"
            "    if !na.eq(&nb) { return 2; }\n"
            "    let f1: Buf2 = Buf2 { data: [3, 4] };\n"
            "    let f2: Buf2 = Buf2 { data: [3, 4] };\n"
            "    if !f1.eq(&f2) { return 3; }\n"
            "    var arena: Bump = Bump { base: 0 };\n"
            "    let v1: i32 = arena.bump_val(i32, 20);\n" /* 20, base=1 */
            "    let v2: i32 = Bump::bump_val(i32, &mut arena, 5);\n" /* 5, base=2 */
            "    let v3: i32 = na.get_copy().tag(i32, 4);\n" /* 4 */
            "    let mo: Option<i32> = Some(10).map_leading(i32, inc);\n" /* Some(11) */
            "    let v4: i32 = match mo { Some(x) => x, None => 0 };\n" /* 11 */
            "    return v1 + v2 + v3 + v4 + arena.base;\n" /* 20 + 5 + 4 + 11 + 2 = 42 */
            "}\n");

        ASSERT_TRUE(fx.mono_ok);
        ASSERT_TRUE(fx.sema_ok);
        ASSERT_TRUE(fx.borrowck_ok);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_NOT_NULL(fx.mir);

        char c_buf[32768];
        ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
        fixture_free(&fx);
    }

    /* Negative: `Boxed(NoEq)` does not satisfy `Eq` bound */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait Eq { fn eq(self: &Self, other: &Self) -> bool; }\n"
            "struct NoEq { x: i32 }\n"
            "fn Boxed(comptime T: type) -> type {\n"
            "    return struct { pub val: T };\n"
            "}\n"
            "impl(comptime T: Eq) Eq for Boxed(T) {\n"
            "    fn eq(self: &Self, other: &Self) -> bool { return true; }\n"
            "}\n"
            "fn require_eq(comptime T: Eq, a: &T, b: &T) -> bool {\n"
            "    return a.eq(b);\n"
            "}\n"
            "type BadBox = Boxed(NoEq);\n"
            "fn main() -> i32 {\n"
            "    let a: BadBox = BadBox { val: NoEq { x: 1 } };\n"
            "    let b: BadBox = BadBox { val: NoEq { x: 1 } };\n"
            "    if require_eq(BadBox, &a, &b) { return 0; }\n"
            "    return 1;\n"
            "}\n");

        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }
}

TEST(test_mono_raw_ptr_comptime_type_arg_and_type_call_struct_lit) {
    /* Positive: raw pointer types (*const T / *mut T) in expression position,
     * comptime type-call arguments, reflection, local type alias, conditional
     * impl matching `Boxed(*const T)`, and direct `Boxed(...) { ... }` struct
     * literals (including chained method calls). */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "trait PtrTag {\n"
            "    fn kind_score(self: &Self) -> i32;\n"
            "}\n"
            "fn Boxed(comptime T: type) -> type {\n"
            "    return struct {\n"
            "        pub val: T,\n"
            "        pub fn new(v: T) -> Self { return Self { val: v }; }\n"
            "        pub fn get(self: &Self) -> T { return self.val; }\n"
            "    };\n"
            "}\n"
            "impl(comptime T: type) PtrTag for Boxed(*const T) {\n"
            "    fn kind_score(self: &Self) -> i32 { return 7; }\n"
            "}\n"
            "fn size_of(comptime T: type) -> usize {\n"
            "    return T.size() as usize;\n"
            "}\n"
            "fn id_ptr(comptime T: type, p: *const T) -> *const T {\n"
            "    return p;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let x: u8 = 15;\n"
            "    let b: Boxed(*const u8) = Boxed(*const u8) { val: (&x) as *const u8 };\n"
            "    let v1: i32 = unsafe { *(b.val) } as i32;\n" /* 15 */
            "    let score: i32 = b.kind_score();\n" /* 7 */
            "    var y: i32 = 10;\n"
            "    let p2: *mut i32 = Boxed(*mut i32) { val: (&mut y) as *mut i32 }.get();\n"
            "    let v2: i32 = unsafe { *p2 };\n" /* 10 */
            "    let b3: Boxed(*const u8) = Boxed(*const u8)::new(id_ptr(u8, (&x) as *const u8));\n"
            "    let v3: i32 = unsafe { *(b3.get()) } as i32;\n" /* 15 */
            "    let P = *const u8;\n"
            "    let s1: usize = size_of(*const u8);\n"
            "    let s2: usize = size_of(*mut *const u8);\n"
            "    let s3: usize = (*const u8).size() as usize;\n"
            "    let s4: usize = P.size() as usize;\n"
            "    let s5: usize = (&*const u8).size() as usize;\n"
            "    let s6: usize = [*const u8; 2].size() as usize;\n"
            "    let s7: usize = (&[*const u8]).size() as usize;\n"
            "    if s1 == 0 || s1 != s2 || s1 != s3 || s1 != s4 || s1 != s5 || s6 != s1 * 2 || s7 == 0 {\n"
            "        return 1;\n"
            "    }\n"
            "    return v1 + score + v2 + v3 - 5;\n" /* 15 + 7 + 10 + 15 - 5 = 42 */
            "}\n");

        ASSERT_TRUE(fx.mono_ok);
        ASSERT_TRUE(fx.sema_ok);
        ASSERT_TRUE(fx.borrowck_ok);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_NOT_NULL(fx.mir);

        char c_buf[32768];
        ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
        fixture_free(&fx);
    }

    /* Negative: struct literal whose `type_call` does not return a struct -> E0504 */
    {
        MonoFixture fx;
        fixture_run(
            &fx,
            "fn Identity(comptime T: type) -> type {\n"
            "    return T;\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let x = Identity(*const u8) { val: 0 };\n"
            "    let _ = x;\n"
            "    return 0;\n"
            "}\n");

        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }
}

int main(void) {
    RUN_TEST(test_mono_generic_max_i32_and_u8);
    RUN_TEST(test_mono_comptime_value_param_nested_and_recursive);
    RUN_TEST(test_mono_comptime_if_reflection_dead_branch_pruning);
    RUN_TEST(test_mono_borrowck_copy_ok_non_copy_should_fail);
    RUN_TEST(test_mono_drop_elaboration_on_generic_fn);
    RUN_TEST(test_mono_generic_with_generated_struct_type);
    RUN_TEST(test_mono_should_fail_bad_comptime_arg_and_arity);
    RUN_TEST(test_mono_m5_bounded_comptime_and_implements_reflection);
    RUN_TEST(test_mono_generic_impl_methods);
    RUN_TEST(test_mono_anon_struct_trait_impls_and_dyn_dispatch);
    RUN_TEST(test_mono_anon_struct_lifetimes_and_borrowck);
    RUN_TEST(test_mono_enum_generic_methods_and_bounded_comptime);
    RUN_TEST(test_mono_generic_impl_option_result_lazy_and_traits);
    RUN_TEST(test_mono_generic_impl_map_arrays_repeated_params_and_drops);
    RUN_TEST(test_mono_comptime_multi_trait_bounds);
    RUN_TEST(test_mono_type_call_assoc_nested_and_slice_type_expr);
    RUN_TEST(test_mono_conditional_impl_on_comptime_struct_and_comptime_before_self);
    RUN_TEST(test_mono_raw_ptr_comptime_type_arg_and_type_call_struct_lit);
    return TEST_REPORT("mono");
}
