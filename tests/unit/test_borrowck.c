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

typedef struct BorrowckFixture {
    Arena arena;
    Interner interner;
    SourceMap sm;
    DiagBag diags;
    SemaModule *sema;
    MirModule *mir;
    bool ok;
} BorrowckFixture;

static void fixture_run(BorrowckFixture *fx, const char *src) {
    memset(fx, 0, sizeof(*fx));
    arena_init(&fx->arena, 0);
    interner_init(&fx->interner, &fx->arena, 64);
    source_map_init(&fx->sm, &fx->arena);
    diag_bag_init(&fx->diags, &fx->arena);

    FileId fid = source_map_add(&fx->sm, "borrowck.wd", src, strlen(src));
    Parser parser;
    parser_init(&parser, fid, &fx->sm, &fx->arena, &fx->interner, &fx->diags);
    AstModule *ast = parser_parse_module(&parser);
    if (diag_has_errors(&fx->diags) || ast == NULL) {
        fx->ok = false;
        return;
    }
    fx->sema =
        sema_check_module(ast, &fx->arena, &fx->interner, &fx->diags);
    if (diag_has_errors(&fx->diags) || fx->sema == NULL) {
        fx->ok = false;
        return;
    }
    fx->mir = mir_lower_module(fx->sema, &fx->arena, &fx->interner);
    if (fx->mir == NULL) {
        fx->ok = false;
        return;
    }
    fx->ok = borrowck_check_module(fx->mir, &fx->diags);
}

static void fixture_free(BorrowckFixture *fx) {
    arena_free_all(&fx->arena);
}

static const char *OWNED_PRELUDE =
    "struct Res { id: i32 }\n"
    "impl Res { fn drop(self: &mut Self) {} }\n"
    "fn take(r: Res) {}\n"
    "fn take_opt(o: Option<Res>) {}\n";

static void run_with_prelude(BorrowckFixture *fx, const char *body) {
    char buf[4096];
    snprintf(buf, sizeof(buf), "%s%s", OWNED_PRELUDE, body);
    fixture_run(fx, buf);
}

/* ---------- Step 2: Negative (should_fail) Move & Init Tests ---------- */

TEST(test_borrowck_should_fail_use_after_move) {
    BorrowckFixture fx;
    run_with_prelude(&fx,
                     "fn main() {\n"
                     "    let r = Res { id: 1 };\n"
                     "    take(r);\n"
                     "    take(r);\n"
                     "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0402");
    fixture_free(&fx);
}

TEST(test_borrowck_should_fail_move_in_if_branch_then_use) {
    BorrowckFixture fx;
    run_with_prelude(&fx,
                     "fn check(cond: bool) {\n"
                     "    let r = Res { id: 1 };\n"
                     "    if cond {\n"
                     "        take(r);\n"
                     "    }\n"
                     "    take(r);\n"
                     "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0402");
    fixture_free(&fx);
}

TEST(test_borrowck_should_fail_move_inside_while_loop) {
    BorrowckFixture fx;
    run_with_prelude(&fx,
                     "fn check(n: i32) {\n"
                     "    let r = Res { id: 1 };\n"
                     "    var i: i32 = 0;\n"
                     "    while i < n {\n"
                     "        take(r);\n"
                     "        i = i + 1;\n"
                     "    }\n"
                     "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0402");
    fixture_free(&fx);
}

TEST(test_borrowck_should_fail_use_uninitialized_var) {
    BorrowckFixture fx;
    fixture_run(&fx,
                "fn bad() -> i32 {\n"
                "    var x: i32;\n"
                "    return x;\n"
                "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0401");
    fixture_free(&fx);

    /* Conditionally initialized var used after `if` without `else` */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "fn bad_cond(flag: bool) -> i32 {\n"
                "    var x: i32;\n"
                "    if flag {\n"
                "        x = 10;\n"
                "    }\n"
                "    return x;\n"
                "}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0401");
    fixture_free(&fx2);
}

TEST(test_borrowck_should_fail_move_out_of_option_then_reuse) {
    BorrowckFixture fx;
    run_with_prelude(&fx,
                     "fn bad_opt() {\n"
                     "    let opt: Option<Res> = Some(Res { id: 1 });\n"
                     "    match opt {\n"
                     "        Some(r) => { take(r); }\n"
                     "        None => {}\n"
                     "    }\n"
                     "    take_opt(opt);\n"
                     "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0402");
    fixture_free(&fx);
}

/* ---------- Step 2: Positive Move & Init Tests ---------- */

