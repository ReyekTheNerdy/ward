#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"
#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/borrowck.h"
#include "ward/codegen_c.h"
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

typedef struct DropFixture {
    Arena arena;
    Interner interner;
    SourceMap sm;
    DiagBag diags;
    SemaModule *sema;
    MirModule *mir;
} DropFixture;

static void fixture_run(DropFixture *fx, const char *src) {
    arena_init(&fx->arena, 0);
    interner_init(&fx->interner, &fx->arena, 64);
    source_map_init(&fx->sm, &fx->arena);
    diag_bag_init(&fx->diags, &fx->arena);

    FileId fid = source_map_add(&fx->sm, "drop.wd", src, strlen(src));
    Parser parser;
    parser_init(&parser, fid, &fx->sm, &fx->arena, &fx->interner, &fx->diags);
    AstModule *ast = parser_parse_module(&parser);
    fx->sema =
        sema_check_module(ast, &fx->arena, &fx->interner, &fx->diags);
    fx->mir = mir_lower_module(fx->sema, &fx->arena, &fx->interner);
    if (fx->mir != NULL) {
        mir_drop_elaborate(fx->mir, &fx->interner);
    }
}

static void fixture_free(DropFixture *fx) {
    arena_free_all(&fx->arena);
}

TEST(test_drop_reverse_order_and_move_semantics_mir_and_c) {
    DropFixture fx;
    fixture_run(&fx,
                "extern \"C\" fn puts(s: *const u8) -> i32;\n"
                "struct Res { id: i32 }\n"
                "impl Res {\n"
                "    fn drop(self: &mut Self) {\n"
                "        unsafe { puts(\"drop\"); }\n"
                "    }\n"
                "}\n"
                "fn consume(r: Res) {}\n"
                "fn main() -> i32 {\n"
                "    let a = Res { id: 1 };\n"
                "    let b = Res { id: 2 };\n"
                "    let c = Res { id: 3 };\n"
                "    consume(c);\n"
                "    return 0;\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);
    ASSERT_TRUE(sema_type_needs_drop(fx.sema, fx.sema->structs[0].type_id));
    ASSERT_FALSE(sema_type_is_copy(fx.sema, fx.sema->structs[0].type_id));

    char mir_buf[8192];
    mir_dump_module(fx.mir, mir_buf, sizeof(mir_buf));
    /* Explicit move on owned type `c` */
    ASSERT_STR_CONTAINS(mir_buf, "consume(move _3)");
    /* `consume` drops its owned parameter `_1` */
    const char *consume_mir = strstr(mir_buf, "fn consume(");
    const char *main_mir = strstr(mir_buf, "fn main()");
    ASSERT_NOT_NULL(consume_mir);
    ASSERT_NOT_NULL(main_mir);
    ASSERT_NOT_NULL(strstr(consume_mir, "drop(_1)"));
    /* In `main`: reverse order drop: _2 before _1, and _3 NOT dropped because moved! */
    const char *drop2 = strstr(main_mir, "drop(_2)");
    const char *drop1 = strstr(main_mir, "drop(_1)");
    ASSERT_NOT_NULL(drop2);
    ASSERT_NOT_NULL(drop1);
    ASSERT_TRUE(drop2 < drop1);
    ASSERT_NULL(strstr(main_mir, "drop(_3)"));

    char c_buf[8192];
    codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "ward_Res__drop(&_2);");
    ASSERT_STR_CONTAINS(c_buf, "ward_Res__drop(&_1);");

    fixture_free(&fx);
}

TEST(test_drop_conditional_move_emits_drop_flag_golden) {
    DropFixture fx;
    fixture_run(&fx,
                "struct Res { id: i32 }\n"
                "impl Res {\n"
                "    fn drop(self: &mut Self) {}\n"
                "}\n"
                "fn consume(r: Res) {}\n"
                "fn maybe_consume(cond: bool) {\n"
                "    let x = Res { id: 1 };\n"
                "    if cond {\n"
                "        consume(x);\n"
                "    }\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char mir_buf[8192];
    mir_dump_module(fx.mir, mir_buf, sizeof(mir_buf));
    /* Hidden drop flag `_drop_x` must be created and checked before drop(_2). */
    ASSERT_STR_CONTAINS(mir_buf, "// _drop_x");
    ASSERT_STR_CONTAINS(mir_buf, "= const true;");
    ASSERT_STR_CONTAINS(mir_buf, "= const false;");
    ASSERT_STR_CONTAINS(mir_buf, "drop(_2)");

    char c_buf[8192];
    codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "ward_Res__drop(&_2);");

    fixture_free(&fx);
}

