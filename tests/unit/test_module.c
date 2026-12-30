#include "test_harness.h"
#include "ward/arena.h"
#include "ward/borrowck.h"
#include "ward/codegen_c.h"
#include "ward/diag.h"
#include "ward/intern.h"
#include "ward/mir.h"
#include "ward/mir_drop.h"
#include "ward/module.h"
#include "ward/mono.h"
#include "ward/platform.h"
#include "ward/sema.h"

#include <stdio.h>
#include <string.h>

static bool write_text(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return false;
    }
    size_t len = strlen(content);
    bool ok = (len == 0 || fwrite(content, 1, len, f) == len);
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

typedef struct ModTestCtx {
    Arena arena;
    SourceMap sm;
    Interner interner;
    DiagBag diags;
} ModTestCtx;

static void ctx_init(ModTestCtx *c) {
    arena_init(&c->arena, 0);
    source_map_init(&c->sm, &c->arena);
    interner_init(&c->interner, &c->arena, 128);
    diag_bag_init(&c->diags, &c->arena);
}

static void ctx_free(ModTestCtx *c) { arena_free_all(&c->arena); }

static bool compile_to_c(const char *entry_path, char *c_out, size_t c_cap,
                         char *err_out, size_t err_cap) {
    ModTestCtx c;
    ctx_init(&c);
    if (c_out != NULL && c_cap > 0) {
        c_out[0] = '\0';
    }
    if (err_out != NULL && err_cap > 0) {
        err_out[0] = '\0';
    }

    AstModule *mod = module_load_root(entry_path, &c.sm, &c.arena, &c.interner,
                                      &c.diags);
    if (diag_has_errors(&c.diags) || mod == NULL) {
        if (err_out != NULL && err_cap > 0) {
            diag_format_all(&c.sm, &c.diags, err_out, err_cap);
        }
        ctx_free(&c);
        return false;
    }

    mod = mono_module(mod, &c.arena, &c.interner, &c.diags);
    if (diag_has_errors(&c.diags) || mod == NULL) {
        if (err_out != NULL && err_cap > 0) {
            diag_format_all(&c.sm, &c.diags, err_out, err_cap);
        }
        ctx_free(&c);
        return false;
    }

    SemaModule *sema = sema_check_module(mod, &c.arena, &c.interner, &c.diags);
    if (diag_has_errors(&c.diags) || sema == NULL) {
        if (err_out != NULL && err_cap > 0) {
            diag_format_all(&c.sm, &c.diags, err_out, err_cap);
        }
        ctx_free(&c);
        return false;
    }

    MirModule *mir = mir_lower_module(sema, &c.arena, &c.interner);
    if (mir == NULL || !borrowck_check_module(mir, &c.diags) ||
        diag_has_errors(&c.diags)) {
        if (err_out != NULL && err_cap > 0) {
            diag_format_all(&c.sm, &c.diags, err_out, err_cap);
        }
        ctx_free(&c);
        return false;
    }

    mir_drop_elaborate(mir, &c.interner);
    if (c_out != NULL && c_cap > 0) {
        (void)codegen_c_module(mir, c_out, c_cap);
    }

    ctx_free(&c);
    return true;
}