TEST(test_borrowck_positive_copy_reinit_and_match_ref_option) {
    BorrowckFixture fx;
    run_with_prelude(
        &fx,
        "fn use_i32(x: i32) -> i32 { x }\n"
        "fn main() -> i32 {\n"
        "    // 1. Copy types reused freely\n"
        "    let a: i32 = 10;\n"
        "    let b: i32 = use_i32(a) + use_i32(a);\n"
        "    // 2. Uninitialized var initialized on both branches before use\n"
        "    var init_both: i32;\n"
        "    if b > 0 {\n"
        "        init_both = 1;\n"
        "    } else {\n"
        "        init_both = 2;\n"
        "    }\n"
        "    // 3. Re-initializing `var` after move\n"
        "    var r = Res { id: 1 };\n"
        "    take(r);\n"
        "    r = Res { id: 2 };\n"
        "    take(r);\n"
        "    // 4. Pattern-match borrowing on `&Option<Res>` without moving\n"
        "    let opt: Option<Res> = Some(Res { id: 21 });\n"
        "    let id1: i32 = match &opt {\n"
        "        Some(ref_r) => ref_r.id,\n"
        "        None => 0,\n"
        "    };\n"
        "    var id2: i32 = 0;\n"
        "    if let Some(ref_r2) = &opt {\n"
        "        id2 = ref_r2.id;\n"
        "    }\n"
        "    // `opt` is still live and can be moved now!\n"
        "    take_opt(opt);\n"
        "    return id1 + id2 + init_both - 1;\n"
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    /* Also verify the generated C11 compiles and executes to 42! */
    mir_drop_elaborate(fx.mir, &fx.interner);
    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    char dir_tmpl[] = "/tmp/ward_bck_m2_XXXXXX";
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

/* ---------- Step 3: Negative (should_fail) Aliasing & Mutability Tests ---------- */

TEST(test_borrowck_should_fail_shared_and_mut_borrow_conflict) {
    /* &x active, then &mut x */
    BorrowckFixture fx1;
    fixture_run(&fx1,
                "fn bad() -> i32 {\n"
                "    var x: i32 = 10;\n"
                "    let r1: &i32 = &x;\n"
                "    let r2: &mut i32 = &mut x;\n"
                "    *r2 = *r1 + 1;\n"
                "    return *r1;\n"
                "}\n");
    ASSERT_FALSE(fx1.ok);
    ASSERT_TRUE(diag_has_errors(&fx1.diags));
    ASSERT_STREQ(fx1.diags.items[0].code, "E0403");
    fixture_free(&fx1);

    /* &mut x active, then &x */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "fn bad2() -> i32 {\n"
                "    var x: i32 = 10;\n"
                "    let r1: &mut i32 = &mut x;\n"
                "    let r2: &i32 = &x;\n"
                "    *r1 = 20;\n"
                "    return *r2;\n"
                "}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0403");
    fixture_free(&fx2);

    /* Conflicting temporary borrows in the same call: f(&mut x, &x) */
    BorrowckFixture fx3;
    fixture_run(&fx3,
                "fn pair(a: &mut i32, b: &i32) { *a = *b; }\n"
                "fn bad3() {\n"
                "    var x: i32 = 1;\n"
                "    pair(&mut x, &x);\n"
                "}\n");
    ASSERT_FALSE(fx3.ok);
    ASSERT_TRUE(diag_has_errors(&fx3.diags));
    ASSERT_STREQ(fx3.diags.items[0].code, "E0403");
    fixture_free(&fx3);
}

TEST(test_borrowck_should_fail_two_mut_borrows) {
    BorrowckFixture fx;
    fixture_run(&fx,
                "fn bad() {\n"
                "    var x: i32 = 1;\n"
                "    let r1 = &mut x;\n"
                "    let r2 = &mut x;\n"
                "    *r1 = 2;\n"
                "    *r2 = 3;\n"
                "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0403");
    fixture_free(&fx);

    /* Copying a &mut ref must move it (not alias it) */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "fn bad_copy_mut() {\n"
                "    var x: i32 = 1;\n"
                "    let r1: &mut i32 = &mut x;\n"
                "    let r2: &mut i32 = r1;\n"
                "    *r1 = 2;\n"
                "    *r2 = 3;\n"
                "}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0402");
    fixture_free(&fx2);
}

TEST(test_borrowck_should_fail_mutate_while_borrowed) {
    /* Assign to x while &x is alive */
    BorrowckFixture fx;
    fixture_run(&fx,
                "fn bad() -> i32 {\n"
                "    var x: i32 = 1;\n"
                "    let r = &x;\n"
                "    x = 2;\n"
                "    return *r;\n"
                "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0404");
    fixture_free(&fx);

    /* Read x while &mut x is alive */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "fn bad_read() -> i32 {\n"
                "    var x: i32 = 1;\n"
                "    let r = &mut x;\n"
                "    let y = x;\n"
                "    *r = 2;\n"
                "    return y;\n"
                "}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0403");
    fixture_free(&fx2);
}

TEST(test_borrowck_should_fail_mut_borrow_of_let_and_write_shared_ref) {
    /* &mut of immutable `let` */
    BorrowckFixture fx1;
    fixture_run(&fx1,
                "fn bad() {\n"
                "    let x: i32 = 1;\n"
                "    let r = &mut x;\n"
                "    *r = 2;\n"
                "}\n");
    ASSERT_FALSE(fx1.ok);
    ASSERT_TRUE(diag_has_errors(&fx1.diags));
    ASSERT_STREQ(fx1.diags.items[0].code, "E0305");
    fixture_free(&fx1);

    /* Mutating through shared &T */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "fn bad2(r: &i32) {\n"
                "    *r = 2;\n"
                "}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0305");
    fixture_free(&fx2);
}

