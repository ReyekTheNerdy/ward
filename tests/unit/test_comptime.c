#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"
#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/borrowck.h"
#include "ward/codegen_c.h"
#include "ward/comptime.h"
#include "ward/diag.h"
#include "ward/driver.h"
#include "ward/intern.h"
#include "ward/mir.h"
#include "ward/mir_drop.h"
#include "ward/parser.h"
#include "ward/sema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct ComptimeFixture {
    Arena arena;
    Interner interner;
    SourceMap sm;
    DiagBag diags;
    AstModule *ast;
    SemaModule *sema;
    MirModule *mir;
    bool ok;
} ComptimeFixture;

static void fixture_run(ComptimeFixture *fx, const char *src) {
    memset(fx, 0, sizeof(*fx));
    arena_init(&fx->arena, 0);
    interner_init(&fx->interner, &fx->arena, 64);
    source_map_init(&fx->sm, &fx->arena);
    diag_bag_init(&fx->diags, &fx->arena);

    FileId fid = source_map_add(&fx->sm, "ct.wd", src, strlen(src));
    Parser parser;
    parser_init(&parser, fid, &fx->sm, &fx->arena, &fx->interner, &fx->diags);
    AstModule *parsed = parser_parse_module(&parser);
    if (diag_has_errors(&fx->diags) || parsed == NULL) {
        fx->ok = false;
        return;
    }
    fx->ast =
        comptime_eval_module(parsed, &fx->arena, &fx->interner, &fx->diags);
    if (diag_has_errors(&fx->diags) || fx->ast == NULL) {
        fx->ok = false;
        return;
    }
    fx->sema =
        sema_check_module(fx->ast, &fx->arena, &fx->interner, &fx->diags);
    if (diag_has_errors(&fx->diags) || fx->sema == NULL) {
        fx->ok = false;
        return;
    }
    fx->mir = mir_lower_module(fx->sema, &fx->arena, &fx->interner);
    if (fx->mir == NULL) {
        fx->ok = false;
        return;
    }
    if (!borrowck_check_module(fx->mir, &fx->diags)) {
        fx->ok = false;
        return;
    }
    mir_drop_elaborate(fx->mir, &fx->interner);
    fx->ok = !diag_has_errors(&fx->diags);
}

static void fixture_free(ComptimeFixture *fx) {
    arena_free_all(&fx->arena);
}

static int compile_and_exec_mir(const MirModule *mir, char *c_out,
                                size_t c_out_size) {
    size_t n = codegen_c_module(mir, c_out, c_out_size);
    if (n == 0) {
        return -1;
    }
    char dir_tmpl[] = "/tmp/ward_ct_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    if (dir == NULL) {
        return -1;
    }
    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/prog", dir);
    FILE *f = fopen(c_path, "wb");
    if (f == NULL) {
        rmdir(dir);
        return -1;
    }
    fwrite(c_out, 1, n, f);
    fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    int exit_code = -1;
    if (cc_rc == 0) {
        (void)ward_exec_binary(bin_path, &exit_code);
    }
    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    return exit_code;
}

TEST(test_comptime_constant_folding_and_fn_calls) {
    ComptimeFixture fx;
    fixture_run(&fx,
                "fn sum_to(n: i32) -> i32 {\n"
                "    var i: i32 = 1;\n"
                "    var acc: i32 = 0;\n"
                "    while i <= n {\n"
                "        acc = acc + i;\n"
                "        i = i + 1;\n"
                "    }\n"
                "    return acc;\n"
                "}\n"
                "fn main() -> i32 {\n"
                "    let x: i32 = comptime { sum_to(9) - 3 };\n"
                "    return x;\n"
                "}\n");

    if (diag_has_errors(&fx.diags)) {
        char dbuf[4096];
        diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
        fprintf(stderr, "reflection test diagnostics:\n%s\n", dbuf);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    /* Verify constant folded directly into `const 42` in MIR (no runtime call to sum_to in main) */
    char mir_buf[4096];
    mir_dump_module(fx.mir, mir_buf, sizeof(mir_buf));
    const char *main_mir = strstr(mir_buf, "fn main()");
    ASSERT_NOT_NULL(main_mir);
    ASSERT_STR_CONTAINS(main_mir, "const 42");
    ASSERT_NULL(strstr(main_mir, "sum_to"));

    char c_buf[8192];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);

    fixture_free(&fx);
}

