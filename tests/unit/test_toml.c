#include "test_harness.h"
#include "ward/arena.h"
#include "ward/borrowck.h"
#include "ward/codegen_c.h"
#include "ward/comptime.h"
#include "ward/diag.h"
#include "ward/driver.h"
#include "ward/intern.h"
#include "ward/manifest.h"
#include "ward/mir.h"
#include "ward/mir_drop.h"
#include "ward/mono.h"
#include "ward/parser.h"
#include "ward/sema.h"
#include "ward/toml.h"

#include <string.h>

typedef struct TomlFixture {
    Arena arena;
    SourceMap sm;
    DiagBag diags;
    FileId fid;
} TomlFixture;

static void fx_init(TomlFixture *fx, const char *src) {
    memset(fx, 0, sizeof(*fx));
    arena_init(&fx->arena, 0);
    source_map_init(&fx->sm, &fx->arena);
    diag_bag_init(&fx->diags, &fx->arena);
    fx->fid = source_map_add(&fx->sm, "scroll.toml", src, strlen(src));
}

static void fx_free(TomlFixture *fx) { arena_free_all(&fx->arena); }

TEST(test_toml_basic_sections_arrays_and_inline_tables) {
    TomlFixture fx;
    fx_init(&fx,
            "# Ward scroll manifest\n"
            "[scroll]\n"
            "name = \"demo\"\n"
            "version = \"0.1.0\"\n"
            "\n"
            "[dependencies]\n"
            "math = { path = \"../math\" }\n"
            "\n"
            "[features]\n"
            "fast = true\n"
            "debug = false\n"
            "\n"
            "[c-dependencies.chelper]\n"
            "sources = [\n"
            "    \"csrc/helper.c\",\n"
            "]\n"
            "include = [\"csrc/include\"]\n"
            "defines = [\"USE_FAST=1\"]\n"
            "link = [\"m\"]\n");

    TomlTable *root = toml_parse(fx.fid, &fx.sm, &fx.arena, &fx.diags);
    ASSERT_NOT_NULL(root);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    const TomlTable *scroll = toml_table_get_table(root, "scroll");
    ASSERT_NOT_NULL(scroll);
    ASSERT_STREQ(toml_table_get_str(scroll, "name"), "demo");
    ASSERT_STREQ(toml_table_get_str(scroll, "version"), "0.1.0");

    const TomlTable *deps = toml_table_get_table(root, "dependencies");
    ASSERT_NOT_NULL(deps);
    const TomlTable *math = toml_table_get_table(deps, "math");
    ASSERT_NOT_NULL(math);
    ASSERT_STREQ(toml_table_get_str(math, "path"), "../math");

    const TomlTable *feats = toml_table_get_table(root, "features");
    ASSERT_NOT_NULL(feats);
    const TomlVal *fv = toml_table_get(feats, "fast");
    ASSERT_NOT_NULL(fv);
    ASSERT_EQ_INT(fv->kind, TOML_BOOL);
    ASSERT_TRUE(fv->as.bool_val);

    const TomlTable *cdeps = toml_table_get_table(root, "c-dependencies");
    ASSERT_NOT_NULL(cdeps);
    const TomlTable *chelper = toml_table_get_table(cdeps, "chelper");
    ASSERT_NOT_NULL(chelper);
    const TomlVal *srcs = toml_table_get(chelper, "sources");
    ASSERT_NOT_NULL(srcs);
    ASSERT_EQ_INT(srcs->kind, TOML_ARRAY);
    ASSERT_EQ_SIZE(srcs->as.array.count, 1);
    ASSERT_STREQ(srcs->as.array.items[0]->as.str, "csrc/helper.c");

    fx_free(&fx);
}

TEST(test_toml_malformed_diagnostics) {
    /* Unterminated section header */
    {
        TomlFixture fx;
        fx_init(&fx, "[scroll\nname = \"a\"\n");
        TomlTable *root = toml_parse(fx.fid, &fx.sm, &fx.arena, &fx.diags);
        ASSERT_NULL(root);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0601");
        fx_free(&fx);
    }

    /* Missing '=' */
    {
        TomlFixture fx;
        fx_init(&fx, "[scroll]\nname \"a\"\n");
        TomlTable *root = toml_parse(fx.fid, &fx.sm, &fx.arena, &fx.diags);
        ASSERT_NULL(root);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0601");
        fx_free(&fx);
    }

    /* Unterminated string */
    {
        TomlFixture fx;
        fx_init(&fx, "[scroll]\nname = \"unterminated\n");
        TomlTable *root = toml_parse(fx.fid, &fx.sm, &fx.arena, &fx.diags);
        ASSERT_NULL(root);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0601");
        fx_free(&fx);
    }

    /* Unterminated array */
    {
        TomlFixture fx;
        fx_init(&fx, "[c-dependencies]\nsources = [\"a.c\"\n");
        TomlTable *root = toml_parse(fx.fid, &fx.sm, &fx.arena, &fx.diags);
        ASSERT_NULL(root);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0601");
        fx_free(&fx);
    }
}