TEST(test_borrowck_should_fail_move_while_borrowed) {
    BorrowckFixture fx;
    run_with_prelude(&fx,
                     "fn bad() -> i32 {\n"
                     "    let r = Res { id: 1 };\n"
                     "    let br = &r;\n"
                     "    take(r);\n"
                     "    return br.id;\n"
                     "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0404");
    fixture_free(&fx);

    /* Moving outer Option while pattern-borrowed via `match &opt` */
    BorrowckFixture fx2;
    run_with_prelude(&fx2,
                     "fn bad_match() {\n"
                     "    let opt: Option<Res> = Some(Res { id: 1 });\n"
                     "    match &opt {\n"
                     "        Some(r) => {\n"
                     "            let _id = r.id;\n"
                     "            take_opt(opt);\n"
                     "        }\n"
                     "        None => {}\n"
                     "    }\n"
                     "}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0404");
    fixture_free(&fx2);
}

/* ---------- Step 3: Positive Aliasing & Lexical Scope Tests ---------- */

TEST(test_borrowck_positive_multiple_shared_and_sequential_mut_blocks) {
    BorrowckFixture fx;
    fixture_run(&fx,
                "fn inc(p: &mut i32) { *p = *p + 1; }\n"
                "fn main() -> i32 {\n"
                "    var x: i32 = 10;\n"
                "    // Multiple simultaneous shared borrows\n"
                "    var sum: i32 = 0;\n"
                "    {\n"
                "        let r1: &i32 = &x;\n"
                "        let r2: &i32 = &x;\n"
                "        sum = *r1 + *r2 + x;\n" /* 30 */
                "    }\n"
                "    // Sequential mutable borrows in separate lexical blocks\n"
                "    {\n"
                "        let m1: &mut i32 = &mut x;\n"
                "        *m1 = *m1 + 5;\n" /* x = 15 */
                "    }\n"
                "    {\n"
                "        let m2: &mut i32 = &mut x;\n"
                "        *m2 = *m2 - 5;\n" /* x = 10 */
                "    }\n"
                "    // Sequential temporary mutable borrows in calls\n"
                "    inc(&mut x);\n" /* 11 */
                "    inc(&mut x);\n" /* 12 */
                "    return sum + x;\n" /* 30 + 12 = 42 */
                "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    mir_drop_elaborate(fx.mir, &fx.interner);
    char c_buf[8192];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    char dir_tmpl[] = "/tmp/ward_bck_m3_XXXXXX";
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

/* ---------- Step 4: Lifetime Syntax, Elision & Dangling Ref Tests ---------- */

TEST(test_borrowck_should_fail_undeclared_lifetime_and_ambiguous_elision) {
    /* Undeclared lifetime in function signature */
    BorrowckFixture fx1;
    fixture_run(&fx1,
                "fn bad(x: &'a i32) -> &'a i32 {\n"
                "    return x;\n"
                "}\n");
    ASSERT_FALSE(fx1.ok);
    ASSERT_TRUE(diag_has_errors(&fx1.diags));
    ASSERT_STREQ(fx1.diags.items[0].code, "E0310");
    fixture_free(&fx1);

    /* Undeclared lifetime in struct field */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "struct BadView { data: &'a i32 }\n"
                "fn main() {}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0310");
    fixture_free(&fx2);

    /* Missing lifetime specifier in struct reference field */
    BorrowckFixture fx3;
    fixture_run(&fx3,
                "struct MissingLt { data: &i32 }\n"
                "fn main() {}\n");
    ASSERT_FALSE(fx3.ok);
    ASSERT_TRUE(diag_has_errors(&fx3.diags));
    ASSERT_STREQ(fx3.diags.items[0].code, "E0310");
    fixture_free(&fx3);

    /* Ambiguous lifetime elision with two input refs and no explicit <'a> */
    BorrowckFixture fx4;
    fixture_run(&fx4,
                "fn longest(x: &i32, y: &i32) -> &i32 {\n"
                "    if *x > *y { return x; }\n"
                "    return y;\n"
                "}\n");
    ASSERT_FALSE(fx4.ok);
    ASSERT_TRUE(diag_has_errors(&fx4.diags));
    ASSERT_STREQ(fx4.diags.items[0].code, "E0310");
    fixture_free(&fx4);
}

TEST(test_borrowck_should_fail_return_ref_to_local_and_by_value_param) {
    /* Returning &local */
    BorrowckFixture fx1;
    fixture_run(&fx1,
                "fn bad_local() -> &i32 {\n"
                "    let x: i32 = 42;\n"
                "    return &x;\n"
                "}\n");
    ASSERT_FALSE(fx1.ok);
    ASSERT_TRUE(diag_has_errors(&fx1.diags));
    ASSERT_STREQ(fx1.diags.items[0].code, "E0405");
    fixture_free(&fx1);

    /* Returning &mut local via intermediate binding */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "fn bad_mut_local<'a>() -> &'a mut i32 {\n"
                "    var x: i32 = 42;\n"
                "    let r: &mut i32 = &mut x;\n"
                "    return r;\n"
                "}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0405");
    fixture_free(&fx2);

    /* Returning &param (by-value parameter) */
    BorrowckFixture fx3;
    fixture_run(&fx3,
                "fn bad_param(x: i32) -> &i32 {\n"
                "    return &x;\n"
                "}\n");
    ASSERT_FALSE(fx3.ok);
    ASSERT_TRUE(diag_has_errors(&fx3.diags));
    ASSERT_STREQ(fx3.diags.items[0].code, "E0405");
    fixture_free(&fx3);

    /* Returning reference with mismatched explicit lifetime ('b instead of 'a) */
    BorrowckFixture fx4;
    fixture_run(&fx4,
                "fn pick<'a, 'b>(x: &'a i32, y: &'b i32) -> &'a i32 {\n"
                "    let _unused = *x;\n"
                "    return y;\n"
                "}\n");
    ASSERT_FALSE(fx4.ok);
    ASSERT_TRUE(diag_has_errors(&fx4.diags));
    ASSERT_STREQ(fx4.diags.items[0].code, "E0405");
    fixture_free(&fx4);
}