TEST(test_comptime_assert_pass_and_fail_with_exact_span) {
    /* Passing assertion compiles cleanly */
    ComptimeFixture fx_ok;
    fixture_run(&fx_ok,
                "fn main() -> i32 {\n"
                "    comptime assert(2 + 2 == 4, \"math works\");\n"
                "    return 0;\n"
                "}\n");
    ASSERT_FALSE(diag_has_errors(&fx_ok.diags));
    ASSERT_TRUE(fx_ok.ok);
    fixture_free(&fx_ok);

    /* Failing assertion produces E0501 with message and exact line 2 span */
    ComptimeFixture fx_bad;
    fixture_run(&fx_bad,
                "fn main() -> i32 {\n"
                "    comptime assert(2 + 2 == 5, \"bad arithmetic\");\n"
                "    return 0;\n"
                "}\n");
    ASSERT_FALSE(fx_bad.ok);
    ASSERT_TRUE(diag_has_errors(&fx_bad.diags));
    ASSERT_STREQ(fx_bad.diags.items[0].code, "E0501");

    char fmt[1024];
    diag_format_all(&fx_bad.sm, &fx_bad.diags, fmt, sizeof(fmt));
    ASSERT_STR_CONTAINS(fmt, "ct.wd:2:");
    ASSERT_STR_CONTAINS(fmt, "bad arithmetic");
    fixture_free(&fx_bad);
}

TEST(test_comptime_if_dead_branch_pruning) {
    ComptimeFixture fx;
    fixture_run(&fx,
                "fn main() -> i32 {\n"
                "    var out: i32 = 0;\n"
                "    comptime if 1 + 1 == 3 {\n"
                "        // Invalid undefined identifiers & type errors MUST be pruned!\n"
                "        let broken = completely_undefined + \"oops\";\n"
                "        out = broken;\n"
                "    } else comptime if true {\n"
                "        out = 42;\n"
                "    } else {\n"
                "        // Also dead and pruned!\n"
                "        nonexistent_fn(1, 2, 3);\n"
                "    }\n"
                "    return out;\n"
                "}\n");

    if (diag_has_errors(&fx.diags)) {
        char dbuf[4096];
        diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
        fprintf(stderr, "reflection test diagnostics:\n%s\n", dbuf);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[8192];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);

    fixture_free(&fx);
}

TEST(test_comptime_boundary_shared_ref_rodata_promotion) {
    ComptimeFixture fx;
    fixture_run(&fx,
                "fn get_magic() -> &'static i32 {\n"
                "    return comptime {\n"
                "        let v: i32 = 40 + 2;\n"
                "        &v\n"
                "    };\n"
                "}\n"
                "fn main() -> i32 {\n"
                "    let p: &i32 = get_magic();\n"
                "    return *p;\n"
                "}\n");

    if (diag_has_errors(&fx.diags)) {
        char dbuf[4096];
        diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
        fprintf(stderr, "reflection test diagnostics:\n%s\n", dbuf);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[8192];
    int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "static const int32_t ward_rodata_0 = 42;");
    ASSERT_EQ_INT(rc, 42);

    fixture_free(&fx);
}

TEST(test_comptime_should_fail_escaping_mut_ref) {
    ComptimeFixture fx;
    fixture_run(&fx,
                "fn main() -> i32 {\n"
                "    let r: &mut i32 = comptime {\n"
                "        var x: i32 = 10;\n"
                "        &mut x\n"
                "    };\n"
                "    return *r;\n"
                "}\n");

    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0502");
    fixture_free(&fx);
}

TEST(test_comptime_should_fail_div_by_zero) {
    ComptimeFixture fx;
    fixture_run(&fx,
                "fn main() -> i32 {\n"
                "    let x: i32 = comptime { 10 / (3 - 3) };\n"
                "    return x;\n"
                "}\n");

    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0503");

    char fmt[1024];
    diag_format_all(&fx.sm, &fx.diags, fmt, sizeof(fmt));
    ASSERT_STR_CONTAINS(fmt, "ct.wd:2:");
    ASSERT_STR_CONTAINS(fmt, "division by zero");
    fixture_free(&fx);
}

/* ---------- Step 3: First-Class `type` Values & Reflection ---------- */

