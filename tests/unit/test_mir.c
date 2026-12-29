#include "test_harness.h"
#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/diag.h"
#include "ward/intern.h"
#include "ward/mir.h"
#include "ward/mir_drop.h"
#include "ward/parser.h"
#include "ward/sema.h"

#include <string.h>

typedef struct MirFixture {
    Arena arena;
    Interner interner;
    SourceMap sm;
    DiagBag diags;
    AstModule *ast;
    SemaModule *sema;
    MirModule *mir;
} MirFixture;

static void fixture_run(MirFixture *fx, const char *src) {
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
    fx->mir = mir_lower_module(fx->sema, &fx->arena, &fx->interner);
}

static void fixture_free(MirFixture *fx) {
    arena_free_all(&fx->arena);
}

TEST(test_mir_if_else_golden) {
    MirFixture fx;
    fixture_run(&fx,
                "fn choose(x: i32) -> i32 {\n"
                "    var r: i32 = 0;\n"
                "    if x > 0 {\n"
                "        r = 10;\n"
                "    } else {\n"
                "        r = 20;\n"
                "    }\n"
                "    return r;\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);
    ASSERT_EQ_SIZE(fx.mir->fn_count, 1);

    char buf[2048];
    size_t n = mir_dump_module(fx.mir, buf, sizeof(buf));
    ASSERT_EQ_SIZE(n, strlen(buf));

    const char *expected =
        "fn choose(_1: i32) -> i32 {\n"
        "    let mut _0: i32;\n"
        "    let _1: i32; // x\n"
        "    let mut _2: i32; // r\n"
        "    let mut _3: bool;\n"
        "\n"
        "    bb0: {\n"
        "        StorageLive(_2);\n"
        "        _2 = const 0;\n"
        "        _3 = Gt(copy _1, const 0);\n"
        "        switchInt(copy _3) -> [1: bb1, otherwise: bb2];\n"
        "    }\n"
        "\n"
        "    bb1: {\n"
        "        _2 = const 10;\n"
        "        goto -> bb3;\n"
        "    }\n"
        "\n"
        "    bb2: {\n"
        "        _2 = const 20;\n"
        "        goto -> bb3;\n"
        "    }\n"
        "\n"
        "    bb3: {\n"
        "        _0 = copy _2;\n"
        "        StorageDead(_2);\n"
        "        return;\n"
        "    }\n"
        "}\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_mir_while_loop_golden) {
    MirFixture fx;
    fixture_run(&fx,
                "fn sum_loop() -> i32 {\n"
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

    char buf[2048];
    size_t n = mir_dump_module(fx.mir, buf, sizeof(buf));
    ASSERT_EQ_SIZE(n, strlen(buf));

    const char *expected =
        "fn sum_loop() -> i32 {\n"
        "    let mut _0: i32;\n"
        "    let mut _1: i32; // i\n"
        "    let mut _2: i32; // sum\n"
        "    let mut _3: bool;\n"
        "    let mut _4: i32;\n"
        "    let mut _5: i32;\n"
        "\n"
        "    bb0: {\n"
        "        StorageLive(_1);\n"
        "        _1 = const 0;\n"
        "        StorageLive(_2);\n"
        "        _2 = const 0;\n"
        "        goto -> bb1;\n"
        "    }\n"
        "\n"
        "    bb1: {\n"
        "        _3 = Lt(copy _1, const 10);\n"
        "        switchInt(copy _3) -> [1: bb2, otherwise: bb3];\n"
        "    }\n"
        "\n"
        "    bb2: {\n"
        "        _4 = Add(copy _2, copy _1);\n"
        "        _2 = copy _4;\n"
        "        _5 = Add(copy _1, const 1);\n"
        "        _1 = copy _5;\n"
        "        goto -> bb1;\n"
        "    }\n"
        "\n"
        "    bb3: {\n"
        "        _0 = copy _2;\n"
        "        StorageDead(_2);\n"
        "        StorageDead(_1);\n"
        "        return;\n"
        "    }\n"
        "}\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_mir_extern_call_and_short_circuit) {
    MirFixture fx;
    fixture_run(&fx,
                "extern \"C\" fn puts(s: *const u8) -> i32;\n"
                "fn check(a: bool, b: bool) -> i32 {\n"
                "    if a && b || !a {\n"
                "        unsafe { puts(\"Hello from Ward\"); }\n"
                "        return 1;\n"
                "    }\n"
                "    return 0;\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);
    ASSERT_EQ_SIZE(fx.mir->fn_count, 2);
    ASSERT_TRUE(fx.mir->fns[0].is_extern);

    /* Every basic block in `check` must have a valid terminator. */
    const MirFn *fn = &fx.mir->fns[1];
    ASSERT_TRUE(fn->block_count >= 5);
    bool saw_call = false;
    bool saw_switch = false;
    bool saw_return = false;
    for (size_t i = 0; i < fn->block_count; i++) {
        ASSERT_NE(fn->blocks[i].term.kind, MIR_TERM_UNSET);
        if (fn->blocks[i].term.kind == MIR_TERM_CALL) {
            saw_call = true;
        } else if (fn->blocks[i].term.kind == MIR_TERM_SWITCH_INT) {
            saw_switch = true;
        } else if (fn->blocks[i].term.kind == MIR_TERM_RETURN) {
            saw_return = true;
        }
    }
    ASSERT_TRUE(saw_call);
    ASSERT_TRUE(saw_switch);
    ASSERT_TRUE(saw_return);

    char buf[4096];
    mir_dump_module(fx.mir, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "extern \"C\" fn puts(_1: *const u8) -> i32;");
    ASSERT_STR_CONTAINS(buf, "puts(const \"Hello from Ward\") -> ");

    fixture_free(&fx);
}

TEST(test_mir_tail_expr_early_return_and_int_min) {
    MirFixture fx;
    fixture_run(&fx,
                "fn f(x: i32) -> i32 {\n"
                "    if x == 0 {\n"
                "        return -2147483648;\n"
                "    } else {\n"
                "        return -x;\n"
                "    }\n"
                "}\n"
                "fn tail_fn(a: i32) -> i32 {\n"
                "    a + 1\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);
    ASSERT_EQ_SIZE(fx.mir->fn_count, 2);

    for (size_t f = 0; f < fx.mir->fn_count; f++) {
        for (size_t b = 0; b < fx.mir->fns[f].block_count; b++) {
            ASSERT_NE(fx.mir->fns[f].blocks[b].term.kind, MIR_TERM_UNSET);
        }
    }

    char buf[2048];
    mir_dump_module(fx.mir, buf, sizeof(buf));
    ASSERT_STR_CONTAINS(buf, "const -2147483648");
    ASSERT_STR_CONTAINS(buf, "Neg(copy _1)");
    ASSERT_STR_CONTAINS(buf, "Add(copy _1, const 1)");

    fixture_free(&fx);
}

TEST(test_mir_storage_live_dead_nested_blocks_golden) {
    MirFixture fx;
    fixture_run(&fx,
                "fn nested(flag: bool) -> i32 {\n"
                "    let a: i32 = 1;\n"
                "    {\n"
                "        let b: i32 = 2;\n"
                "        let c: i32 = a + b;\n"
                "    }\n"
                "    if flag {\n"
                "        let d: i32 = 3;\n"
                "        return d;\n"
                "    }\n"
                "    return a;\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);
    mir_drop_elaborate(fx.mir, &fx.interner);

    char buf[4096];
    size_t n = mir_dump_module(fx.mir, buf, sizeof(buf));
    ASSERT_EQ_SIZE(n, strlen(buf));

    const char *expected =
        "fn nested(_1: bool) -> i32 {\n"
        "    let mut _0: i32;\n"
        "    let _1: bool; // flag\n"
        "    let _2: i32; // a\n"
        "    let _3: i32; // b\n"
        "    let _4: i32; // c\n"
        "    let _5: i32; // d\n"
        "    let mut _6: i32;\n"
        "\n"
        "    bb0: {\n"
        "        StorageLive(_2);\n"
        "        _2 = const 1;\n"
        "        StorageLive(_3);\n"
        "        _3 = const 2;\n"
        "        _6 = Add(copy _2, copy _3);\n"
        "        StorageLive(_4);\n"
        "        _4 = copy _6;\n"
        "        StorageDead(_4);\n"
        "        StorageDead(_3);\n"
        "        switchInt(copy _1) -> [1: bb1, otherwise: bb2];\n"
        "    }\n"
        "\n"
        "    bb1: {\n"
        "        StorageLive(_5);\n"
        "        _5 = const 3;\n"
        "        _0 = copy _5;\n"
        "        StorageDead(_5);\n"
        "        StorageDead(_2);\n"
        "        return;\n"
        "    }\n"
        "\n"
        "    bb2: {\n"
        "        _0 = copy _2;\n"
        "        StorageDead(_2);\n"
        "        return;\n"
        "    }\n"
        "}\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

TEST(test_mir_storage_live_dead_loop_golden) {
    MirFixture fx;
    fixture_run(&fx,
                "fn loop_scopes(n: i32) -> i32 {\n"
                "    var i: i32 = 0;\n"
                "    var acc: i32 = 0;\n"
                "    while i < n {\n"
                "        let step: i32 = i + 1;\n"
                "        acc = acc + step;\n"
                "        i = i + 1;\n"
                "    }\n"
                "    return acc;\n"
                "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);
    mir_drop_elaborate(fx.mir, &fx.interner);

    char buf[4096];
    size_t n = mir_dump_module(fx.mir, buf, sizeof(buf));
    ASSERT_EQ_SIZE(n, strlen(buf));

    const char *expected =
        "fn loop_scopes(_1: i32) -> i32 {\n"
        "    let mut _0: i32;\n"
        "    let _1: i32; // n\n"
        "    let mut _2: i32; // i\n"
        "    let mut _3: i32; // acc\n"
        "    let _4: i32; // step\n"
        "    let mut _5: bool;\n"
        "    let mut _6: i32;\n"
        "    let mut _7: i32;\n"
        "    let mut _8: i32;\n"
        "\n"
        "    bb0: {\n"
        "        StorageLive(_2);\n"
        "        _2 = const 0;\n"
        "        StorageLive(_3);\n"
        "        _3 = const 0;\n"
        "        goto -> bb1;\n"
        "    }\n"
        "\n"
        "    bb1: {\n"
        "        _5 = Lt(copy _2, copy _1);\n"
        "        switchInt(copy _5) -> [1: bb2, otherwise: bb3];\n"
        "    }\n"
        "\n"
        "    bb2: {\n"
        "        _6 = Add(copy _2, const 1);\n"
        "        StorageLive(_4);\n"
        "        _4 = copy _6;\n"
        "        _7 = Add(copy _3, copy _4);\n"
        "        _3 = copy _7;\n"
        "        _8 = Add(copy _2, const 1);\n"
        "        _2 = copy _8;\n"
        "        StorageDead(_4);\n"
        "        goto -> bb1;\n"
        "    }\n"
        "\n"
        "    bb3: {\n"
        "        _0 = copy _3;\n"
        "        StorageDead(_3);\n"
        "        StorageDead(_2);\n"
        "        return;\n"
        "    }\n"
        "}\n";
    ASSERT_STREQ(buf, expected);

    fixture_free(&fx);
}

int main(void) {
    RUN_TEST(test_mir_if_else_golden);
    RUN_TEST(test_mir_while_loop_golden);
    RUN_TEST(test_mir_extern_call_and_short_circuit);
    RUN_TEST(test_mir_tail_expr_early_return_and_int_min);
    RUN_TEST(test_mir_storage_live_dead_nested_blocks_golden);
    RUN_TEST(test_mir_storage_live_dead_loop_golden);
    return TEST_REPORT("mir");
}