TEST(test_borrowck_should_fail_inner_borrow_escape_and_dangling_struct) {
    /* Escaping inner borrow to outer `var` */
    BorrowckFixture fx1;
    fixture_run(&fx1,
                "fn bad_escape() -> i32 {\n"
                "    let outer: i32 = 1;\n"
                "    var r: &i32 = &outer;\n"
                "    {\n"
                "        let inner: i32 = 2;\n"
                "        r = &inner;\n"
                "    }\n"
                "    return *r;\n"
                "}\n");
    ASSERT_FALSE(fx1.ok);
    ASSERT_TRUE(diag_has_errors(&fx1.diags));
    ASSERT_STREQ(fx1.diags.items[0].code, "E0405");
    fixture_free(&fx1);

    /* Returning struct holding dangling reference to local */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "struct View<'a> {\n"
                "    data: &'a i32,\n"
                "}\n"
                "fn bad_view<'a>() -> View<'a> {\n"
                "    let x: i32 = 99;\n"
                "    return View { data: &x };\n"
                "}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0405");
    fixture_free(&fx2);

    /* Struct in outer scope assigned reference to shorter-lived inner local */
    BorrowckFixture fx3;
    fixture_run(&fx3,
                "struct View<'a> {\n"
                "    data: &'a i32,\n"
                "}\n"
                "fn bad_struct_escape() -> i32 {\n"
                "    let a: i32 = 1;\n"
                "    var v: View = View { data: &a };\n"
                "    {\n"
                "        let b: i32 = 2;\n"
                "        v = View { data: &b };\n"
                "    }\n"
                "    return *v.data;\n"
                "}\n");
    ASSERT_FALSE(fx3.ok);
    ASSERT_TRUE(diag_has_errors(&fx3.diags));
    ASSERT_STREQ(fx3.diags.items[0].code, "E0405");
    fixture_free(&fx3);
}

TEST(test_borrowck_positive_lifetimes_longest_view_and_elision) {
    BorrowckFixture fx;
    fixture_run(
        &fx,
        "struct View<'a> {\n"
        "    data: &'a i32,\n"
        "}\n"
        "impl<'a> View<'a> {\n"
        "    fn get(&self, _other: &i32) -> &i32 {\n"
        "        return self.data;\n"
        "    }\n"
        "}\n"
        "fn longest<'a>(x: &'a i32, y: &'a i32) -> &'a i32 {\n"
        "    if *x > *y {\n"
        "        return x;\n"
        "    }\n"
        "    return y;\n"
        "}\n"
        "fn identity(x: &i32) -> &i32 {\n"
        "    return x;\n"
        "}\n"
        "fn make_view<'a>(x: &'a i32) -> View<'a> {\n"
        "    return View { data: x };\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let a: i32 = 10;\n"
        "    let b: i32 = 30;\n"
        "    let big: &i32 = longest(&a, &b);\n"
        "    let id_a: &i32 = identity(&a);\n"
        "    let v: View = make_view(big);\n"
        "    let extra: i32 = 2;\n"
        "    return *v.data + *id_a + extra;\n" /* 30 + 10 + 2 = 42 */
        "}\n");
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    mir_drop_elaborate(fx.mir, &fx.interner);
    char c_buf[8192];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    char dir_tmpl[] = "/tmp/ward_bck_m4_XXXXXX";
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

TEST(test_borrowck_v02_for_ref_aliasing_and_release) {
    /* Mutating array while iterating over `&arr` is rejected (E0404) */
    BorrowckFixture fx1;
    fixture_run(&fx1,
                "fn bad_mut_during_for() -> i32 {\n"
                "    var arr: [i32; 3] = [1; 3];\n"
                "    var sum: i32 = 0;\n"
                "    for r in &arr {\n"
                "        sum = sum + *r;\n"
                "        arr[0] = 99;\n"
                "    }\n"
                "    return sum;\n"
                "}\n");
    ASSERT_FALSE(fx1.ok);
    ASSERT_TRUE(diag_has_errors(&fx1.diags));
    ASSERT_STREQ(fx1.diags.items[0].code, "E0404");
    fixture_free(&fx1);

    /* Mutating array AFTER `for r in &arr` exits is allowed (borrow released) */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "fn ok_mut_after_for() -> i32 {\n"
                "    var arr: [i32; 3] = [1; 3];\n"
                "    var sum: i32 = 0;\n"
                "    for r in &arr {\n"
                "        sum = sum + *r;\n"
                "        if sum > 1 { break; }\n"
                "    }\n"
                "    arr[0] = 10;\n"
                "    return sum + arr[0];\n"
                "}\n");
    ASSERT_TRUE(fx2.ok);
    ASSERT_FALSE(diag_has_errors(&fx2.diags));
    fixture_free(&fx2);
}