TEST(test_module_load_mangling_use_and_nested_mod_wd) {
    char tmp[512];
    ASSERT_EQ_INT(ward_plat_mkdtemp("ward_mod_ok_", tmp, sizeof(tmp)), 0);

    char sub_dir[544];
    (void)snprintf(sub_dir, sizeof(sub_dir), "%s/sub", tmp);
    ASSERT_EQ_INT(ward_plat_mkdir(sub_dir), 0);

    char p[640];
    /* a.wd defines private `helper` and public `compute` */
    (void)snprintf(p, sizeof(p), "%s/a.wd", tmp);
    ASSERT_TRUE(write_text(
        p,
        "fn helper(x: i32) -> i32 { return x + 10; }\n"
        "pub fn compute(x: i32) -> i32 { return helper(x); }\n"));

    /* b.wd ALSO defines private `helper` (same name, no collision!) and pub struct */
    (void)snprintf(p, sizeof(p), "%s/b.wd", tmp);
    ASSERT_TRUE(write_text(
        p,
        "fn helper(x: i32) -> i32 { return x * 2; }\n"
        "pub struct Pair { pub a: i32, b: i32 }\n"
        "impl Pair {\n"
        "    pub fn new(a: i32, b: i32) -> Pair { return Pair { a: a, b: b }; }\n"
        "    pub fn sum(&self) -> i32 { return helper(self.a) + self.b; }\n"
        "}\n"));

    /* sub/mod.wd resolves `mod sub;` via sub/mod.wd and re-exports */
    (void)snprintf(p, sizeof(p), "%s/mod.wd", sub_dir);
    ASSERT_TRUE(write_text(
        p,
        "pub const BONUS: i32 = 5;\n"
        "pub fn double(x: i32) -> i32 { return x * 2; }\n"));

    /* main.wd uses all three modules */
    char main_p[640];
    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", tmp);
    ASSERT_TRUE(write_text(
        main_p,
        "mod a;\n"
        "mod b;\n"
        "mod sub;\n"
        "use a::compute;\n"
        "use b::Pair;\n"
        "use sub::{BONUS, double};\n"
        "fn main() -> i32 {\n"
        "    let p: Pair = Pair::new(3, 4);\n"
        "    return compute(1) + p.sum() + p.a + double(BONUS);\n"
        "}\n"));

    char c_buf[16384];
    char err_buf[4096];
    bool ok = compile_to_c(main_p, c_buf, sizeof(c_buf), err_buf, sizeof(err_buf));
    if (!ok) {
        fprintf(stderr, "compile_to_c failed:\n%s\n", err_buf);
    }
    ASSERT_TRUE(ok);
    ASSERT_STR_CONTAINS(c_buf, "ward_a__helper");
    ASSERT_STR_CONTAINS(c_buf, "ward_a__compute");
    ASSERT_STR_CONTAINS(c_buf, "ward_b__helper");
    ASSERT_STR_CONTAINS(c_buf, "ward_sub__double");
    ASSERT_STR_CONTAINS(c_buf, "ward_main");

    (void)ward_plat_rm_rf(tmp);
}

TEST(test_module_should_fail_private_item_access) {
    char tmp[512];
    ASSERT_EQ_INT(ward_plat_mkdtemp("ward_mod_priv_", tmp, sizeof(tmp)), 0);

    char p[640];
    (void)snprintf(p, sizeof(p), "%s/secret.wd", tmp);
    ASSERT_TRUE(write_text(
        p,
        "fn hidden() -> i32 { return 99; }\n"
        "pub fn visible() -> i32 { return hidden(); }\n"));

    char main_p[640];
    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", tmp);
    ASSERT_TRUE(write_text(
        main_p,
        "mod secret;\n"
        "use secret::hidden;\n"
        "fn main() -> i32 { return hidden(); }\n"));

    char err_buf[4096];
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0311");
    ASSERT_STR_CONTAINS(err_buf, "private");

    /* Also test qualified path access `secret::hidden()` */
    ASSERT_TRUE(write_text(
        main_p,
        "mod secret;\n"
        "fn main() -> i32 { return secret::hidden(); }\n"));

    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0311");

    (void)ward_plat_rm_rf(tmp);
}

TEST(test_module_should_fail_private_field_and_method) {
    char tmp[512];
    ASSERT_EQ_INT(ward_plat_mkdtemp("ward_mod_fld_", tmp, sizeof(tmp)), 0);

    char p[640];
    (void)snprintf(p, sizeof(p), "%s/vault.wd", tmp);
    ASSERT_TRUE(write_text(
        p,
        "pub struct Vault {\n"
        "    pub label: i32,\n"
        "    code: i32,\n"
        "}\n"
        "impl Vault {\n"
        "    pub fn create(c: i32) -> Vault { return Vault { label: 1, code: c }; }\n"
        "    fn leak(&self) -> i32 { return self.code; }\n"
        "}\n"));

    char main_p[640];
    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", tmp);

    /* Case 1: reading private field */
    ASSERT_TRUE(write_text(
        main_p,
        "mod vault;\n"
        "use vault::Vault;\n"
        "fn main() -> i32 {\n"
        "    let v: Vault = Vault::create(7);\n"
        "    return v.code;\n"
        "}\n"));
    char err_buf[4096];
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0311");

    /* Case 2: constructing struct with private field */
    ASSERT_TRUE(write_text(
        main_p,
        "mod vault;\n"
        "use vault::Vault;\n"
        "fn main() -> i32 {\n"
        "    let v: Vault = Vault { label: 1, code: 7 };\n"
        "    return v.label;\n"
        "}\n"));
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0311");

    /* Case 3: calling private method */
    ASSERT_TRUE(write_text(
        main_p,
        "mod vault;\n"
        "use vault::Vault;\n"
        "fn main() -> i32 {\n"
        "    let v: Vault = Vault::create(7);\n"
        "    return v.leak();\n"
        "}\n"));
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0311");

    (void)ward_plat_rm_rf(tmp);
}

