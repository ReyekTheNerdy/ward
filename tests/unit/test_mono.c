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

int main(void) {
    RUN_TEST(test_mono_generic_max_i32_and_u8);
    RUN_TEST(test_mono_comptime_value_param_nested_and_recursive);
    RUN_TEST(test_mono_comptime_if_reflection_dead_branch_pruning);
    RUN_TEST(test_mono_borrowck_copy_ok_non_copy_should_fail);
    RUN_TEST(test_mono_drop_elaboration_on_generic_fn);
    RUN_TEST(test_mono_generic_with_generated_struct_type);
    RUN_TEST(test_mono_should_fail_bad_comptime_arg_and_arity);
    RUN_TEST(test_mono_m5_bounded_comptime_and_implements_reflection);
    return TEST_REPORT("mono");
}