TEST(test_borrowck_v02_should_fail_dangling_slices_and_aliasing) {
    /* 1. Returning slice of local stack array (coercion) -> E0405 */
    BorrowckFixture fx1;
    fixture_run(&fx1,
                "fn bad_slice() -> &[i32] {\n"
                "    let a: [i32; 3] = [1; 3];\n"
                "    return &a;\n"
                "}\n");
    ASSERT_FALSE(fx1.ok);
    ASSERT_TRUE(diag_has_errors(&fx1.diags));
    ASSERT_STREQ(fx1.diags.items[0].code, "E0405");
    fixture_free(&fx1);

    /* 2. Returning sub-slice of local stack array -> E0405 */
    BorrowckFixture fx2;
    fixture_run(&fx2,
                "fn bad_subslice() -> &[i32] {\n"
                "    let a: [i32; 4] = [1; 4];\n"
                "    return &a[1..3];\n"
                "}\n");
    ASSERT_FALSE(fx2.ok);
    ASSERT_TRUE(diag_has_errors(&fx2.diags));
    ASSERT_STREQ(fx2.diags.items[0].code, "E0405");
    fixture_free(&fx2);

    /* 3. Inner block slice escaping to outer `var` -> E0405 */
    BorrowckFixture fx3;
    fixture_run(&fx3,
                "fn bad_escape() -> i32 {\n"
                "    let outer: [i32; 2] = [1; 2];\n"
                "    var s: &[i32] = &outer;\n"
                "    {\n"
                "        let inner: [i32; 2] = [2; 2];\n"
                "        s = &inner[0..1];\n"
                "    }\n"
                "    return s[0];\n"
                "}\n");
    ASSERT_FALSE(fx3.ok);
    ASSERT_TRUE(diag_has_errors(&fx3.diags));
    ASSERT_STREQ(fx3.diags.items[0].code, "E0405");
    fixture_free(&fx3);

    /* 4. Simultaneous &mut [i32] and &[i32] aliasing on array -> E0403 */
    BorrowckFixture fx4;
    fixture_run(&fx4,
                "fn bad_alias() -> i32 {\n"
                "    var arr: [i32; 4] = [1; 4];\n"
                "    let ms: &mut [i32] = &mut arr;\n"
                "    let s: &[i32] = &arr;\n"
                "    ms[0] = 5;\n"
                "    return s[0];\n"
                "}\n");
    ASSERT_FALSE(fx4.ok);
    ASSERT_TRUE(diag_has_errors(&fx4.diags));
    ASSERT_STREQ(fx4.diags.items[0].code, "E0403");
    fixture_free(&fx4);

    /* 5. Simultaneous &mut arr[0..2] and &arr[2..4] aliasing -> E0403 */
    BorrowckFixture fx5;
    fixture_run(&fx5,
                "fn bad_sub_alias() -> i32 {\n"
                "    var arr: [i32; 4] = [1; 4];\n"
                "    let a: &mut [i32] = &mut arr[0..2];\n"
                "    let b: &[i32] = &arr[2..4];\n"
                "    a[0] = 9;\n"
                "    return b[0];\n"
                "}\n");
    ASSERT_FALSE(fx5.ok);
    ASSERT_TRUE(diag_has_errors(&fx5.diags));
    ASSERT_STREQ(fx5.diags.items[0].code, "E0403");
    fixture_free(&fx5);

    /* 6. Mutating array while slice borrows it -> E0404 */
    BorrowckFixture fx6;
    fixture_run(&fx6,
                "fn bad_mut() -> i32 {\n"
                "    var arr: [i32; 4] = [1; 4];\n"
                "    let s: &[i32] = &arr[0..2];\n"
                "    arr[0] = 7;\n"
                "    return s[0];\n"
                "}\n");
    ASSERT_FALSE(fx6.ok);
    ASSERT_TRUE(diag_has_errors(&fx6.diags));
    ASSERT_STREQ(fx6.diags.items[0].code, "E0404");
    fixture_free(&fx6);

    /* 7. Simultaneous &mut ms[0..2] and &ms[2..4] reborrow aliasing -> E0403 */
    BorrowckFixture fx7;
    fixture_run(&fx7,
                "fn bad_reborrow(ms: &mut [i32]) -> i32 {\n"
                "    let a: &mut [i32] = &mut ms[0..2];\n"
                "    let b: &[i32] = &ms[2..4];\n"
                "    a[0] = 3;\n"
                "    return b[0];\n"
                "}\n");
    ASSERT_FALSE(fx7.ok);
    ASSERT_TRUE(diag_has_errors(&fx7.diags));
    ASSERT_STREQ(fx7.diags.items[0].code, "E0403");
    fixture_free(&fx7);
}