TEST(test_module_should_fail_missing_and_circular) {
    char tmp[512];
    ASSERT_EQ_INT(ward_plat_mkdtemp("ward_mod_err_", tmp, sizeof(tmp)), 0);

    char main_p[640];
    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", tmp);
    ASSERT_TRUE(write_text(
        main_p,
        "mod nonexistent;\n"
        "fn main() -> i32 { return 0; }\n"));

    char err_buf[4096];
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0312");

    /* Circular: main -> a -> b -> a */
    char a_p[640], b_p[640];
    (void)snprintf(a_p, sizeof(a_p), "%s/a.wd", tmp);
    (void)snprintf(b_p, sizeof(b_p), "%s/b.wd", tmp);
    ASSERT_TRUE(write_text(main_p, "mod a;\nfn main() -> i32 { return 0; }\n"));
    ASSERT_TRUE(write_text(a_p, "mod b;\npub fn fa() -> i32 { return 1; }\n"));
    ASSERT_TRUE(write_text(b_p, "mod a;\npub fn fb() -> i32 { return 2; }\n"));

    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0312");
    ASSERT_STR_CONTAINS(err_buf, "circular");

    (void)ward_plat_rm_rf(tmp);
}

TEST(test_module_comptime_generic_struct_visibility_and_extern_dedup) {
    char tmp[512];
    ASSERT_EQ_INT(ward_plat_mkdtemp("ward_mod_ct_", tmp, sizeof(tmp)), 0);

    char p[640];
    (void)snprintf(p, sizeof(p), "%s/box.wd", tmp);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "pub fn Boxed(comptime T: type) -> type {\n"
        "    return struct {\n"
        "        inner: T,\n"
        "        pub fn make(v: T) -> Self { return Self { inner: v }; }\n"
        "        pub fn get(&self) -> T { return self.inner; }\n"
        "        fn secret(&self) -> T { return self.inner; }\n"
        "    };\n"
        "}\n"));

    char main_p[640];
    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", tmp);
    /* Valid: calling pub make & pub get + duplicate extern "C" fn puts */
    ASSERT_TRUE(write_text(
        main_p,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "mod box;\n"
        "use box::Boxed;\n"
        "fn main() -> i32 {\n"
        "    let B = Boxed(i32);\n"
        "    let b: Boxed(i32) = B::make(42);\n"
        "    return b.get();\n"
        "}\n"));

    char c_buf[16384];
    char err_buf[4096];
    bool ok = compile_to_c(main_p, c_buf, sizeof(c_buf), err_buf, sizeof(err_buf));
    if (!ok) {
        fprintf(stderr, "comptime generic struct mod test failed:\n%s\n", err_buf);
    }
    ASSERT_TRUE(ok);

    /* Invalid: accessing private field `b.inner` on comptime-generated struct */
    ASSERT_TRUE(write_text(
        main_p,
        "mod box;\n"
        "use box::Boxed;\n"
        "fn main() -> i32 {\n"
        "    let B = Boxed(i32);\n"
        "    let b: Boxed(i32) = B::make(42);\n"
        "    return b.inner;\n"
        "}\n"));
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0311");

    /* Invalid: calling private method `b.secret()` on comptime-generated struct */
    ASSERT_TRUE(write_text(
        main_p,
        "mod box;\n"
        "use box::Boxed;\n"
        "fn main() -> i32 {\n"
        "    let B = Boxed(i32);\n"
        "    let b: Boxed(i32) = B::make(42);\n"
        "    return b.secret();\n"
        "}\n"));
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0311");

    (void)ward_plat_rm_rf(tmp);
}