TEST(test_comptime_type_identity_memoization_and_anon_struct) {
    ComptimeFixture fx;
    fixture_run(&fx,
                "fn Pair(comptime T: type) -> type {\n"
                "    return struct {\n"
                "        a: T,\n"
                "        b: T,\n"
                "    };\n"
                "}\n"
                "fn sum_pair(p: Pair(i32)) -> i32 {\n"
                "    return p.a + p.b;\n"
                "}\n"
                "fn main() -> i32 {\n"
                "    comptime assert(Pair(i32) == Pair(i32), \"same Pair(i32)\");\n"
                "    comptime assert(Pair(i32) != Pair(u8), \"distinct Pair\");\n"
                "    let P = Pair(i32);\n"
                "    let p: P = P { a: 20, b: 22 };\n"
                "    return sum_pair(p);\n"
                "}\n");

    if (diag_has_errors(&fx.diags)) {
        char dbuf[4096];
        diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
        fprintf(stderr, "reflection test diagnostics:\n%s\n", dbuf);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[8192];
    int rc = compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "ward_struct_Pair__i32");
    ASSERT_EQ_INT(rc, 42);

    fixture_free(&fx);
}

TEST(test_comptime_reflection_intrinsics) {
    ComptimeFixture fx;
    fixture_run(
        &fx,
        "extern \"C\" struct CPoint { x: i32, y: i32 }\n"
        "struct Native { a: i32, b: u8 }\n"
        "fn main() -> i32 {\n"
        "    comptime assert(i32.name() == \"i32\", \"i32 name\");\n"
        "    comptime assert(u8.name() == \"u8\", \"u8 name\");\n"
        "    comptime assert(CPoint.name() == \"CPoint\", \"CPoint name\");\n"
        "    comptime assert(i32.size() == 4, \"i32 size\");\n"
        "    comptime assert(u8.size() == 1, \"u8 size\");\n"
        "    comptime assert(bool.size() == 1, \"bool size\");\n"
        "    comptime assert(CPoint.size() == 8, \"CPoint size\");\n"
        "    comptime assert(i32.is_c_abi(), \"i32 c_abi\");\n"
        "    comptime assert(CPoint.is_c_abi(), \"CPoint c_abi\");\n"
        "    comptime assert(!Native.is_c_abi(), \"Native not c_abi\");\n"
        "    comptime assert(!i32.is_option(), \"i32 not option\");\n"
        "    comptime assert(Option<i32>.is_option(), \"Option<i32> is option\");\n"
        "    comptime assert(!Option<i32>.is_c_abi(), \"Option<i32> not c_abi\");\n"
        "    comptime assert(Option<&i32>.is_option(), \"NPO option\");\n"
        "    comptime assert(Option<&i32>.is_c_abi(), \"NPO is c_abi\");\n"
        "    comptime assert(Option<i32>.unwrap_type() == i32, \"unwrap i32\");\n"
        "    comptime assert(Option<CPoint>.unwrap_type() == CPoint, \"unwrap CPoint\");\n"
        "    let sz: i32 = comptime { CPoint.size() + i32.size() * 8 + 2 };\n"
        "    return sz;\n" /* 8 + 32 + 2 = 42 */
        "}\n");

    if (diag_has_errors(&fx.diags)) {
        char dbuf[4096];
        diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
        fprintf(stderr, "reflection test diagnostics:\n%s\n", dbuf);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[8192];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);

    fixture_free(&fx);
}

TEST(test_comptime_should_fail_unwrap_non_option_type) {
    ComptimeFixture fx;
    fixture_run(&fx,
                "fn main() -> i32 {\n"
                "    comptime { let _t = i32.unwrap_type(); }\n"
                "    return 0;\n"
                "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0504");
    fixture_free(&fx);
}