TEST(test_borrowck_v02_positive_slices_and_lifetimes) {
    BorrowckFixture fx;
    fixture_run(&fx,
                "fn first<'a>(s: &'a [i32]) -> &'a i32 {\n"
                "    return &s[0];\n"
                "}\n"
                "fn tail(s: &[i32]) -> &[i32] {\n"
                "    return s[1..];\n"
                "}\n"
                "fn main() -> i32 {\n"
                "    var arr: [i32; 4] = [10; 4];\n"
                "    {\n"
                "        let ms: &mut [i32] = &mut arr[0..3];\n"
                "        let _n: usize = ms.len();\n"
                "        ms[1] = 20;\n"
                "    }\n"
                "    let s1: &[i32] = &arr;\n"
                "    let s2: &[i32] = tail(s1);\n"
                "    let r: &i32 = first(s2);\n"
                "    return *r;\n"
                "}\n");
    ASSERT_TRUE(fx.ok);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);
}

TEST(test_borrowck_explicit_array_literals_moves_aliasing_and_lifetimes) {
    BorrowckFixture fx;

    /* 1. Use-after-move within an explicit array literal -> E0402 */
    fixture_run(&fx,
                "struct Res { id: i32 }\n"
                "impl Res { fn drop(self: &mut Self) {} }\n"
                "fn main() {\n"
                "    let r = Res { id: 1 };\n"
                "    let _arr = [r, r];\n"
                "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0402");
    fixture_free(&fx);

    /* 2. Conflicting &mut borrows in an array literal -> E0403 */
    fixture_run(&fx,
                "fn main() {\n"
                "    var x: i32 = 1;\n"
                "    let _arr = [&mut x, &mut x];\n"
                "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0403");
    fixture_free(&fx);

    /* 3. Returning array holding reference to local -> E0405 */
    fixture_run(&fx,
                "fn bad<'a>(x: &'a i32) -> [&'a i32; 2] {\n"
                "    let local: i32 = 7;\n"
                "    return [x, &local];\n"
                "}\n");
    ASSERT_FALSE(fx.ok);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0405");
    fixture_free(&fx);

    /* 4. Valid: array of shared refs + moving two distinct owned structs */
    fixture_run(&fx,
                "struct Res { id: i32 }\n"
                "impl Res { fn drop(self: &mut Self) {} }\n"
                "fn ok<'a>(x: &'a i32, y: &'a i32) -> [&'a i32; 2] {\n"
                "    let r1 = Res { id: 1 };\n"
                "    let r2 = Res { id: 2 };\n"
                "    let _owned = [r1, r2];\n"
                "    return [x, y];\n"
                "}\n");
    ASSERT_TRUE(fx.ok);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);
}