TEST(test_manifest_scroll_deps_features_and_c_deps) {
    TomlFixture fx;
    fx_init(&fx,
            "[scroll]\n"
            "name = \"app\"\n"
            "version = \"0.2.0\"\n"
            "entry = \"src/main.wd\"\n"
            "\n"
            "[dependencies]\n"
            "util = { path = \"../util\" }\n"
            "\n"
            "[features]\n"
            "fast = true\n"
            "slow = false\n"
            "\n"
            "[c-dependencies]\n"
            "sources = [\"vendor/calc.c\"]\n"
            "include = [\"vendor/inc\"]\n"
            "defines = [\"CALC_SCALE=2\"]\n"
            "link = [\"m\"]\n");

    ScrollManifest *m =
        scroll_manifest_parse(fx.fid, &fx.sm, "/work/app", &fx.arena, &fx.diags);
    ASSERT_NOT_NULL(m);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(m->name, "app");
    ASSERT_STREQ(m->version, "0.2.0");
    ASSERT_STREQ(m->entry, "/work/app/src/main.wd");

    ASSERT_EQ_SIZE(m->dep_count, 1);
    ASSERT_STREQ(m->deps[0].name, "util");
    ASSERT_STREQ(m->deps[0].path, "/work/app/../util");

    ASSERT_TRUE(scroll_manifest_has_feature(m, "fast"));
    ASSERT_FALSE(scroll_manifest_has_feature(m, "slow"));
    ASSERT_FALSE(scroll_manifest_has_feature(m, "nonexistent"));

    size_t feat_cnt = 0;
    const char *const *feats =
        scroll_manifest_enabled_features(m, &fx.arena, &feat_cnt);
    ASSERT_EQ_SIZE(feat_cnt, 1);
    ASSERT_STREQ(feats[0], "fast");

    ASSERT_EQ_SIZE(m->c_dep_count, 1);
    ASSERT_EQ_SIZE(m->c_deps[0].source_count, 1);
    ASSERT_STREQ(m->c_deps[0].sources[0], "/work/app/vendor/calc.c");
    ASSERT_EQ_SIZE(m->c_deps[0].include_count, 1);
    ASSERT_STREQ(m->c_deps[0].includes[0], "/work/app/vendor/inc");
    ASSERT_EQ_SIZE(m->c_deps[0].define_count, 1);
    ASSERT_STREQ(m->c_deps[0].defines[0], "CALC_SCALE=2");
    ASSERT_EQ_SIZE(m->c_deps[0].link_count, 1);
    ASSERT_STREQ(m->c_deps[0].links[0], "m");

    fx_free(&fx);
}

TEST(test_manifest_missing_scroll_name_should_fail) {
    TomlFixture fx;
    fx_init(&fx, "[features]\nfast = true\n");
    ScrollManifest *m =
        scroll_manifest_parse(fx.fid, &fx.sm, "/work/app", &fx.arena, &fx.diags);
    ASSERT_NULL(m);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_STREQ(fx.diags.items[0].code, "E0602");
    fx_free(&fx);
}

TEST(test_manifest_virtual_workspace) {
    TomlFixture fx;
    fx_init(&fx,
            "[workspace]\n"
            "members = [\n"
            "    \"libs/math\",\n"
            "    \"apps/cli\",\n"
            "]\n");

    ScrollManifest *m =
        scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws", &fx.arena, &fx.diags);
    ASSERT_NOT_NULL(m);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(m->is_workspace);
    ASSERT_FALSE(m->has_scroll);
    ASSERT_NULL(m->name);
    ASSERT_NULL(m->entry);
    ASSERT_EQ_SIZE(m->workspace_member_count, 2);
    ASSERT_STREQ(m->workspace_members[0], "/work/ws/libs/math");
    ASSERT_STREQ(m->workspace_members[1], "/work/ws/apps/cli");
    fx_free(&fx);
}

