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
    ASSERT_STR_CONTAINS(c_buf, "int main(int argc, char **argv)");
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

TEST(test_codegen_argc_argv_and_nested_ptr_const_qualifiers) {
    CodegenFixture fx;
    fixture_compile_to_mir(
        &fx,
        "fn ptr_shapes(a: *const *const u8, b: *const *mut u8, c: *mut *const u8) -> *const u8 {\n"
        "    let _b = b;\n"
        "    let _c = c;\n"
        "    return unsafe { a.read() };\n"
        "}\n"
        "fn main(argc: i32, argv: *const *const u8) -> i32 {\n"
        "    let p: *const u8 = ptr_shapes(argv, (0 as usize) as *const *mut u8, (0 as usize) as *mut *const u8);\n"
        "    let _ = p;\n"
        "    return argc;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    ASSERT_STR_CONTAINS(
        c_buf,
        "static const uint8_t *ward_ptr_shapes("
        "const uint8_t *const *_1, uint8_t *const *_2, const uint8_t **_3);");
    ASSERT_STR_CONTAINS(
        c_buf,
        "static int32_t ward_main(int32_t _1, const uint8_t *const *_2);");
    ASSERT_STR_CONTAINS(c_buf, "int32_t ward_argc(void)");
    ASSERT_STR_CONTAINS(c_buf, "const uint8_t *const *ward_argv(void)");
    ASSERT_STR_CONTAINS(c_buf, "int main(int argc, char **argv)");
    ASSERT_STR_CONTAINS(
        c_buf,
        "return (int)ward_main((int32_t)argc, (const uint8_t *const *)argv);");

    /* Verify strict C11 compilation with -Wall -Wextra -Werror -Wpedantic */
    char dir_tmpl[] = "/tmp/ward_cg_argv_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/out_bin", dir);

    FILE *f = fopen(c_path, "w");
    ASSERT_NOT_NULL(f);
    fputs(c_buf, f);
    fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    if (cc_rc != 0) {
        fprintf(stderr, "cc failed:\n%s\nC source:\n%s\n", cc_err, c_buf);
    }
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 1);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_static_mut_scalars_arrays_structs_and_ptrs) {
    CodegenFixture fx;
    fixture_compile_to_mir(
        &fx,
        "struct State { count: i32 }\n"
        "static LIMIT: i32 = 10;\n"
        "static mut COUNTER: i32 = 0;\n"
        "static mut HEAP: [u8; 16] = [0; 16];\n"
        "static mut PTR: *mut u8 = (0 as usize) as *mut u8;\n"
        "static mut STATE: State = State { count: 2 };\n"
        "fn add_counter(n: i32) {\n"
        "    unsafe {\n"
        "        COUNTER = COUNTER + n;\n"
        "        STATE.count = STATE.count + n;\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    add_counter(10);\n"
        "    unsafe {\n"
        "        HEAP[3] = 20;\n"
        "        PTR = (&mut HEAP[3]) as *mut u8;\n"
        "        let v: i32 = (*PTR) as i32;\n"
        "        return COUNTER + STATE.count + v - LIMIT;\n"
        "    }\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    ASSERT_STR_CONTAINS(c_buf, "static const int32_t ward_static_LIMIT = 10;");
    ASSERT_STR_CONTAINS(c_buf, "static int32_t ward_static_COUNTER = 0;");
    ASSERT_STR_CONTAINS(c_buf, "static ward_arr_16_u8_t ward_static_HEAP = {0};");
    ASSERT_STR_CONTAINS(c_buf, "static uint8_t *ward_static_PTR = NULL;");
    ASSERT_STR_CONTAINS(
        c_buf, "static ward_struct_State ward_static_STATE = { .count = 2 };");

    char dir_tmpl[] = "/tmp/ward_cg_smut_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/out_bin", dir);

    FILE *f = fopen(c_path, "w");
    ASSERT_NOT_NULL(f);
    fputs(c_buf, f);
    fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    if (cc_rc != 0) {
        fprintf(stderr, "cc failed:\n%s\nC source:\n%s\n", cc_err, c_buf);
    }
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 32);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_fn_ptr_typedef_npo_and_static_hook_runtime) {
    CodegenFixture fx;
    fixture_compile_to_mir(
        &fx,
        "fn inc(x: i32) -> i32 { return x + 1; }\n"
        "fn mul2(x: i32) -> i32 { return x * 2; }\n"
        "static mut HOOK: fn(i32) -> i32 = inc;\n"
        "static mut OPT_HOOK: Option<fn(i32) -> i32> = None;\n"
        "fn apply(f: fn(i32) -> i32, x: i32) -> i32 { return f(x); }\n"
        "fn main() -> i32 {\n"
        "    unsafe {\n"
        "        let a: i32 = apply(HOOK, 10);\n"
        "        OPT_HOOK = Some(mul2);\n"
        "        let b: i32 = match OPT_HOOK {\n"
        "            Some(cb) => cb(a),\n"
        "            None => 0,\n"
        "        };\n"
        "        return b;\n"
        "    }\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    ASSERT_STR_CONTAINS(c_buf, "typedef int32_t (*ward_fn_");
    ASSERT_STR_CONTAINS(c_buf, "ward_static_HOOK = ward_inc;");
    ASSERT_STR_CONTAINS(c_buf, "ward_static_OPT_HOOK = NULL;");

    char dir_tmpl[] = "/tmp/ward_cg_fnptr_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/out_bin", dir);

    FILE *f = fopen(c_path, "w");
    ASSERT_NOT_NULL(f);
    fputs(c_buf, f);
    fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    if (cc_rc != 0) {
        fprintf(stderr, "cc failed:\n%s\nC source:\n%s\n", cc_err, c_buf);
    }
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 22);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_new_primitives_floats_chars_and_bytes_runtime) {
    CodegenFixture fx;
    fixture_compile_to_mir(
        &fx,
        "extern \"C\" struct Metrics {\n"
        "    delta: i8,\n"
        "    offset: i16,\n"
        "    code_unit: u16,\n"
        "    scale: f32,\n"
        "    total: f64,\n"
        "}\n"
        "static BASE: f64 = 1.5;\n"
        "fn main() -> i32 {\n"
        "    let m = Metrics {\n"
        "        delta: -4,\n"
        "        offset: -1000,\n"
        "        code_unit: 'A',\n"
        "        scale: 2.5,\n"
        "        total: BASE + 3.5,\n"
        "    };\n"
        "    let nl: u8 = b'\\n';\n"
        "    let scaled: f64 = (m.scale as f64) * 4.0 + m.total;\n"
        "    let res: i32 = (scaled as i32) + (m.delta as i32) + (nl as i32) +\n"
        "                   ((m.code_unit - 'A') as i32) +\n"
        "                   ((m.offset + 1000) as i32);\n"
        "    return res;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    ASSERT_STR_CONTAINS(c_buf, "int8_t delta;");
    ASSERT_STR_CONTAINS(c_buf, "int16_t offset;");
    ASSERT_STR_CONTAINS(c_buf, "uint16_t code_unit;");
    ASSERT_STR_CONTAINS(c_buf, "float scale;");
    ASSERT_STR_CONTAINS(c_buf, "double total;");

    char dir_tmpl[] = "/tmp/ward_cg_prim_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/out_bin", dir);

    FILE *f = fopen(c_path, "w");
    ASSERT_NOT_NULL(f);
    fputs(c_buf, f);
    fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    if (cc_rc != 0) {
        fprintf(stderr, "cc failed:\n%s\nC source:\n%s\n", cc_err, c_buf);
    }
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    /* scaled = 2.5*4.0 + 5.0 = 15.0; 15 + (-4) + 10 + 0 + 0 = 21 */
    ASSERT_EQ_INT(exit_code, 21);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_explicit_array_literals_and_static_lut_runtime) {
    CodegenFixture fx;
    fixture_compile_to_mir(
        &fx,
        "static HEX: [u8; 16] = [\n"
        "    b'0', b'1', b'2', b'3', b'4', b'5', b'6', b'7',\n"
        "    b'8', b'9', b'a', b'b', b'c', b'd', b'e', b'f',\n"
        "];\n"
        "const WEIGHTS: [i32; 3] = [2, 3, 5];\n"
        "fn main() -> i32 {\n"
        "    let vals: [i32; 3] = [4, 5, 6];\n"
        "    let empty: [i32; 0] = [];\n"
        "    let _s: &[i32] = &empty;\n"
        "    var acc: i32 = 0;\n"
        "    for i in 0..3 as usize {\n"
        "        acc = acc + vals[i] * WEIGHTS[i];\n"
        "    }\n"
        "    // acc = 8 + 15 + 30 = 53; HEX[10] = 'a' (97) -> 97 - 53 = 44\n"
        "    let h: i32 = HEX[10] as i32;\n"
        "    return h - acc;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    ASSERT_STR_CONTAINS(c_buf, "static const ward_arr_16_u8_t ward_static_HEX = { .data = {");
    ASSERT_STR_CONTAINS(c_buf, "(ward_arr_3_i32_t){ .data = { 4, 5, 6 } }");

    char dir_tmpl[] = "/tmp/ward_cg_arrlit_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/out_bin", dir);

    FILE *f = fopen(c_path, "w");
    ASSERT_NOT_NULL(f);
    fputs(c_buf, f);
    fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    if (cc_rc != 0) {
        fprintf(stderr, "cc failed:\n%s\nC source:\n%s\n", cc_err, c_buf);
    }
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 44);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
    fixture_free(&fx);
}

TEST(test_codegen_zst_dangling_deref_read_write_reborrow_and_slice) {
    CodegenFixture fx;
    fixture_compile_to_mir(
        &fx,
        "struct Empty {}\n"
        "fn reborrow<'a>(r: &'a Empty) -> &'a Empty {\n"
        "    return &*r;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let p: *mut Empty = (1 as usize) as *mut Empty;\n"
        "    let r: &mut Empty = unsafe { p as &mut Empty };\n"
        "    let _e: Empty = *r;\n"
        "    *r = Empty {};\n"
        "    let r2: &Empty = reborrow(&*r);\n"
        "    let addr: usize = (r2 as *const Empty) as usize;\n"
        "    if addr != 1 { return 1; }\n"
        "    let sl: &[Empty] = unsafe { p.as_slice(4 as usize) };\n"
        "    let _el: Empty = sl[2 as usize];\n"
        "    let r3: &Empty = &sl[3 as usize];\n"
        "    if ((r3 as *const Empty) as usize) != 1 { return 2; }\n"
        "    return 42;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    char dir_tmpl[] = "/tmp/ward_cg_zst_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/out.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/out_bin", dir);

    FILE *f = fopen(c_path, "w");
    ASSERT_NOT_NULL(f);
    fputs(c_buf, f);
    fclose(f);

    char cc_err[1024];
    int cc_rc =
        ward_cc_compile_c11(NULL, c_path, bin_path, cc_err, sizeof(cc_err));
    if (cc_rc != 0) {
        fprintf(stderr, "cc failed:\n%s\nC source:\n%s\n", cc_err, c_buf);
    }
    ASSERT_EQ_INT(cc_rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 42);

    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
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
    RUN_TEST(test_codegen_argc_argv_and_nested_ptr_const_qualifiers);
    RUN_TEST(test_codegen_static_mut_scalars_arrays_structs_and_ptrs);
    RUN_TEST(test_codegen_fn_ptr_typedef_npo_and_static_hook_runtime);
    RUN_TEST(test_codegen_new_primitives_floats_chars_and_bytes_runtime);
    RUN_TEST(test_codegen_explicit_array_literals_and_static_lut_runtime);
    RUN_TEST(test_codegen_zst_dangling_deref_read_write_reborrow_and_slice);
    return TEST_REPORT("codegen_c");
}