TEST(test_borrowck_ward01_should_fail_deref_write_and_outparam_escapes) {
    /* 1. Direct `*q = &b` where `q: &mut &i32` points to outer `r` (b before q) */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad() -> i32 {\n"
                    "    let a: i32 = 1;\n"
                    "    var r: &i32 = &a;\n"
                    "    {\n"
                    "        let b: i32 = 2;\n"
                    "        let q: &mut &i32 = &mut r;\n"
                    "        *q = &b;\n"
                    "    }\n"
                    "    return *r;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 2. Loop `*q = &b` escaping to outer `r` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad_loop() -> i32 {\n"
                    "    let a: i32 = 1;\n"
                    "    var r: &i32 = &a;\n"
                    "    var i: i32 = 0;\n"
                    "    while i < 1 {\n"
                    "        let b: i32 = 2;\n"
                    "        let q: &mut &i32 = &mut r;\n"
                    "        *q = &b;\n"
                    "        i = i + 1;\n"
                    "    }\n"
                    "    return *r;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 3. Double deref `**pp = &b` escaping to outer `r` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad_double() -> i32 {\n"
                    "    let a: i32 = 1;\n"
                    "    var r: &i32 = &a;\n"
                    "    {\n"
                    "        let b: i32 = 2;\n"
                    "        var p: &mut &i32 = &mut r;\n"
                    "        let pp: &mut &mut &i32 = &mut p;\n"
                    "        **pp = &b;\n"
                    "    }\n"
                    "    return *r;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 4. Out-parameter aliased to local `let p = out; *p = &b;` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn stash_local(out: &mut &i32) {\n"
                    "    let b: i32 = 1234;\n"
                    "    let p: &mut &i32 = out;\n"
                    "    *p = &b;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 5. Out-parameter written with address of by-value parameter */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn stash_param(out: &mut &i32, b: i32) {\n"
                    "    *out = &b;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 6. Unannotated helper `fn set(p: &mut &i32, v: &i32) { *p = v; }` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn set(p: &mut &i32, v: &i32) {\n"
                    "    *p = v;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 7. Annotated helper `set<'a>` called to stash `&local` into `out` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn set<'a>(p: &mut &'a i32, v: &'a i32) {\n"
                    "    *p = v;\n"
                    "}\n"
                    "fn stash(out: &mut &i32) {\n"
                    "    let b: i32 = 1234;\n"
                    "    set(out, &b);\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 8. Annotated helper `set<'a>` called from inner block into outer `r` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn set<'a>(p: &mut &'a i32, v: &'a i32) {\n"
                    "    *p = v;\n"
                    "}\n"
                    "fn bad() -> i32 {\n"
                    "    let a: i32 = 1;\n"
                    "    var r: &i32 = &a;\n"
                    "    {\n"
                    "        let b: i32 = 2;\n"
                    "        set(&mut r, &b);\n"
                    "    }\n"
                    "    return *r;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 9. Struct field write through `&mut Holder` with by-value param */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "struct Holder<'a> { r: &'a i32 }\n"
                    "fn bad_field(h: &mut Holder, b: i32) {\n"
                    "    h.r = &b;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 10. Mutable slice element write through `&mut [&i32]` with by-value param */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad_slice_out(s: &mut [&i32], b: i32) {\n"
                    "    s[0] = &b;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 11. Escaping local reference into `static mut` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "static A: i32 = 1;\n"
                    "static mut G: &i32 = &A;\n"
                    "fn bad_static() {\n"
                    "    let b: i32 = 2;\n"
                    "    unsafe { G = &b; }\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 12. Swapping outer `&i32` with inner `&i32` via `swap<'a>` escapes inner */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn swap<'a>(a: &mut &'a i32, b: &mut &'a i32) {\n"
                    "    let tmp: &'a i32 = *a;\n"
                    "    *a = *b;\n"
                    "    *b = tmp;\n"
                    "}\n"
                    "fn bad_swap() -> i32 {\n"
                    "    let a: i32 = 1;\n"
                    "    var r1: &i32 = &a;\n"
                    "    {\n"
                    "        let b: i32 = 2;\n"
                    "        var r2: &i32 = &b;\n"
                    "        swap(&mut r1, &mut r2);\n"
                    "    }\n"
                    "    return *r1;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }

    /* 13. Returning `Option::take()` of local ref & `[&local; 2]` repeat */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad_take<'a>() -> Option<&'a i32> {\n"
                    "    let b: i32 = 42;\n"
                    "    var opt: Option<&i32> = Some(&b);\n"
                    "    return opt.take();\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad_repeat<'a>() -> [&'a i32; 2] {\n"
                    "    let b: i32 = 42;\n"
                    "    return [&b; 2];\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }
}

TEST(test_borrowck_ward01_positive_valid_deref_writes_and_outparams) {
    BorrowckFixture fx;
    fixture_run(
        &fx,
        "struct View<'a> {\n"
        "    data: &'a i32,\n"
        "}\n"
        "impl<'a> View<'a> {\n"
        "    fn compare(&mut self, other: &i32) -> bool {\n"
        "        return *self.data == *other;\n"
        "    }\n"
        "    fn update(&mut self, v: &'a i32) {\n"
        "        self.data = v;\n"
        "    }\n"
        "}\n"
        "fn set<'a>(p: &mut &'a i32, v: &'a i32) {\n"
        "    *p = v;\n"
        "}\n"
        "fn swap<'a>(a: &mut &'a i32, b: &mut &'a i32) {\n"
        "    let tmp: &'a i32 = *a;\n"
        "    *a = *b;\n"
        "    *b = tmp;\n"
        "}\n"
        "fn set_opt<'a>(p: &mut Option<&'a i32>, v: &'a i32) {\n"
        "    *p = Some(v);\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let a: i32 = 10;\n"
        "    let b: i32 = 32;\n"
        "    var r1: &i32 = &a;\n"
        "    var r2: &i32 = &b;\n"
        "    {\n"
        "        let q: &mut &i32 = &mut r1;\n"
        "        *q = &b;\n"
        "    }\n"
        "    set(&mut r1, &a);\n"
        "    swap(&mut r1, &mut r2);\n"
        "    var v: View = View { data: r1 };\n"
        "    {\n"
        "        let inner: i32 = 32;\n"
        "        if v.compare(&inner) {\n"
        "            v.update(&b);\n"
        "        }\n"
        "    }\n"
        "    var opt: Option<&i32> = None;\n"
        "    set_opt(&mut opt, &a);\n"
        "    return *v.data + *r2;\n"
        "}\n");
    ASSERT_TRUE(fx.ok);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);
}