TEST(test_module_reexport_private_submodule_traits_and_enums) {
    char tmp[512];
    ASSERT_EQ_INT(ward_plat_mkdtemp("ward_mod_re_", tmp, sizeof(tmp)), 0);

    char pkg_dir[544];
    (void)snprintf(pkg_dir, sizeof(pkg_dir), "%s/pkg", tmp);
    ASSERT_EQ_INT(ward_plat_mkdir(pkg_dir), 0);

    char p[640];
    /* pkg/inner.wd: private submodule with public trait + enum */
    (void)snprintf(p, sizeof(p), "%s/inner.wd", pkg_dir);
    ASSERT_TRUE(write_text(
        p,
        "pub trait Score { fn score(&self) -> i32; }\n"
        "pub enum Grade { Pass(i32), Fail }\n"
        "pub fn eval(g: Grade) -> i32 {\n"
        "    return match g {\n"
        "        Grade::Pass(v) => v,\n"
        "        Grade::Fail => 0,\n"
        "    };\n"
        "}\n"));

    /* pkg/mod.wd: `mod inner;` is private, but re-exports Score, Grade, eval */
    (void)snprintf(p, sizeof(p), "%s/mod.wd", pkg_dir);
    ASSERT_TRUE(write_text(
        p,
        "mod inner;\n"
        "pub use inner::{Score, Grade, eval};\n"));

    /* main.wd: uses re-exported trait + enum + fn */
    char main_p[640];
    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", tmp);
    ASSERT_TRUE(write_text(
        main_p,
        "mod pkg;\n"
        "use pkg::{Score, Grade, eval};\n"
        "struct Player { pts: i32 }\n"
        "impl Score for Player {\n"
        "    fn score(&self) -> i32 { return self.pts; }\n"
        "}\n"
        "fn read_dyn(s: &dyn Score) -> i32 { return s.score(); }\n"
        "fn main() -> i32 {\n"
        "    let pl: Player = Player { pts: 30 };\n"
        "    let g: Grade = Grade::Pass(12);\n"
        "    return read_dyn(&pl) + eval(g);\n"
        "}\n"));

    char err_buf[4096];
    bool ok = compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf));
    if (!ok) {
        fprintf(stderr, "reexport/trait/enum test failed:\n%s\n", err_buf);
    }
    ASSERT_TRUE(ok);

    /* Accessing private submodule `pkg::inner::eval` directly must fail E0311 */
    ASSERT_TRUE(write_text(
        main_p,
        "mod pkg;\n"
        "use pkg::inner::eval;\n"
        "fn main() -> i32 { return 0; }\n"));
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0311");

    (void)ward_plat_rm_rf(tmp);
}

TEST(test_module_scroll_root_prefix_and_reject_crate) {
    char tmp[512];
    ASSERT_EQ_INT(ward_plat_mkdtemp("ward_mod_scr_", tmp, sizeof(tmp)), 0);

    char sub_dir[544];
    (void)snprintf(sub_dir, sizeof(sub_dir), "%s/sub", tmp);
    ASSERT_EQ_INT(ward_plat_mkdir(sub_dir), 0);

    char p[640];
    /* util.wd: sibling module */
    (void)snprintf(p, sizeof(p), "%s/util.wd", tmp);
    ASSERT_TRUE(write_text(
        p,
        "fn secret() -> i32 { return 99; }\n"
        "pub fn add(a: i32, b: i32) -> i32 { return a + b; }\n"));

    /* sub/mod.wd: imports via `scroll::` and calls `scroll::ROOT_BIAS` */
    char sub_p[640];
    (void)snprintf(sub_p, sizeof(sub_p), "%s/mod.wd", sub_dir);
    ASSERT_TRUE(write_text(
        sub_p,
        "use scroll::util::add;\n"
        "pub fn run(x: i32) -> i32 {\n"
        "    return add(x, scroll::ROOT_BIAS);\n"
        "}\n"));

    /* main.wd */
    char main_p[640];
    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", tmp);
    ASSERT_TRUE(write_text(
        main_p,
        "mod util;\n"
        "mod sub;\n"
        "pub const ROOT_BIAS: i32 = 10;\n"
        "fn main() -> i32 {\n"
        "    return sub::run(32);\n"
        "}\n"));

    char err_buf[4096];
    bool ok = compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf));
    if (!ok) {
        fprintf(stderr, "scroll:: prefix test failed:\n%s\n", err_buf);
    }
    ASSERT_TRUE(ok);

    /* `crate::` must NOT be recognized as root prefix (must fail E0302) */
    ASSERT_TRUE(write_text(
        sub_p,
        "use crate::util::add;\n"
        "pub fn run(x: i32) -> i32 { return add(x, 1); }\n"));
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0302");

    /* Sibling private item via `scroll::util::secret` must still fail E0311 */
    ASSERT_TRUE(write_text(
        sub_p,
        "use scroll::util::secret;\n"
        "pub fn run(x: i32) -> i32 { return x + secret(); }\n"));
    ASSERT_FALSE(compile_to_c(main_p, NULL, 0, err_buf, sizeof(err_buf)));
    ASSERT_STR_CONTAINS(err_buf, "E0311");

    (void)ward_plat_rm_rf(tmp);
}

int main(void) {
    RUN_TEST(test_module_load_mangling_use_and_nested_mod_wd);
    RUN_TEST(test_module_should_fail_private_item_access);
    RUN_TEST(test_module_should_fail_private_field_and_method);
    RUN_TEST(test_module_should_fail_missing_and_circular);
    RUN_TEST(test_module_comptime_generic_struct_visibility_and_extern_dedup);
    RUN_TEST(test_module_reexport_private_submodule_traits_and_enums);
    RUN_TEST(test_module_scroll_root_prefix_and_reject_crate);
    return TEST_REPORT("module");
}
