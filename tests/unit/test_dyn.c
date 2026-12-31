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

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct DynFixture {
    Arena arena;
    SourceMap sm;
    Interner interner;
    DiagBag diags;
    AstModule *ast;
    SemaModule *sema;
    MirModule *mir;
    bool sema_ok;
    bool borrowck_ok;
    bool ok;
} DynFixture;

static void fixture_run(DynFixture *fx, const char *src) {
    memset(fx, 0, sizeof(*fx));
    arena_init(&fx->arena, 0);
    source_map_init(&fx->sm, &fx->arena);
    interner_init(&fx->interner, &fx->arena, 128);
    diag_bag_init(&fx->diags, &fx->arena);

    FileId fid = source_map_add(&fx->sm, "dyn.wd", src, strlen(src));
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

static void fixture_free(DynFixture *fx) { arena_free_all(&fx->arena); }

static int compile_strict_and_exec_mir(const MirModule *mir, char *c_buf,
                                       size_t c_buf_size) {
    (void)codegen_c_module(mir, c_buf, c_buf_size);

    char dir_tmpl[] = "/tmp/ward_dyn_test_XXXXXX";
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

    pid_t pid = fork();
    if (pid == 0) {
        char *const argv[] = {(char *)"cc",
                              (char *)"-std=c11",
                              (char *)"-Wall",
                              (char *)"-Wextra",
                              (char *)"-Werror",
                              (char *)"-Wpedantic",
                              (char *)"-fsanitize=address,undefined",
                              (char *)"-fno-sanitize-recover=all",
                              (char *)"-o",
                              bin_path,
                              c_path,
                              NULL};
        execvp("cc", argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            break;
        }
    }
    (void)unlink(c_path);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "strict cc failed on generated C:\n%s\n", c_buf);
        (void)rmdir(tmp_dir);
        return -1;
    }

    int exit_code = -1;
    (void)ward_exec_binary(bin_path, &exit_code);
    (void)unlink(bin_path);
    (void)rmdir(tmp_dir);
    return exit_code;
}

TEST(test_dyn_vtable_layout_and_dispatch_golden) {
    DynFixture fx;
    fixture_run(
        &fx,
        "trait Formatter {\n"
        "    fn format(self: &Self) -> i32;\n"
        "    fn bump(self: &mut Self, delta: i32) -> i32;\n"
        "}\n"
        "struct Alpha { x: i32 }\n"
        "impl Alpha {\n"
        "    fn drop(self: &mut Self) {}\n"
        "}\n"
        "struct Beta { y: i32 }\n"
        "impl Formatter for Alpha {\n"
        "    fn format(self: &Self) -> i32 { return self.x; }\n"
        "    fn bump(self: &mut Self, delta: i32) -> i32 {\n"
        "        self.x = self.x + delta;\n"
        "        return self.x;\n"
        "    }\n"
        "}\n"
        "impl Formatter for Beta {\n"
        "    fn format(self: &Self) -> i32 { return self.y * 2; }\n"
        "    fn bump(self: &mut Self, delta: i32) -> i32 {\n"
        "        self.y = self.y + delta;\n"
        "        return self.y * 2;\n"
        "    }\n"
        "}\n"
        "fn render(f: &dyn Formatter) -> i32 {\n"
        "    return f.format();\n"
        "}\n"
        "fn bump_twice(f: &mut dyn Formatter, d: i32) -> i32 {\n"
        "    let a: i32 = f.bump(d);\n"
        "    let b: i32 = f.bump(d);\n"
        "    return a + b;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var a: Alpha = Alpha { x: 10 };\n"
        "    var b: Beta = Beta { y: 4 };\n"
        "    let r1: i32 = render(&a);\n"         /* 10 */
        "    let r2: i32 = render(&b);\n"         /* 8 */
        "    let r3: i32 = bump_twice(&mut b, 1);\n" /* 10 + 12 = 22 */
        "    let d: &dyn Formatter = &mut a;\n"   /* &mut T -> &dyn Trait */
        "    let r4: i32 = d.format();\n"         /* 10 */
        "    return r1 + r2 + r3 + r4 - 8;\n"     /* 10+8+22+10-8 = 42 */
        "}\n");

    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(fx.ok);

    char c_buf[32768];
    int rc = compile_strict_and_exec_mir(fx.mir, c_buf, sizeof(c_buf));

    /* Golden checks on VTable struct, static instances, and indirect calls */
    ASSERT_STR_CONTAINS(c_buf, "typedef struct ward_VTable_Formatter");
    ASSERT_STR_CONTAINS(c_buf, "size_t size;");
    ASSERT_STR_CONTAINS(c_buf, "size_t align;");
    ASSERT_STR_CONTAINS(c_buf, "void (*drop_in_place)(void *);");
    ASSERT_STR_CONTAINS(c_buf, "const ward_VTable_Formatter *vtable;");
    ASSERT_STR_CONTAINS(c_buf, "ward_vtable_Formatter__Alpha");
    ASSERT_STR_CONTAINS(c_buf, "ward_vtable_Formatter__Beta");
    ASSERT_STR_CONTAINS(c_buf, ".vtable->format(");
    ASSERT_STR_CONTAINS(c_buf, ".vtable->bump(");
    ASSERT_STR_CONTAINS(c_buf, "ward_Alpha__drop(");
    ASSERT_EQ_INT(rc, 42);

    fixture_free(&fx);
}