TEST(test_manifest_hybrid_scroll_and_workspace) {
    TomlFixture fx;
    fx_init(&fx,
            "[scroll]\n"
            "name = \"root_app\"\n"
            "version = \"0.2.0\"\n"
            "\n"
            "[workspace]\n"
            "members = [\"sub_a\", \"sub_b\"]\n");

    ScrollManifest *m =
        scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws", &fx.arena, &fx.diags);
    ASSERT_NOT_NULL(m);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    ASSERT_TRUE(m->has_scroll);
    ASSERT_TRUE(m->is_workspace);
    ASSERT_STREQ(m->name, "root_app");
    ASSERT_STREQ(m->version, "0.2.0");
    ASSERT_EQ_SIZE(m->workspace_member_count, 2);
    ASSERT_STREQ(m->workspace_members[0], "/work/ws/sub_a");
    ASSERT_STREQ(m->workspace_members[1], "/work/ws/sub_b");
    fx_free(&fx);
}

TEST(test_manifest_workspace_validation_errors) {
    /* Missing `members` in [workspace] */
    {
        TomlFixture fx;
        fx_init(&fx, "[workspace]\n");
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws",
                                                  &fx.arena, &fx.diags);
        ASSERT_NULL(m);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0602");
        fx_free(&fx);
    }

    /* Non-array `members` */
    {
        TomlFixture fx;
        fx_init(&fx, "[workspace]\nmembers = \"app\"\n");
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws",
                                                  &fx.arena, &fx.diags);
        ASSERT_NULL(m);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0602");
        fx_free(&fx);
    }

    /* Non-string element in `members` */
    {
        TomlFixture fx;
        fx_init(&fx, "[workspace]\nmembers = [\"app\", 42]\n");
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws",
                                                  &fx.arena, &fx.diags);
        ASSERT_NULL(m);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0602");
        fx_free(&fx);
    }

    /* Empty string element in `members` */
    {
        TomlFixture fx;
        fx_init(&fx, "[workspace]\nmembers = [\"\"]\n");
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws",
                                                  &fx.arena, &fx.diags);
        ASSERT_NULL(m);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0602");
        fx_free(&fx);
    }

    /* Virtual workspace with package-only [dependencies] */
    {
        TomlFixture fx;
        fx_init(&fx,
                "[workspace]\n"
                "members = [\"app\"]\n"
                "[dependencies]\n"
                "foo = { path = \"../foo\" }\n");
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws",
                                                  &fx.arena, &fx.diags);
        ASSERT_NULL(m);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0602");
        fx_free(&fx);
    }

    /* Empty `members = []` is allowed */
    {
        TomlFixture fx;
        fx_init(&fx, "[workspace]\nmembers = []\n");
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws",
                                                  &fx.arena, &fx.diags);
        ASSERT_NOT_NULL(m);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_TRUE(m->is_workspace);
        ASSERT_FALSE(m->has_scroll);
        ASSERT_EQ_SIZE(m->workspace_member_count, 0);
        fx_free(&fx);
    }
}

TEST(test_manifest_ward02_scroll_name_validation) {
    /* Valid package names (letters, digits, underscore, interior hyphen) */
    const char *valid[] = {"app", "ward-std", "my_scroll_2", "a", "_internal"};
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        char buf[128];
        snprintf(buf, sizeof(buf), "[scroll]\nname = \"%s\"\n", valid[i]);
        TomlFixture fx;
        fx_init(&fx, buf);
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/app",
                                                  &fx.arena, &fx.diags);
        ASSERT_NOT_NULL(m);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(m->name, valid[i]);
        fx_free(&fx);
    }

    /* Invalid / traversal package names must be rejected with E0602 */
    const char *invalid[] = {
        "../../../victim/pwned",
        "../escape",
        "sub/dir",
        "sub\\\\dir",
        "..",
        ".",
        "-leading-dash",
        "has space",
        "C:drive",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        char buf[128];
        snprintf(buf, sizeof(buf), "[scroll]\nname = \"%s\"\n", invalid[i]);
        TomlFixture fx;
        fx_init(&fx, buf);
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/app",
                                                  &fx.arena, &fx.diags);
        ASSERT_NULL(m);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0602");
        fx_free(&fx);
    }
}

TEST(test_manifest_ward03_workspace_member_path_validation) {
    /* Reject parent traversal and absolute paths in [workspace] members */
    const char *invalid[] = {
        "../outside",
        "..",
        "sub/../../outside",
        "/abs/path",
        "\\\\unc\\\\share",
        "sub\\\\..\\\\outside",
        "C:/outside",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        char buf[160];
        snprintf(buf, sizeof(buf), "[workspace]\nmembers = [\"%s\"]\n",
                 invalid[i]);
        TomlFixture fx;
        fx_init(&fx, buf);
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws",
                                                  &fx.arena, &fx.diags);
        ASSERT_NULL(m);
        ASSERT_TRUE(diag_has_errors(&fx.diags));
        ASSERT_STREQ(fx.diags.items[0].code, "E0602");
        fx_free(&fx);
    }

    /* Relative in-workspace paths including `./a` and nested `a/b` stay valid */
    {
        TomlFixture fx;
        fx_init(&fx,
                "[workspace]\n"
                "members = [\"./a\", \"libs/math\", \"sub..name\"]\n");
        ScrollManifest *m = scroll_manifest_parse(fx.fid, &fx.sm, "/work/ws",
                                                  &fx.arena, &fx.diags);
        ASSERT_NOT_NULL(m);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        ASSERT_EQ_SIZE(m->workspace_member_count, 3);
        fx_free(&fx);
    }
}