TEST(test_drop_early_try_return_and_option_result_payloads) {
    DropFixture fx;
    fixture_run(&fx,
                "struct Res { id: i32 }\n"
                "impl Res {\n"
                "    fn drop(self: &mut Self) {}\n"
                "}\n"
                "fn fail_step() -> Result<(), i32> { return Err(9); }\n"
                "fn run_try() -> Result<(), i32> {\n"
                "    let first = Res { id: 1 };\n"
                "    let second = Res { id: 2 };\n"
                "    fail_step()?;\n"
                "    let third = Res { id: 3 };\n"
                "    return Ok(());\n"
                "}\n"
                "fn drop_opt(flag: bool) {\n"
                "    let o: Option<Res> = if_helper(flag);\n"
                "}\n"
                "fn if_helper(flag: bool) -> Option<Res> {\n"
                "    if flag { return Some(Res { id: 7 }); }\n"
                "    return None;\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char mir_buf[16384];
    mir_dump_module(fx.mir, mir_buf, sizeof(mir_buf));
    /* `run_try` drops `_2` then `_1` on `?` error path AND drops `_3, _2, _1` on Ok path */
    ASSERT_STR_CONTAINS(mir_buf, "drop(_2)");
    ASSERT_STR_CONTAINS(mir_buf, "drop(_1)");
    ASSERT_STR_CONTAINS(mir_buf, "drop(_3)");
    /* `drop_opt` switches on Option discriminant before dropping payload */
    ASSERT_STR_CONTAINS(mir_buf, "discriminant(copy _2)");
    ASSERT_STR_CONTAINS(mir_buf, "drop((_2 as v1).0)");

    fixture_free(&fx);
}

TEST(test_drop_result_payloads_and_nested_struct_fields) {
    DropFixture fx;
    fixture_run(&fx,
                "struct Inner { id: i32 }\n"
                "impl Inner {\n"
                "    fn drop(self: &mut Self) {}\n"
                "}\n"
                "struct Outer { a: Inner, b: Inner }\n"
                "impl Outer {\n"
                "    fn drop(self: &mut Self) {}\n"
                "}\n"
                "fn make_res(ok: bool) -> Result<Inner, Inner> {\n"
                "    if ok { return Ok(Inner { id: 1 }); }\n"
                "    return Err(Inner { id: 2 });\n"
                "}\n"
                "fn test_all(ok: bool) {\n"
                "    let o = Outer { a: Inner { id: 1 }, b: Inner { id: 2 } };\n"
                "    let r: Result<Inner, Inner> = make_res(ok);\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char mir_buf[16384];
    mir_dump_module(fx.mir, mir_buf, sizeof(mir_buf));
    const char *fn_mir = strstr(mir_buf, "fn test_all(");
    ASSERT_NOT_NULL(fn_mir);
    /* Result<Inner, Inner> drops active Ok or Err variant via discriminant */
    ASSERT_STR_CONTAINS(fn_mir, "drop((_3 as v0).0)");
    ASSERT_STR_CONTAINS(fn_mir, "drop((_3 as v1).0)");
    /* Outer drops Self first, then field a, then field b */
    const char *d_outer = strstr(fn_mir, "drop(_2)");
    const char *d_a = strstr(fn_mir, "drop(_2.a)");
    const char *d_b = strstr(fn_mir, "drop(_2.b)");
    ASSERT_NOT_NULL(d_outer);
    ASSERT_NOT_NULL(d_a);
    ASSERT_NOT_NULL(d_b);
    ASSERT_TRUE(d_outer < d_a);
    ASSERT_TRUE(d_a < d_b);

    fixture_free(&fx);
}

TEST(test_drop_should_fail_invalid_drop_signatures) {
    /* Wrong parameter type: `&Self` instead of `&mut Self` */
    DropFixture fx1;
    fixture_run(&fx1,
                "struct Bad { x: i32 }\n"
                "impl Bad {\n"
                "    fn drop(self: &Self) {}\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx1.diags));
    fixture_free(&fx1);

    /* Wrong return type: `-> i32` instead of `-> ()` */
    DropFixture fx2;
    fixture_run(&fx2,
                "struct Bad2 { x: i32 }\n"
                "impl Bad2 {\n"
                "    fn drop(self: &mut Self) -> i32 { return 0; }\n"
                "}\n");
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    fixture_free(&fx2);
}

TEST(test_drop_loop_break_and_continue_cleanup_golden) {
    DropFixture fx;
    fixture_run(
        &fx,
        "struct Res { id: i32 }\n"
        "impl Res {\n"
        "    fn drop(self: &mut Self) {}\n"
        "}\n"
        "fn loop_drops() -> i32 {\n"
        "    let outer = Res { id: 99 };\n"
        "    for i in 0..5 {\n"
        "        let r1 = Res { id: i };\n"
        "        if i == 1 {\n"
        "            let r2 = Res { id: 100 };\n"
        "            continue;\n"
        "        }\n"
        "        if i == 3 {\n"
        "            let r3 = Res { id: 200 };\n"
        "            break;\n"
        "        }\n"
        "    }\n"
        "    return 0;\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char mir_buf[16384];
    mir_dump_module(fx.mir, mir_buf, sizeof(mir_buf));
    const char *fn_mir = strstr(mir_buf, "fn loop_drops()");
    ASSERT_NOT_NULL(fn_mir);
    /* outer (_1), i (_2), r1 (_3), r2 (_4), r3 (_5) */
    /* r2 (_4) and r1 (_3) must be dropped on continue; r3 (_5) and r1 (_3) on break; outer (_1) at return */
    ASSERT_STR_CONTAINS(fn_mir, "drop(_4)");
    ASSERT_STR_CONTAINS(fn_mir, "drop(_5)");
    ASSERT_STR_CONTAINS(fn_mir, "drop(_3)");
    ASSERT_STR_CONTAINS(fn_mir, "drop(_1)");
    ASSERT_STR_CONTAINS(fn_mir, "StorageDead(_4)");
    ASSERT_STR_CONTAINS(fn_mir, "StorageDead(_5)");
    ASSERT_STR_CONTAINS(fn_mir, "StorageDead(_3)");
    ASSERT_STR_CONTAINS(fn_mir, "StorageDead(_2)");

    fixture_free(&fx);
}

static void fixture_run_with_borrowck(DropFixture *fx, const char *src) {
    arena_init(&fx->arena, 0);
    interner_init(&fx->interner, &fx->arena, 64);
    source_map_init(&fx->sm, &fx->arena);
    diag_bag_init(&fx->diags, &fx->arena);

    FileId fid = source_map_add(&fx->sm, "drop.wd", src, strlen(src));
    Parser parser;
    parser_init(&parser, fid, &fx->sm, &fx->arena, &fx->interner, &fx->diags);
    AstModule *ast = parser_parse_module(&parser);
    fx->sema =
        sema_check_module(ast, &fx->arena, &fx->interner, &fx->diags);
    fx->mir = mir_lower_module(fx->sema, &fx->arena, &fx->interner);
    if (fx->mir != NULL && !diag_has_errors(&fx->diags)) {
        (void)borrowck_check_module(fx->mir, &fx->diags);
        if (!diag_has_errors(&fx->diags)) {
            mir_drop_elaborate(fx->mir, &fx->interner);
        }
    }
}

TEST(test_ptr_read_write_drop_in_place_and_conditional_move) {
    DropFixture fx;
    fixture_run_with_borrowck(
        &fx,
        "struct Res { id: i32 }\n"
        "impl Res {\n"
        "    fn drop(self: &mut Self) {}\n"
        "}\n"
        "fn drop_slot(p: *mut Res) {\n"
        "    unsafe { p.drop_in_place(); }\n"
        "}\n"
        "fn drop_opt_slot(p: *mut Option<Res>) {\n"
        "    unsafe { p.drop_in_place(); }\n"
        "}\n"
        "fn drop_copy_slot(p: *mut i32) {\n"
        "    unsafe { p.drop_in_place(); }\n"
        "}\n"
        "fn cond_write(p: *mut Res, flag: bool) {\n"
        "    let r = Res { id: 7 };\n"
        "    if flag {\n"
        "        unsafe { p.write(r); }\n"
        "    }\n"
        "}\n"
        "fn read_slot(p: *const Res) -> Res {\n"
        "    return unsafe { p.read() };\n"
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char mir_buf[16384];
    mir_dump_module(fx.mir, mir_buf, sizeof(mir_buf));

    /* drop_slot has no droppable locals, yet must elaborate drop_in_place */
    const char *drop_slot_mir = strstr(mir_buf, "fn drop_slot(");
    ASSERT_NOT_NULL(drop_slot_mir);
    ASSERT_STR_CONTAINS(drop_slot_mir, "drop((*_1))");

    /* cond_write must emit a drop flag for conditionally moved `r` */
    const char *cond_mir = strstr(mir_buf, "fn cond_write(");
    ASSERT_NOT_NULL(cond_mir);
    ASSERT_STR_CONTAINS(cond_mir, "_drop_r");
    ASSERT_STR_CONTAINS(cond_mir, "ptr_write(");

    /* read_slot must emit ptr_read without borrowck E0402 */
    const char *read_mir = strstr(mir_buf, "fn read_slot(");
    ASSERT_NOT_NULL(read_mir);
    ASSERT_STR_CONTAINS(read_mir, "ptr_read(");

    /* Verify C11 codegen contains ward_Res__drop(&(*_1)) */
    char c_buf[16384];
    codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_STR_CONTAINS(c_buf, "ward_Res__drop(&(*_1))");

    fixture_free(&fx);
}

TEST(test_ptr_read_write_drop_in_place_safety_errors) {
    /* 1. Calling read/write/drop_in_place outside unsafe -> E0304 */
    {
        DropFixture fx;
        fixture_run(&fx, "fn f(p: *const i32) -> i32 { return p.read(); }\n");
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0304");
        fixture_free(&fx);
    }
    {
        DropFixture fx;
        fixture_run(&fx, "fn f(p: *mut i32) { p.write(1); }\n");
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0304");
        fixture_free(&fx);
    }
    {
        DropFixture fx;
        fixture_run(&fx, "fn f(p: *mut i32) { p.drop_in_place(); }\n");
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0304");
        fixture_free(&fx);
    }

    /* 2. Calling write or drop_in_place on *const T -> E0305 */
    {
        DropFixture fx;
        fixture_run(&fx, "fn f(p: *const i32) { unsafe { p.write(1); } }\n");
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0305");
        fixture_free(&fx);
    }
    {
        DropFixture fx;
        fixture_run(&fx, "fn f(p: *const i32) { unsafe { p.drop_in_place(); } }\n");
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0305");
        fixture_free(&fx);
    }

    /* 3. Use-after-move after ptr.write(r) on non-Copy type -> E0402 */
    {
        DropFixture fx;
        fixture_run_with_borrowck(&fx,
                                  "struct Res { id: i32 }\n"
                                  "impl Res { fn drop(self: &mut Self) {} }\n"
                                  "fn f(p: *mut Res) -> i32 {\n"
                                  "    let r = Res { id: 1 };\n"
                                  "    unsafe { p.write(r); }\n"
                                  "    return r.id;\n"
                                  "}\n");
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0402");
        fixture_free(&fx);
    }

    /* 4. Moving a borrowed value into ptr.write(r) -> E0404 */
    {
        DropFixture fx;
        fixture_run_with_borrowck(&fx,
                                  "struct Res { id: i32 }\n"
                                  "impl Res { fn drop(self: &mut Self) {} }\n"
                                  "fn f(p: *mut Res) -> i32 {\n"
                                  "    let r = Res { id: 1 };\n"
                                  "    let b = &r;\n"
                                  "    unsafe { p.write(r); }\n"
                                  "    return b.id;\n"
                                  "}\n");
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0404");
        fixture_free(&fx);
    }
}

int main(void) {
    RUN_TEST(test_drop_reverse_order_and_move_semantics_mir_and_c);
    RUN_TEST(test_drop_conditional_move_emits_drop_flag_golden);
    RUN_TEST(test_drop_early_try_return_and_option_result_payloads);
    RUN_TEST(test_drop_result_payloads_and_nested_struct_fields);
    RUN_TEST(test_drop_should_fail_invalid_drop_signatures);
    RUN_TEST(test_drop_loop_break_and_continue_cleanup_golden);
    RUN_TEST(test_ptr_read_write_drop_in_place_and_conditional_move);
    RUN_TEST(test_ptr_read_write_drop_in_place_safety_errors);
    return TEST_REPORT("mir_drop");
}
