#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"
#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/codegen_c.h"
#include "ward/diag.h"
#include "ward/driver.h"
#include "ward/intern.h"
#include "ward/mir.h"
#include "ward/parser.h"
#include "ward/sema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct CodegenFixture {
    Arena arena;
    Interner interner;
    SourceMap sm;
    DiagBag diags;
    MirModule *mir;
} CodegenFixture;

static void fixture_compile_to_mir(CodegenFixture *fx, const char *src) {
    arena_init(&fx->arena, 0);
    interner_init(&fx->interner, &fx->arena, 64);
    source_map_init(&fx->sm, &fx->arena);
    diag_bag_init(&fx->diags, &fx->arena);

    FileId fid = source_map_add(&fx->sm, "test.wd", src, strlen(src));
    Parser parser;
    parser_init(&parser, fid, &fx->sm, &fx->arena, &fx->interner, &fx->diags);
    AstModule *ast = parser_parse_module(&parser);
    SemaModule *sema =
        sema_check_module(ast, &fx->arena, &fx->interner, &fx->diags);
    fx->mir = mir_lower_module(sema, &fx->arena, &fx->interner);
}

static void fixture_free(CodegenFixture *fx) {
    arena_free_all(&fx->arena);
}

TEST(test_codegen_mangling_extern_and_cfg_labels) {
    CodegenFixture fx;
    fixture_compile_to_mir(&fx,
                           "extern \"C\" fn puts(s: *const u8) -> i32;\n"
                           "fn helper(x: i32) -> i32 { x + 1 }\n"
                           "fn main() -> i32 {\n"
                           "    unsafe { puts(\"hi\"); }\n"
                           "    return helper(41);\n"
                           "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[4096];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);
    ASSERT_EQ_SIZE(n, strlen(c_buf));

    /* Extern prototype is unmangled and guarded against GCC/Clang builtin mismatch */
    ASSERT_STR_CONTAINS(
        c_buf,
        "#if defined(__clang__)\n"
        "#pragma clang diagnostic push\n"
        "#pragma clang diagnostic ignored \"-Wincompatible-library-redeclaration\"\n"
        "#elif defined(__GNUC__)\n"
        "#pragma GCC diagnostic push\n"
        "#pragma GCC diagnostic ignored \"-Wbuiltin-declaration-mismatch\"\n"
        "#endif\n"
        "extern int32_t puts(const uint8_t *_1);\n"
        "#if defined(__clang__)\n"
        "#pragma clang diagnostic pop\n"
        "#elif defined(__GNUC__)\n"
        "#pragma GCC diagnostic pop\n"
        "#endif\n");
    ASSERT_STR_CONTAINS(c_buf, "static int32_t ward_helper(int32_t _1);");
    ASSERT_STR_CONTAINS(c_buf, "static int32_t ward_main(void);");
    ASSERT_STR_CONTAINS(c_buf, "bb0:");
    ASSERT_STR_CONTAINS(c_buf, "goto bb1;");
    ASSERT_STR_CONTAINS(c_buf, "int main(void)");
    ASSERT_STR_CONTAINS(c_buf, "return (int)ward_main();");

    fixture_free(&fx);
}

TEST(test_codegen_compiles_and_executes_while_sum) {
    CodegenFixture fx;
    fixture_compile_to_mir(&fx,
                           "fn main() -> i32 {\n"
                           "    var i: i32 = 0;\n"
                           "    var sum: i32 = 0;\n"
                           "    while i < 10 {\n"
                           "        sum = sum + i;\n"
                           "        i = i + 1;\n"
                           "    }\n"
                           "    return sum;\n"
                           "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[4096];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    char dir_tmpl[] = "/tmp/ward_cg_test_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/prog", dir);

    FILE *f = fopen(c_path, "wb");
    ASSERT_NOT_NULL(f);
    fwrite(c_buf, 1, n, f);
    fclose(f);

    char cc_err[512];
    int cc_rc = ward_cc_compile_c11(NULL, c_path, bin_path, cc_err,
                                    sizeof(cc_err));
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 45);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_unit_main_short_circuit_and_forward_call) {
    CodegenFixture fx;
    fixture_compile_to_mir(&fx,
                           "fn main() -> i32 {\n"
                           "    let ok: bool = false && div_zero();\n"
                           "    let yes: bool = true || div_zero();\n"
                           "    noop();\n"
                           "    if !ok && yes {\n"
                           "        return add(20, 22);\n"
                           "    }\n"
                           "    return 1;\n"
                           "}\n"
                           "fn div_zero() -> bool {\n"
                           "    let z: i32 = 1 / 0;\n"
                           "    return z == 0;\n"
                           "}\n"
                           "fn noop() {\n"
                           "    let u: () = ();\n"
                           "    let eq: bool = u == ();\n"
                           "    if eq { return; }\n"
                           "}\n"
                           "fn add(a: i32, b: i32) -> i32 { a + b }\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[8192];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    char dir_tmpl[] = "/tmp/ward_cg_sc_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/prog", dir);

    FILE *f = fopen(c_path, "wb");
    ASSERT_NOT_NULL(f);
    fwrite(c_buf, 1, n, f);
    fclose(f);

    char cc_err[512];
    int cc_rc = ward_cc_compile_c11(NULL, c_path, bin_path, cc_err,
                                    sizeof(cc_err));
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 42);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_extern_struct_zst_omission_and_enums_golden) {
    CodegenFixture fx;
    fixture_compile_to_mir(&fx,
                           "extern \"C\" struct CPoint {\n"
                           "    x: i32,\n"
                           "    y: i32,\n"
                           "}\n"
                           "struct Empty {}\n"
                           "struct Tagged {\n"
                           "    marker: (),\n"
                           "    empty: Empty,\n"
                           "    val: i32,\n"
                           "}\n"
                           "enum Shape {\n"
                           "    None,\n"
                           "    Circle(i32),\n"
                           "    UnitWrap(()),\n"
                           "}\n"
                           "fn main() -> i32 { return 0; }\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[8192];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    /* Unmangled extern "C" struct layout */
    ASSERT_STR_CONTAINS(c_buf,
                        "typedef struct CPoint {\n"
                        "    int32_t x;\n"
                        "    int32_t y;\n"
                        "} CPoint;");

    /* Empty native struct gets a 1-byte _zst dummy (legal ISO C11) */
    ASSERT_STR_CONTAINS(c_buf,
                        "typedef struct ward_struct_Empty {\n"
                        "    uint8_t _zst;\n"
                        "} ward_struct_Empty;");

    /* ZST fields (`marker: ()`, `empty: Empty`) are omitted from native struct */
    ASSERT_STR_CONTAINS(c_buf,
                        "typedef struct ward_struct_Tagged {\n"
                        "    int32_t val;\n"
                        "} ward_struct_Tagged;");

    /* Tagged enum omits ZST-only variants from the payload union */
    ASSERT_STR_CONTAINS(c_buf, "typedef struct ward_enum_Shape {");
    ASSERT_STR_CONTAINS(c_buf, "uint32_t tag;");
    ASSERT_STR_CONTAINS(c_buf, "struct { int32_t _0; } v1;");

    fixture_free(&fx);
}

TEST(test_codegen_structs_refs_and_enum_runtime) {
    CodegenFixture fx;
    fixture_compile_to_mir(&fx,
                           "struct Empty {}\n"
                           "struct Pair { a: i32, z: (), b: i32 }\n"
                           "extern \"C\" struct CBox { v: i32 }\n"
                           "enum Color { Red, Green, Blue }\n"
                           "fn inc_a(p: &mut Pair, delta: &i32) {\n"
                           "    p.a = p.a + *delta;\n"
                           "}\n"
                           "fn sum_pair(p: &Pair) -> i32 {\n"
                           "    return p.a + p.b;\n"
                           "}\n"
                           "fn main() -> i32 {\n"
                           "    var p = Pair { b: 20, z: (), a: 15 };\n"
                           "    let d: i32 = 7;\n"
                           "    inc_a(&mut p, &d);\n"
                           "    var cb = CBox { v: 10 };\n"
                           "    let c = Color::Green;\n"
                           "    if c == Color::Green {\n"
                           "        cb.v = sum_pair(&p);\n"
                           "    }\n"
                           "    return cb.v;\n"
                           "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[8192];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    char dir_tmpl[] = "/tmp/ward_cg_m2s1_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/prog", dir);

    FILE *f = fopen(c_path, "wb");
    ASSERT_NOT_NULL(f);
    fwrite(c_buf, 1, n, f);
    fclose(f);

    char cc_err[512];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 42);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_option_npo_and_zst_result_golden_and_static_assert) {
    CodegenFixture fx;
    fixture_compile_to_mir(
        &fx,
        "extern \"C\" fn getenv(name: *const u8) -> Option<&u8>;\n"
        "fn opt_ref(x: &i32, take: bool) -> Option<&i32> {\n"
        "    if take { return Some(x); }\n"
        "    return None;\n"
        "}\n"
        "fn opt_mut_ref(x: &mut i32) -> Option<&mut i32> {\n"
        "    return Some(x);\n"
        "}\n"
        "fn opt_i32(x: i32) -> Option<i32> { return Some(x); }\n"
        "fn opt_unit(flag: bool) -> Option<()> {\n"
        "    if flag { return Some(()); }\n"
        "    return None;\n"
        "}\n"
        "fn res_zst_ok(fail: bool) -> Result<(), i32> {\n"
        "    if fail { return Err(9); }\n"
        "    return Ok(());\n"
        "}\n"
        "fn res_both(fail: bool) -> Result<i32, u8> {\n"
        "    if fail { return Err(5); }\n"
        "    return Ok(42);\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var v: i32 = 42;\n"
        "    let p1: Option<&i32> = opt_ref(&v, true);\n"
        "    let p2: Option<&i32> = opt_ref(&v, false);\n"
        "    let p3: Option<&mut i32> = opt_mut_ref(&mut v);\n"
        "    let o1: Option<i32> = opt_i32(1);\n"
        "    let o2: Option<()> = opt_unit(true);\n"
        "    let r1: Result<(), i32> = res_zst_ok(false);\n"
        "    let r2: Result<i32, u8> = res_both(false);\n"
        "    let _a = o1;\n"
        "    let _b = o2;\n"
        "    let _c = r1;\n"
        "    let _d = r2;\n"
        "    let _e = p3;\n"
        "    if p1 != None && p2 == None {\n"
        "        return 42;\n"
        "    }\n"
        "    return 1;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    /* NPO: Option<&u8>, Option<&i32>, Option<&mut i32> lower directly to raw C pointers + NULL */
    ASSERT_STR_CONTAINS(c_buf, "extern const uint8_t *getenv(const uint8_t *_1);");
    ASSERT_STR_CONTAINS(c_buf, "static const int32_t *ward_opt_ref(const int32_t *_1, bool _2);");
    ASSERT_STR_CONTAINS(c_buf, "static int32_t *ward_opt_mut_ref(int32_t *_1);");
    ASSERT_STR_CONTAINS(c_buf, "NULL");
    ASSERT_STR_CONTAINS(c_buf, "== NULL");
    ASSERT_STR_CONTAINS(c_buf, "!= NULL");

    /* ZST-elided Option<()> has only `bool is_some;` */
    ASSERT_STR_CONTAINS(c_buf,
                        "typedef struct ward_opt_unit_t {\n"
                        "    bool is_some;\n"
                        "} ward_opt_unit_t;");

    /* General Option<i32> has `bool is_some; int32_t value;` */
    ASSERT_STR_CONTAINS(c_buf,
                        "typedef struct ward_opt_i32_t {\n"
                        "    bool is_some;\n"
                        "    int32_t value;\n"
                        "} ward_opt_i32_t;");

    /* ZST-elided Result<(), i32> has NO void union member */
    ASSERT_STR_CONTAINS(c_buf,
                        "typedef struct ward_res_unit_i32_t {\n"
                        "    uint8_t tag;\n"
                        "    int32_t err;\n"
                        "} ward_res_unit_i32_t;");

    /* General Result<i32, u8> uses a tagged union */
    ASSERT_STR_CONTAINS(c_buf,
                        "typedef struct ward_res_i32_u8_t {\n"
                        "    uint8_t tag;\n"
                        "    union {\n"
                        "        int32_t ok;\n"
                        "        uint8_t err;\n"
                        "    } data;\n"
                        "} ward_res_i32_u8_t;");

    /* Compile generated C11 with an appended C11 _Static_assert verifying NPO size == sizeof(void*) */
    char dir_tmpl[] = "/tmp/ward_cg_npo_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/npo.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/npo_bin", dir);

    FILE *f = fopen(c_path, "wb");
    ASSERT_NOT_NULL(f);
    fwrite(c_buf, 1, n, f);
    fputs("\n_Static_assert(sizeof(ward_opt_ref(NULL, false)) == sizeof(void *), "
          "\"NPO failed for Option<&i32>\");\n"
          "_Static_assert(sizeof(ward_opt_mut_ref(NULL)) == sizeof(void *), "
          "\"NPO failed for Option<&mut i32>\");\n",
          f);
    fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 42);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_match_if_let_and_try_runtime) {
    CodegenFixture fx;
    fixture_compile_to_mir(
        &fx,
        "enum Shape { Empty, Circle(i32), Rect(i32, i32) }\n"
        "fn shape_val(s: Shape) -> i32 {\n"
        "    return match s {\n"
        "        Shape::Empty => 0,\n"
        "        Shape::Circle(r) => r * 2,\n"
        "        Shape::Rect(w, h) => w * h,\n"
        "    };\n"
        "}\n"
        "fn deref_opt(o: Option<&i32>) -> Option<i32> {\n"
        "    let r: &i32 = o?;\n"
        "    return Some(*r + 1);\n"
        "}\n"
        "fn step_unit(fail: bool) -> Result<(), i32> {\n"
        "    if fail { return Err(7); }\n"
        "    return Ok(());\n"
        "}\n"
        "fn run_pipeline(fail: bool) -> Result<i32, i32> {\n"
        "    step_unit(fail)?;\n"
        "    return Ok(10);\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var total: i32 = shape_val(Shape::Rect(4, 5));\n" /* 20 */
        "    let ten: i32 = 10;\n"
        "    if let Some(v) = deref_opt(Some(&ten)) {\n"       /* +11 = 31 */
        "        total = total + v;\n"
        "    }\n"
        "    let none_ref: Option<&i32> = None;\n"
        "    if let Some(v) = deref_opt(none_ref) {\n"
        "        total = total + v;\n"
        "    } else {\n"
        "        total = total + 1;\n"                          /* +1 = 32 */
        "    }\n"
        "    let ok_part: i32 = match run_pipeline(false) {\n"  /* +10 = 42 */
        "        Ok(n) => n,\n"
        "        Err(e) => e,\n"
        "    };\n"
        "    let err_part: i32 = match run_pipeline(true) {\n"  /* 7 */
        "        Ok(n) => n,\n"
        "        Err(e) => e,\n"
        "    };\n"
        "    if err_part == 7 {\n"
        "        return total + ok_part;\n"                     /* 42 */
        "    }\n"
        "    return 1;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    char dir_tmpl[] = "/tmp/ward_cg_m2s3_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/m2s3.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/m2s3_bin", dir);

    FILE *f = fopen(c_path, "wb");
    ASSERT_NOT_NULL(f);
    fwrite(c_buf, 1, n, f);
    fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 42);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_v02_slice_fat_pointers_and_bounds_checks_golden) {
    CodegenFixture fx;
    fixture_compile_to_mir(
        &fx,
        "fn use_slices(s: &[i32], ms: &mut [i32], opt: Option<&str>) -> usize {\n"
        "    ms[0] = s[0];\n"
        "    let sub: &[i32] = s[0..1];\n"
        "    let _ = opt;\n"
        "    return sub.len();\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var a: [i32; 2] = [7; 2];\n"
        "    var b: [i32; 2] = [0; 2];\n"
        "    let _n = use_slices(&a, &mut b, Some(\"ok\"));\n"
        "    return b[0];\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    ASSERT_STR_CONTAINS(c_buf,
                        "typedef struct ward_slice_i32_ref_t {\n"
                        "    const int32_t *ptr;\n"
                        "    size_t len;\n"
                        "} ward_slice_i32_ref_t;");
    ASSERT_STR_CONTAINS(c_buf,
                        "typedef struct ward_slice_i32_mut_t {\n"
                        "    int32_t *ptr;\n"
                        "    size_t len;\n"
                        "} ward_slice_i32_mut_t;");
    /* Option<&str> is non-NPO (tagged struct holding ward_slice_u8_ref_t) */
    ASSERT_STR_CONTAINS(c_buf, "ward_opt_ref_slice_u8_t");
    ASSERT_STR_CONTAINS(c_buf, "ward_bounds_check(");
    ASSERT_STR_CONTAINS(c_buf, "ward_slice_check(");

    fixture_free(&fx);
}

int main(void) {
    RUN_TEST(test_codegen_mangling_extern_and_cfg_labels);
    RUN_TEST(test_codegen_compiles_and_executes_while_sum);
    RUN_TEST(test_codegen_unit_main_short_circuit_and_forward_call);
    RUN_TEST(test_codegen_extern_struct_zst_omission_and_enums_golden);
    RUN_TEST(test_codegen_structs_refs_and_enum_runtime);
    RUN_TEST(test_codegen_option_npo_and_zst_result_golden_and_static_assert);
    RUN_TEST(test_codegen_match_if_let_and_try_runtime);
    RUN_TEST(test_codegen_v02_slice_fat_pointers_and_bounds_checks_golden);
    return TEST_REPORT("codegen_c");
}