TEST(test_comptime_config_feature_switching) {
    const char *src =
        "fn compute() -> i32 {\n"
        "    comptime if config.feature(\"fast\") {\n"
        "        return 42;\n"
        "    } else {\n"
        "        return 7;\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 { return compute(); }\n";

    /* Enabled feature -> returns 42 */
    {
        Arena arena;
        arena_init(&arena, 0);
        SourceMap sm;
        source_map_init(&sm, &arena);
        Interner interner;
        interner_init(&interner, &arena, 64);
        DiagBag diags;
        diag_bag_init(&diags, &arena);
        FileId fid = source_map_add(&sm, "feat.wd", src, strlen(src));

        Parser p;
        parser_init(&p, fid, &sm, &arena, &interner, &diags);
        AstModule *ast = parser_parse_module(&p);
        ASSERT_NOT_NULL(ast);

        const char *feats[] = {"fast"};
        ComptimeConfig cfg = {.enabled_features = feats,
                              .enabled_feature_count = 1};
        ast = mono_module_with_config(ast, &arena, &interner, &diags, &cfg);
        ASSERT_FALSE(diag_has_errors(&diags));
        SemaModule *sema = sema_check_module(ast, &arena, &interner, &diags);
        ASSERT_FALSE(diag_has_errors(&diags));
        MirModule *mir = mir_lower_module(sema, &arena, &interner);
        ASSERT_TRUE(borrowck_check_module(mir, &diags));
        mir_drop_elaborate(mir, &interner);

        char c_buf[4096];
        (void)codegen_c_module(mir, c_buf, sizeof(c_buf));
        ASSERT_STR_CONTAINS(c_buf, "42");
        ASSERT_TRUE(strstr(c_buf, "= 7;") == NULL);
        arena_free_all(&arena);
    }

    /* Disabled feature -> returns 7 */
    {
        Arena arena;
        arena_init(&arena, 0);
        SourceMap sm;
        source_map_init(&sm, &arena);
        Interner interner;
        interner_init(&interner, &arena, 64);
        DiagBag diags;
        diag_bag_init(&diags, &arena);
        FileId fid = source_map_add(&sm, "feat.wd", src, strlen(src));

        Parser p;
        parser_init(&p, fid, &sm, &arena, &interner, &diags);
        AstModule *ast = parser_parse_module(&p);
        ASSERT_NOT_NULL(ast);

        ComptimeConfig cfg = {.enabled_features = NULL,
                              .enabled_feature_count = 0};
        ast = mono_module_with_config(ast, &arena, &interner, &diags, &cfg);
        ASSERT_FALSE(diag_has_errors(&diags));
        SemaModule *sema = sema_check_module(ast, &arena, &interner, &diags);
        ASSERT_FALSE(diag_has_errors(&diags));
        MirModule *mir = mir_lower_module(sema, &arena, &interner);
        ASSERT_TRUE(borrowck_check_module(mir, &diags));
        mir_drop_elaborate(mir, &interner);

        char c_buf[4096];
        (void)codegen_c_module(mir, c_buf, sizeof(c_buf));
        ASSERT_STR_CONTAINS(c_buf, "= 7;");
        ASSERT_TRUE(strstr(c_buf, "= 42;") == NULL);
        arena_free_all(&arena);
    }
}

int main(void) {
    RUN_TEST(test_toml_basic_sections_arrays_and_inline_tables);
    RUN_TEST(test_toml_malformed_diagnostics);
    RUN_TEST(test_manifest_scroll_deps_features_and_c_deps);
    RUN_TEST(test_manifest_missing_scroll_name_should_fail);
    RUN_TEST(test_manifest_virtual_workspace);
    RUN_TEST(test_manifest_hybrid_scroll_and_workspace);
    RUN_TEST(test_manifest_workspace_validation_errors);
    RUN_TEST(test_manifest_ward02_scroll_name_validation);
    RUN_TEST(test_manifest_ward03_workspace_member_path_validation);
    RUN_TEST(test_comptime_config_feature_switching);
    return TEST_REPORT("toml");
}