TEST(test_dyn_should_fail_unimplemented_trait_and_mut_coercion) {
    /* 1. Coercing type that does NOT implement Formatter to &dyn Formatter */
    {
        DynFixture fx;
        fixture_run(
            &fx,
            "trait Formatter { fn format(self: &Self) -> i32; }\n"
            "struct Plain { x: i32 }\n"
            "fn render(f: &dyn Formatter) -> i32 { return f.format(); }\n"
            "fn main() -> i32 {\n"
            "    let p: Plain = Plain { x: 1 };\n"
            "    return render(&p);\n"
            "}\n");
        ASSERT_FALSE(fx.sema_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0304");
        fixture_free(&fx);
    }

    /* 2. Coercing shared &Alpha to &mut dyn Formatter must fail E0304 */
    {
        DynFixture fx;
        fixture_run(
            &fx,
            "trait Formatter { fn bump(self: &mut Self) -> i32; }\n"
            "struct Alpha { x: i32 }\n"
            "impl Formatter for Alpha {\n"
            "    fn bump(self: &mut Self) -> i32 { return self.x; }\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    var a: Alpha = Alpha { x: 1 };\n"
            "    let d: &mut dyn Formatter = &a;\n"
            "    return d.bump();\n"
            "}\n");
        ASSERT_FALSE(fx.sema_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0304");
        fixture_free(&fx);
    }

    /* 3. Calling &mut Self method through shared &dyn Formatter must fail E0305 */
    {
        DynFixture fx;
        fixture_run(
            &fx,
            "trait Formatter { fn bump(self: &mut Self) -> i32; }\n"
            "fn bad(f: &dyn Formatter) -> i32 {\n"
            "    return f.bump();\n"
            "}\n");
        ASSERT_FALSE(fx.sema_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0305");
        fixture_free(&fx);
    }
}

TEST(test_dyn_should_fail_borrowck_aliasing_and_dangling) {
    /* 1. Aliasing: &mut dyn Formatter active while taking &a -> E0403 */
    {
        DynFixture fx;
        fixture_run(
            &fx,
            "trait Formatter { fn format(self: &Self) -> i32; }\n"
            "struct Alpha { x: i32 }\n"
            "impl Formatter for Alpha {\n"
            "    fn format(self: &Self) -> i32 { return self.x; }\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    var a: Alpha = Alpha { x: 1 };\n"
            "    let d: &mut dyn Formatter = &mut a;\n"
            "    let r: &Alpha = &a;\n"
            "    return d.format() + r.x;\n"
            "}\n");
        ASSERT_TRUE(fx.sema_ok);
        ASSERT_FALSE(fx.borrowck_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0403");
        fixture_free(&fx);
    }

    /* 2. Mutating `a` while &dyn Formatter borrows it -> E0404 */
    {
        DynFixture fx;
        fixture_run(
            &fx,
            "trait Formatter { fn format(self: &Self) -> i32; }\n"
            "struct Alpha { x: i32 }\n"
            "impl Formatter for Alpha {\n"
            "    fn format(self: &Self) -> i32 { return self.x; }\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    var a: Alpha = Alpha { x: 1 };\n"
            "    let d: &dyn Formatter = &a;\n"
            "    a.x = 2;\n"
            "    return d.format();\n"
            "}\n");
        ASSERT_TRUE(fx.sema_ok);
        ASSERT_FALSE(fx.borrowck_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0404");
        fixture_free(&fx);
    }

    /* 3. Returning &dyn Formatter to stack local -> E0405 */
    {
        DynFixture fx;
        fixture_run(
            &fx,
            "trait Formatter { fn format(self: &Self) -> i32; }\n"
            "struct Alpha { x: i32 }\n"
            "impl Formatter for Alpha {\n"
            "    fn format(self: &Self) -> i32 { return self.x; }\n"
            "}\n"
            "fn dangle() -> &dyn Formatter {\n"
            "    let a: Alpha = Alpha { x: 1 };\n"
            "    return &a;\n"
            "}\n");
        ASSERT_TRUE(fx.sema_ok);
        ASSERT_FALSE(fx.borrowck_ok);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0405");
        fixture_free(&fx);
    }
}

TEST(test_dyn_enum_vtable_and_drop_in_place_golden) {
    DynFixture fx;
    fixture_run(
        &fx,
        "trait Measure {\n"
        "    fn value(self: &Self) -> i32;\n"
        "    fn clear(self: &mut Self);\n"
        "}\n"
        "enum Token {\n"
        "    Eof,\n"
        "    Num(i32)\n"
        "}\n"
        "impl Token {\n"
        "    fn drop(self: &mut Self) { let _ = self; }\n"
        "}\n"
        "impl Measure for Token {\n"
        "    fn value(self: &Self) -> i32 {\n"
        "        return match self {\n"
        "            Self::Eof => 0,\n"
        "            Self::Num(n) => *n,\n"
        "        };\n"
        "    }\n"
        "    fn clear(self: &mut Self) {\n"
        "        *self = Self::Eof;\n"
        "    }\n"
        "}\n"
        "fn inspect(m: &dyn Measure) -> i32 {\n"
        "    return m.value();\n"
        "}\n"
        "fn wipe(m: &mut dyn Measure) {\n"
        "    m.clear();\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var t: Token = Token::Num(42);\n"
        "    let v: i32 = inspect(&t);\n"
        "    wipe(&mut t);\n"
        "    return v + inspect(&t);\n"
        "}\n");

    ASSERT_TRUE(fx.sema_ok);
    ASSERT_TRUE(fx.borrowck_ok);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_NOT_NULL(fx.mir);

    char c_buf[16384];
    size_t n = codegen_c_module(fx.mir, c_buf, sizeof(c_buf));
    ASSERT_TRUE(n > 0);

    ASSERT_STR_CONTAINS(c_buf, "ward_vtable_drop_Measure__Token(void *_p)");
    ASSERT_STR_CONTAINS(c_buf, "ward_Token__drop((ward_enum_Token *)_p);");
    ASSERT_STR_CONTAINS(c_buf, "ward_vtable_Measure__Token");

    fixture_free(&fx);
}

int main(void) {
    RUN_TEST(test_dyn_vtable_layout_and_dispatch_golden);
    RUN_TEST(test_dyn_should_fail_unimplemented_trait_and_mut_coercion);
    RUN_TEST(test_dyn_should_fail_borrowck_aliasing_and_dangling);
    RUN_TEST(test_dyn_enum_vtable_and_drop_in_place_golden);
    return TEST_REPORT("dyn");
}