TEST(test_comptime_v02_bitwise_casts_const_static_and_codegen_exec) {
    ComptimeFixture fx;
    fixture_run(
        &fx,
        "const ALIGN: usize = 1 << 3;\n"
        "const MASK: usize = ALIGN - 1;\n"
        "const ALL_U8: u8 = ~0;\n"
        "static BASE: u64 = (0x10 | 0x0A) as u64;\n"
        "fn align_up(addr: usize) -> usize {\n"
        "    return (addr + MASK) & ~MASK;\n"
        "}\n"
        "fn get_base() -> &u64 {\n"
        "    return &BASE;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    comptime assert(ALIGN == 8, \"align must be 8\");\n"
        "    comptime assert(u32.size() == 4, \"u32 size\");\n"
        "    comptime assert(u64.size() == 8, \"u64 size\");\n"
        "    comptime assert(i64.size() == 8, \"i64 size\");\n"
        "    comptime assert(u64.is_c_abi(), \"u64 c abi\");\n"
        "    comptime assert(isize.is_c_abi(), \"isize c abi\");\n"
        "    let arr: [u32; ALIGN] = [1; ALIGN];\n"
        "    let aligned: usize = align_up(13);\n" /* 16 */
        "    let b: &u64 = get_base();\n"          /* 26 */
        "    let delta: isize = -1;\n"
        "    let mask_ok: i64 = (ALL_U8 == 0xFF) as i64;\n" /* 1 */
        "    let wide: i64 = (aligned as i64) + (*b as i64) + (delta as i64) + (arr[0] as i64) + mask_ok - 1;\n"
        "    return wide as i32;\n" /* 16 + 26 - 1 + 1 + 1 - 1 = 42 */
        "}\n");

    ASSERT_TRUE(fx.ok);
    if (diag_has_errors(&fx.diags)) {
        char dbuf[4096];
        diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
        fprintf(stderr, "reflection test diagnostics:\n%s\n", dbuf);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
    ASSERT_STR_CONTAINS(c_buf, "uint32_t");
    ASSERT_STR_CONTAINS(c_buf, "uint64_t");
    ASSERT_STR_CONTAINS(c_buf, "int64_t");
    ASSERT_STR_CONTAINS(c_buf, "ptrdiff_t");
    ASSERT_STR_CONTAINS(c_buf, "static const uint64_t ward_static_BASE = ");

    fixture_free(&fx);
}

TEST(test_comptime_align_and_result_reflection) {
    ComptimeFixture fx;
    fixture_run(
        &fx,
        "struct Plain { a: u8, b: i64 }\n"
        "fn main() -> i32 {\n"
        "    comptime assert(().align() == 1, \"unit align\");\n"
        "    comptime assert(u8.align() == 1, \"u8 align\");\n"
        "    comptime assert(bool.align() == 1, \"bool align\");\n"
        "    comptime assert(i32.align() == 4, \"i32 align\");\n"
        "    comptime assert(u32.align() == 4, \"u32 align\");\n"
        "    comptime assert(i64.align() == 8, \"i64 align\");\n"
        "    comptime assert(u64.align() == 8, \"u64 align\");\n"
        "    comptime assert(Plain.align() == 8, \"Plain align\");\n"
        "    comptime assert([i32; 3].align() == 4, \"array align\");\n"
        "    comptime assert(Option<i64>.align() == 8, \"Option<i64> align\");\n"
        "    comptime assert(Option<()>.align() == 1, \"Option<()> align\");\n"
        "    comptime assert(Result<u8, i32>.align() == 4, \"Result align\");\n"
        "    comptime assert(Result<(), ()>.align() == 1, \"Result ZST align\");\n"
        "    comptime assert(usize.align() == usize.size(), \"usize align\");\n"
        "    comptime assert(!i32.is_result(), \"i32 !is_result\");\n"
        "    comptime assert(!Option<i32>.is_result(), \"Option !is_result\");\n"
        "    comptime assert(Result<i32, u8>.is_result(), \"Result is_result\");\n"
        "    comptime assert(Result<i32, u8>.ok_type() == i32, \"ok_type\");\n"
        "    comptime assert(Result<i32, u8>.err_type() == u8, \"err_type\");\n"
        "    let v: i32 = comptime { Plain.align() + Result<u8, i32>.align() + i64.align() + 22 };\n"
        "    return v;\n" /* 8 + 4 + 8 + 22 = 42 */
        "}\n");

    if (diag_has_errors(&fx.diags)) {
        char dbuf[4096];
        diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
        fprintf(stderr, "align/result reflection diagnostics:\n%s\n", dbuf);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[16384];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
    fixture_free(&fx);
}

TEST(test_comptime_needs_drop_and_is_copy_reflection) {
    ComptimeFixture fx;
    fixture_run(
        &fx,
        "struct Plain { a: u8, b: i64 }\n"
        "struct Res { id: i32 }\n"
        "impl Res {\n"
        "    fn drop(self: &mut Self) {}\n"
        "}\n"
        "struct WrapRes { r: Res }\n"
        "struct MutHolder<'a> { p: &'a mut i32 }\n"
        "enum ERes { Have(Res), Empty }\n"
        "enum EPlain { Num(i32), Empty }\n"
        "fn Boxed(comptime T: type) -> type {\n"
        "    return struct {\n"
        "        val: T,\n"
        "        fn drop(self: &mut Self) {}\n"
        "    };\n"
        "}\n"
        "fn PairNoDrop(comptime T: type) -> type {\n"
        "    return struct { a: T, b: T };\n"
        "}\n"
        "fn drop_tag(comptime T: type) -> i32 {\n"
        "    comptime if T.needs_drop() {\n"
        "        return 20;\n"
        "    } else {\n"
        "        return 2;\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    comptime assert(!i32.needs_drop(), \"i32 !needs_drop\");\n"
        "    comptime assert(i32.is_copy(), \"i32 is_copy\");\n"
        "    comptime assert(!(&i32).needs_drop(), \"&i32 !needs_drop\");\n"
        "    comptime assert((&i32).is_copy(), \"&i32 is_copy\");\n"
        "    comptime assert(!(&mut i32).needs_drop(), \"&mut i32 !needs_drop\");\n"
        "    comptime assert(!(&mut i32).is_copy(), \"&mut i32 !is_copy\");\n"
        "    comptime assert(!Option<&mut i32>.needs_drop(), \"Option<&mut> !needs_drop\");\n"
        "    comptime assert(!Option<&mut i32>.is_copy(), \"Option<&mut> !is_copy\");\n"
        "    comptime assert(!Plain.needs_drop(), \"Plain !needs_drop\");\n"
        "    comptime assert(Plain.is_copy(), \"Plain is_copy\");\n"
        "    comptime assert(Res.needs_drop(), \"Res needs_drop\");\n"
        "    comptime assert(!Res.is_copy(), \"Res !is_copy\");\n"
        "    comptime assert(WrapRes.needs_drop(), \"WrapRes needs_drop\");\n"
        "    comptime assert(!WrapRes.is_copy(), \"WrapRes !is_copy\");\n"
        "    comptime assert(!MutHolder.needs_drop(), \"MutHolder !needs_drop\");\n"
        "    comptime assert(!MutHolder.is_copy(), \"MutHolder !is_copy\");\n"
        "    comptime assert(ERes.needs_drop(), \"ERes needs_drop\");\n"
        "    comptime assert(!ERes.is_copy(), \"ERes !is_copy\");\n"
        "    comptime assert(!EPlain.needs_drop(), \"EPlain !needs_drop\");\n"
        "    comptime assert(EPlain.is_copy(), \"EPlain is_copy\");\n"
        "    comptime assert(Option<Res>.needs_drop(), \"Option<Res> needs_drop\");\n"
        "    comptime assert(Result<i32, Res>.needs_drop(), \"Result<i32, Res> needs_drop\");\n"
        "    comptime assert([Res; 2].needs_drop(), \"[Res; 2] needs_drop\");\n"
        "    comptime assert(![i32; 2].needs_drop(), \"[i32; 2] !needs_drop\");\n"
        "    comptime assert([i32; 2].is_copy(), \"[i32; 2] is_copy\");\n"
        "    comptime assert(Boxed(i32).needs_drop(), \"Boxed(i32) needs_drop\");\n"
        "    comptime assert(!Boxed(i32).is_copy(), \"Boxed(i32) !is_copy\");\n"
        "    comptime assert(!PairNoDrop(i32).needs_drop(), \"PairNoDrop(i32) !needs_drop\");\n"
        "    comptime assert(PairNoDrop(i32).is_copy(), \"PairNoDrop(i32) is_copy\");\n"
        "    comptime assert(PairNoDrop(Res).needs_drop(), \"PairNoDrop(Res) needs_drop\");\n"
        "    comptime assert(!PairNoDrop(Res).is_copy(), \"PairNoDrop(Res) !is_copy\");\n"
        "    let a: i32 = comptime { drop_tag(Res) };\n"
        "    let b: i32 = comptime { drop_tag(Boxed(i32)) };\n"
        "    let c: i32 = comptime { drop_tag(i32) };\n"
        "    return a + b + c;\n" /* 20 + 20 + 2 = 42 */
        "}\n");

    if (diag_has_errors(&fx.diags)) {
        char dbuf[4096];
        diag_format_all(&fx.sm, &fx.diags, dbuf, sizeof(dbuf));
        fprintf(stderr, "needs_drop/is_copy reflection diagnostics:\n%s\n", dbuf);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[16384];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
    fixture_free(&fx);
}

TEST(test_comptime_should_fail_ok_err_type_on_non_result) {
    {
        ComptimeFixture fx;
        fixture_run(&fx,
                    "fn main() -> i32 {\n"
                    "    comptime { let _t = i32.ok_type(); }\n"
                    "    return 0;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        ASSERT_STR_CONTAINS(fx.diags.items[0].message, "Result<T, E>");
        fixture_free(&fx);
    }
    {
        ComptimeFixture fx;
        fixture_run(&fx,
                    "fn main() -> i32 {\n"
                    "    comptime { let _t = Option<i32>.err_type(); }\n"
                    "    return 0;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        ASSERT_STR_CONTAINS(fx.diags.items[0].message, "Result<T, E>");
        fixture_free(&fx);
    }
}

TEST(test_comptime_enum_impl_reflection) {
    ComptimeFixture fx;
    fixture_run(
        &fx,
        "trait Tag {\n"
        "    fn tag_id(self: &Self) -> i32;\n"
        "}\n"
        "enum PlainEnum { A, B(i32) }\n"
        "enum DropEnum { One, Two(i32) }\n"
        "impl Tag for PlainEnum {\n"
        "    fn tag_id(self: &Self) -> i32 {\n"
        "        return match self {\n"
        "            Self::A => 1,\n"
        "            Self::B(v) => (*v) + 2,\n"
        "        };\n"
        "    }\n"
        "}\n"
        "impl DropEnum {\n"
        "    fn drop(self: &mut Self) { let _ = self; }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    comptime assert(PlainEnum.implements(Tag), \"PlainEnum implements Tag\");\n"
        "    comptime assert(!DropEnum.implements(Tag), \"DropEnum does not implement Tag\");\n"
        "    comptime assert(!PlainEnum.needs_drop(), \"PlainEnum no drop\");\n"
        "    comptime assert(PlainEnum.is_copy(), \"PlainEnum is copy\");\n"
        "    comptime assert(DropEnum.needs_drop(), \"DropEnum needs drop\");\n"
        "    comptime assert(!DropEnum.is_copy(), \"DropEnum is not copy\");\n"
        "    let p: PlainEnum = PlainEnum::B(40);\n"
        "    return p.tag_id();\n"
        "}\n");
    ASSERT_TRUE(fx.ok);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
    fixture_free(&fx);
}

TEST(test_comptime_config_target_host_defaults_and_errors) {
    /* 1. Host defaults in comptime assert, const, comptime if, and runtime */
    {
        ComptimeFixture fx;
        fixture_run(
            &fx,
            "const OS: &str = config.target_os();\n"
            "const ARCH: &str = config.target_arch();\n"
            "const PTR_BITS: usize = config.target_ptr_width();\n"
            "fn main() -> i32 {\n"
            "    comptime assert(\n"
            "        config.target_ptr_width() == 64 || config.target_ptr_width() == 32,\n"
            "        \"ptr width must be 32 or 64\"\n"
            "    );\n"
            "    comptime assert(OS == config.target_os(), \"const OS matches\");\n"
            "    comptime assert(ARCH == config.target_arch(), \"const ARCH matches\");\n"
            "    let _os: &str = config.target_os();\n"
            "    let _arch: &str = config.target_arch();\n"
            "    let w: usize = config.target_ptr_width();\n"
            "    comptime if config.target_os() == \"nonexistent_os\" {\n"
            "        return undefined_symbol_must_be_pruned;\n"
            "    } else {\n"
            "        if w == PTR_BITS && (w == 64 || w == 32) {\n"
            "            return 42;\n"
            "        }\n"
            "        return 1;\n"
            "    }\n"
            "}\n");
        ASSERT_TRUE(fx.ok);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_NOT_NULL(fx.mir);

        char c_buf[16384];
        ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
        fixture_free(&fx);
    }

    /* 2. Wrong argument count for config.target_os("linux") -> E0504 */
    {
        ComptimeFixture fx;
        fixture_run(&fx,
                    "fn main() -> i32 {\n"
                    "    comptime { let _ = config.target_os(\"linux\"); }\n"
                    "    return 0;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }

    /* 3. Wrong argument count for config.target_arch(1) -> E0504 */
    {
        ComptimeFixture fx;
        fixture_run(&fx,
                    "fn main() -> i32 {\n"
                    "    comptime { let _ = config.target_arch(1); }\n"
                    "    return 0;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }

    /* 4. Wrong argument count for config.target_ptr_width(64) -> E0504 */
    {
        ComptimeFixture fx;
        fixture_run(&fx,
                    "fn main() -> i32 {\n"
                    "    comptime { let _ = config.target_ptr_width(64); }\n"
                    "    return 0;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0504");
        fixture_free(&fx);
    }
}

TEST(test_comptime_config_target_overrides_and_dead_branch_pruning) {
    const char *src =
        "fn main() -> i32 {\n"
        "    comptime if config.target_os() == \"windows\" {\n"
        "        comptime assert(config.target_arch() == \"aarch64\", \"win arch\");\n"
        "        comptime assert(config.target_ptr_width() == 32, \"win 32-bit\");\n"
        "        return 11;\n"
        "    } else comptime if config.target_os() == \"macos\" {\n"
        "        return invalid_unpruned_macos_ident;\n"
        "    } else {\n"
        "        comptime assert(config.target_os() == \"linux\", \"linux os\");\n"
        "        comptime assert(config.target_arch() == \"x86_64\", \"linux arch\");\n"
        "        comptime assert(config.target_ptr_width() == 64, \"linux 64-bit\");\n"
        "        return 22;\n"
        "    }\n"
        "}\n";

    /* 1. Simulated Windows / aarch64 / 32-bit target -> returns 11 */
    {
        ComptimeFixture fx;
        memset(&fx, 0, sizeof(fx));
        arena_init(&fx.arena, 0);
        interner_init(&fx.interner, &fx.arena, 64);
        source_map_init(&fx.sm, &fx.arena);
        diag_bag_init(&fx.diags, &fx.arena);

        FileId fid = source_map_add(&fx.sm, "win.wd", src, strlen(src));
        Parser parser;
        parser_init(&parser, fid, &fx.sm, &fx.arena, &fx.interner, &fx.diags);
        AstModule *parsed = parser_parse_module(&parser);
        ASSERT_NOT_NULL(parsed);

        ComptimeConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.target_os = "windows";
        cfg.target_arch = "aarch64";
        cfg.target_ptr_width = 32;

        fx.ast = comptime_eval_module_ex(parsed, &fx.arena, &fx.interner,
                                         &fx.diags, &cfg, NULL, NULL);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_NOT_NULL(fx.ast);
        fx.sema = sema_check_module(fx.ast, &fx.arena, &fx.interner, &fx.diags);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        fx.mir = mir_lower_module(fx.sema, &fx.arena, &fx.interner);
        ASSERT_NOT_NULL(fx.mir);
        ASSERT_TRUE(borrowck_check_module(fx.mir, &fx.diags));
        mir_drop_elaborate(fx.mir, &fx.interner);

        char c_buf[16384];
        ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 11);
        fixture_free(&fx);
    }

    /* 2. Simulated Linux / x86_64 / 64-bit target -> returns 22 */
    {
        ComptimeFixture fx;
        memset(&fx, 0, sizeof(fx));
        arena_init(&fx.arena, 0);
        interner_init(&fx.interner, &fx.arena, 64);
        source_map_init(&fx.sm, &fx.arena);
        diag_bag_init(&fx.diags, &fx.arena);

        FileId fid = source_map_add(&fx.sm, "lin.wd", src, strlen(src));
        Parser parser;
        parser_init(&parser, fid, &fx.sm, &fx.arena, &fx.interner, &fx.diags);
        AstModule *parsed = parser_parse_module(&parser);
        ASSERT_NOT_NULL(parsed);

        ComptimeConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.target_os = "linux";
        cfg.target_arch = "x86_64";
        cfg.target_ptr_width = 64;

        fx.ast = comptime_eval_module_ex(parsed, &fx.arena, &fx.interner,
                                         &fx.diags, &cfg, NULL, NULL);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_NOT_NULL(fx.ast);
        fx.sema = sema_check_module(fx.ast, &fx.arena, &fx.interner, &fx.diags);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        fx.mir = mir_lower_module(fx.sema, &fx.arena, &fx.interner);
        ASSERT_NOT_NULL(fx.mir);
        ASSERT_TRUE(borrowck_check_module(fx.mir, &fx.diags));
        mir_drop_elaborate(fx.mir, &fx.interner);

        char c_buf[16384];
        ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 22);
        fixture_free(&fx);
    }
}

TEST(test_comptime_primitives_reflection_and_float_char_eval) {
    ComptimeFixture fx;
    fixture_run(
        &fx,
        "const C_A: u8 = b'A';\n"
        "const C_PI: f64 = 3.5 + 0.5;\n"
        "fn main() -> i32 {\n"
        "    comptime {\n"
        "        comptime assert(i8.size() == 1, \"i8 size\");\n"
        "        comptime assert(i8.align() == 1, \"i8 align\");\n"
        "        comptime assert(i8.is_c_abi(), \"i8 c_abi\");\n"
        "        comptime assert(i8.is_copy(), \"i8 copy\");\n"
        "        comptime assert(!i8.needs_drop(), \"i8 drop\");\n"
        "        comptime assert(i16.size() == 2, \"i16 size\");\n"
        "        comptime assert(i16.align() == 2, \"i16 align\");\n"
        "        comptime assert(u16.size() == 2, \"u16 size\");\n"
        "        comptime assert(u16.align() == 2, \"u16 align\");\n"
        "        comptime assert(f32.size() == 4, \"f32 size\");\n"
        "        comptime assert(f32.align() == 4, \"f32 align\");\n"
        "        comptime assert(f32.is_c_abi(), \"f32 c_abi\");\n"
        "        comptime assert(f32.is_copy(), \"f32 copy\");\n"
        "        comptime assert(f64.size() == 8, \"f64 size\");\n"
        "        comptime assert(f64.align() == 8, \"f64 align\");\n"
        "        comptime assert(f64.is_c_abi(), \"f64 c_abi\");\n"
        "        comptime assert(f64.is_copy(), \"f64 copy\");\n"
        "        comptime assert(b'a' == 97, \"byte lit\");\n"
        "        comptime assert('A' == 65, \"char lit\");\n"
        "        comptime assert((2.5 * 4.0) == 10.0, \"float math\");\n"
        "    }\n"
        "    let x: i32 = (C_A as i32) + (C_PI as i32);\n"
        "    return x;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 69);
    fixture_free(&fx);
}

TEST(test_comptime_type_alias_reflection_and_type_call) {
    ComptimeFixture fx;
    fixture_run(
        &fx,
        "type MyInt = i32;\n"
        "type Word = u16;\n"
        "fn Pair(comptime T: type) -> type {\n"
        "    return struct { a: T, b: T };\n"
        "}\n"
        "type IntPair = Pair(MyInt);\n"
        "fn main() -> i32 {\n"
        "    comptime {\n"
        "        comptime assert(MyInt == i32, \"alias identity\");\n"
        "        comptime assert(Word.size() == 2, \"word size\");\n"
        "        comptime assert(IntPair == Pair(i32), \"pair alias identity\");\n"
        "        comptime assert(IntPair.size() == 8, \"pair size\");\n"
        "    }\n"
        "    let p: IntPair = IntPair { a: 17, b: 25 };\n"
        "    return p.a + p.b;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    ASSERT_EQ_INT(compile_and_exec_mir(fx.mir, c_buf, sizeof(c_buf)), 42);
    fixture_free(&fx);
}

int main(void) {
    RUN_TEST(test_comptime_constant_folding_and_fn_calls);
    RUN_TEST(test_comptime_assert_pass_and_fail_with_exact_span);
    RUN_TEST(test_comptime_if_dead_branch_pruning);
    RUN_TEST(test_comptime_boundary_shared_ref_rodata_promotion);
    RUN_TEST(test_comptime_should_fail_escaping_mut_ref);
    RUN_TEST(test_comptime_should_fail_div_by_zero);
    RUN_TEST(test_comptime_type_identity_memoization_and_anon_struct);
    RUN_TEST(test_comptime_reflection_intrinsics);
    RUN_TEST(test_comptime_should_fail_unwrap_non_option_type);
    RUN_TEST(test_comptime_v02_bitwise_casts_const_static_and_codegen_exec);
    RUN_TEST(test_comptime_align_and_result_reflection);
    RUN_TEST(test_comptime_needs_drop_and_is_copy_reflection);
    RUN_TEST(test_comptime_should_fail_ok_err_type_on_non_result);
    RUN_TEST(test_comptime_enum_impl_reflection);
    RUN_TEST(test_comptime_config_target_host_defaults_and_errors);
    RUN_TEST(test_comptime_config_target_overrides_and_dead_branch_pruning);
    RUN_TEST(test_comptime_primitives_reflection_and_float_char_eval);
    RUN_TEST(test_comptime_type_alias_reflection_and_type_call);
    return TEST_REPORT("comptime");
}