TEST(test_borrowck_ward05_shared_reborrow_freezes_mut_ref) {
    /* 1. Local `&mut`: shared reborrow `&*r` must forbid `*r = 2` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad() -> i32 {\n"
                    "    var x: i32 = 1;\n"
                    "    let r: &mut i32 = &mut x;\n"
                    "    let s: &i32 = &*r;\n"
                    "    *r = 2;\n"
                    "    return *s;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0404");
        fixture_free(&fx);
    }

    /* 2. Parameter `&mut`: shared reborrow `&*r` must forbid `*r = 2` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad_param(r: &mut i32) -> i32 {\n"
                    "    let s: &i32 = &*r;\n"
                    "    *r = 2;\n"
                    "    return *s;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0404");
        fixture_free(&fx);
    }

    /* 3. Shared reborrow `&*r` followed by mutable reborrow `&mut *r` */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad_mut_reborrow(r: &mut i32) -> i32 {\n"
                    "    let s: &i32 = &*r;\n"
                    "    let m: &mut i32 = &mut *r;\n"
                    "    *m = 3;\n"
                    "    return *s;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0403");
        fixture_free(&fx);
    }

    /* 4. Mutable reborrow `&mut *r` followed by reading `*r` while active */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn bad_read_under_mut_reborrow(r: &mut i32) -> i32 {\n"
                    "    let m: &mut i32 = &mut *r;\n"
                    "    let y: i32 = *r;\n"
                    "    *m = 5;\n"
                    "    return y;\n"
                    "}\n");
        ASSERT_FALSE(fx.ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0403");
        fixture_free(&fx);
    }

    /* 5. Positive: scoped shared reborrow expires, multiple shared reborrows OK */
    {
        BorrowckFixture fx;
        fixture_run(&fx,
                    "fn ok(r: &mut i32) -> i32 {\n"
                    "    var sum: i32 = 0;\n"
                    "    {\n"
                    "        let s1: &i32 = &*r;\n"
                    "        let s2: &i32 = &*r;\n"
                    "        sum = *s1 + *s2;\n"
                    "    }\n"
                    "    *r = sum;\n"
                    "    return *r;\n"
                    "}\n");
        ASSERT_TRUE(fx.ok);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        fixture_free(&fx);
    }
}

int main(void) {
    RUN_TEST(test_borrowck_should_fail_use_after_move);
    RUN_TEST(test_borrowck_should_fail_move_in_if_branch_then_use);
    RUN_TEST(test_borrowck_should_fail_move_inside_while_loop);
    RUN_TEST(test_borrowck_should_fail_use_uninitialized_var);
    RUN_TEST(test_borrowck_should_fail_move_out_of_option_then_reuse);
    RUN_TEST(test_borrowck_positive_copy_reinit_and_match_ref_option);
    RUN_TEST(test_borrowck_should_fail_shared_and_mut_borrow_conflict);
    RUN_TEST(test_borrowck_should_fail_two_mut_borrows);
    RUN_TEST(test_borrowck_should_fail_mutate_while_borrowed);
    RUN_TEST(test_borrowck_should_fail_mut_borrow_of_let_and_write_shared_ref);
    RUN_TEST(test_borrowck_should_fail_move_while_borrowed);
    RUN_TEST(test_borrowck_positive_multiple_shared_and_sequential_mut_blocks);
    RUN_TEST(test_borrowck_should_fail_undeclared_lifetime_and_ambiguous_elision);
    RUN_TEST(test_borrowck_should_fail_return_ref_to_local_and_by_value_param);
    RUN_TEST(test_borrowck_should_fail_inner_borrow_escape_and_dangling_struct);
    RUN_TEST(test_borrowck_positive_lifetimes_longest_view_and_elision);
    RUN_TEST(test_borrowck_v02_for_ref_aliasing_and_release);
    RUN_TEST(test_borrowck_v02_should_fail_dangling_slices_and_aliasing);
    RUN_TEST(test_borrowck_v02_positive_slices_and_lifetimes);
    RUN_TEST(test_borrowck_explicit_array_literals_moves_aliasing_and_lifetimes);
    RUN_TEST(test_borrowck_ward01_should_fail_deref_write_and_outparam_escapes);
    RUN_TEST(test_borrowck_ward01_positive_valid_deref_writes_and_outparams);
    RUN_TEST(test_borrowck_ward05_shared_reborrow_freezes_mut_ref);
    return TEST_REPORT("borrowck");
}
