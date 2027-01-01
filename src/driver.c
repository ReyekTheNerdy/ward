#include "ward/driver.h"

#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/borrowck.h"
#include "ward/codegen_c.h"
#include "ward/comptime.h"
#include "ward/diag.h"
#include "ward/intern.h"
#include "ward/manifest.h"
#include "ward/mir.h"
#include "ward/mir_drop.h"
#include "ward/module.h"
#include "ward/mono.h"
#include "ward/parser.h"
#include "ward/platform.h"
#include "ward/sema.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *buf, size_t size, const char *fmt, ...) {
    if (buf == NULL || size == 0) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(buf, size, fmt, args);
    va_end(args);
}

static const char *resolve_cc(const char *cc_path) {
    if (cc_path != NULL && cc_path[0] != '\0') {
        return cc_path;
    }
    const char *env_cc = getenv("CC");
    if (env_cc != NULL && env_cc[0] != '\0') {
        return env_cc;
    }
    return "cc";
}

bool ward_parse_args(int argc, const char *const *argv, WardOptions *out_opts,
                     char *err_buf, size_t err_buf_size) {
    if (err_buf != NULL && err_buf_size > 0) {
        err_buf[0] = '\0';
    }
    if (out_opts == NULL || argv == NULL) {
        set_err(err_buf, err_buf_size, "internal error: invalid arguments");
        return false;
    }

    memset(out_opts, 0, sizeof(*out_opts));
    out_opts->cmd = WARD_CMD_NONE;
    out_opts->emit = WARD_EMIT_NONE;
    out_opts->cc_path = resolve_cc(NULL);

    if (argc < 2) {
        set_err(err_buf, err_buf_size,
                "usage: ward <build|run|check|clean> [file.wd] "
                "[--emit=ast|mir|c] [-o <out>] (try 'ward --help')");
        return false;
    }

    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        out_opts->cmd = WARD_CMD_HELP;
        return true;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0) {
        if (argc > 2) {
            set_err(err_buf, err_buf_size, "unexpected argument '%s'", argv[2]);
            return false;
        }
        out_opts->cmd = WARD_CMD_VERSION;
        return true;
    }

    if (strcmp(argv[1], "build") == 0) {
        out_opts->cmd = WARD_CMD_BUILD;
    } else if (strcmp(argv[1], "run") == 0) {
        out_opts->cmd = WARD_CMD_RUN;
    } else if (strcmp(argv[1], "check") == 0) {
        out_opts->cmd = WARD_CMD_CHECK;
    } else if (strcmp(argv[1], "clean") == 0) {
        out_opts->cmd = WARD_CMD_CLEAN;
    } else {
        set_err(err_buf, err_buf_size,
                "unknown command '%s' (expected 'build', 'run', 'check', or "
                "'clean')",
                argv[1]);
        return false;
    }

    for (int i = 2; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            out_opts->cmd = WARD_CMD_HELP;
            return true;
        } else if (strncmp(arg, "--emit=", 7) == 0) {
            const char *val = arg + 7;
            if (strcmp(val, "ast") == 0) {
                out_opts->emit = WARD_EMIT_AST;
            } else if (strcmp(val, "mir") == 0) {
                out_opts->emit = WARD_EMIT_MIR;
            } else if (strcmp(val, "c") == 0) {
                out_opts->emit = WARD_EMIT_C;
            } else {
                set_err(err_buf, err_buf_size,
                        "invalid value for --emit: '%s' (expected ast, mir, or c)",
                        val);
                return false;
            }
        } else if (strcmp(arg, "-o") == 0) {
            if (i + 1 >= argc) {
                set_err(err_buf, err_buf_size, "missing output path after -o");
                return false;
            }
            out_opts->output_path = argv[++i];
        } else if (strcmp(arg, "-p") == 0 || strcmp(arg, "--package") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                set_err(err_buf, err_buf_size,
                        "missing package name after %s", arg);
                return false;
            }
            out_opts->package_name = argv[++i];
        } else if (strncmp(arg, "--package=", 10) == 0) {
            const char *val = arg + 10;
            if (val[0] == '\0') {
                set_err(err_buf, err_buf_size,
                        "missing package name after --package=");
                return false;
            }
            out_opts->package_name = val;
        } else if (strcmp(arg, "--") == 0) {
            if (out_opts->cmd != WARD_CMD_RUN) {
                set_err(err_buf, err_buf_size,
                        "unexpected '--' (program arguments are only "
                        "supported for 'ward run')");
                return false;
            }
            out_opts->run_args = &argv[i + 1];
            out_opts->run_arg_count = (size_t)(argc - (i + 1));
            break;
        } else if (arg[0] == '-') {
            set_err(err_buf, err_buf_size, "unknown option '%s'", arg);
            return false;
        } else {
            if (out_opts->input_path != NULL) {
                set_err(err_buf, err_buf_size, "unexpected argument '%s'", arg);
                return false;
            }
            out_opts->input_path = arg;
        }
    }

    return true;
}

static int run_cc_argv(const char *cc, char *const *cc_argv, char *err_buf,
                       size_t err_buf_size) {
    return ward_plat_run_process(cc, cc_argv, err_buf, err_buf_size);
}

int ward_cc_compile_c11(const char *cc_path, const char *c_source_path,
                        const char *output_bin_path, char *err_buf,
                        size_t err_buf_size) {
    if (c_source_path == NULL || output_bin_path == NULL) {
        set_err(err_buf, err_buf_size, "invalid paths passed to cc wrapper");
        return -1;
    }
    const char *cc = resolve_cc(cc_path);
    char *const cc_argv[] = {(char *)cc,
                             (char *)"-std=c11",
                             (char *)"-o",
                             (char *)output_bin_path,
                             (char *)c_source_path,
                             NULL};
    return run_cc_argv(cc, cc_argv, err_buf, err_buf_size);
}

int ward_exec_binary(const char *bin_path, int *out_exit_code) {
    return ward_plat_exec_binary(bin_path, out_exit_code);
}

int ward_exec_binary_args(const char *bin_path, const char *const *args,
                          size_t arg_count, int *out_exit_code) {
    return ward_plat_exec_binary_args(bin_path, args, arg_count,
                                      out_exit_code);
}

static char *read_file_to_arena(Arena *arena, const char *path,
                                size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }

    size_t len = (size_t)sz;
    char *buf = arena_alloc_aligned(arena, len + 1, 1);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }

    if (len > 0) {
        size_t nread = fread(buf, 1, len, f);
        if (nread != len) {
            fclose(f);
            return NULL;
        }
    }
    buf[len] = '\0';
    fclose(f);

    if (out_len != NULL) {
        *out_len = len;
    }
    return buf;
}

static void derive_default_output(const char *input_path, char *out_buf,
                                  size_t out_size) {
    const char *base = strrchr(input_path, '/');
    base = base != NULL ? base + 1 : input_path;

    size_t len = strlen(base);
    if (len > 3 && strcmp(base + len - 3, ".wd") == 0) {
        len -= 3;
    }
    if (len == 0) {
        (void)snprintf(out_buf, out_size, "a.out");
        return;
    }
    (void)snprintf(out_buf, out_size, "%.*s", (int)len, base);
}

static int write_text_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return -1;
    }
    size_t len = strlen(content);
    if (len > 0 && fwrite(content, 1, len, f) != len) {
        fclose(f);
        return -1;
    }
    if (fclose(f) != 0) {
        return -1;
    }
    return 0;
}

static void emit_diag_bag(const SourceMap *sm, const DiagBag *bag,
                          FILE *err_stream) {
    if (err_stream == NULL || bag == NULL || bag->count == 0) {
        return;
    }
    size_t needed = diag_format_all(sm, bag, NULL, 0);
    if (needed == 0) {
        return;
    }
    char *buf = malloc(needed + 1);
    if (buf == NULL) {
        return;
    }
    (void)diag_format_all(sm, bag, buf, needed + 1);
    fputs(buf, err_stream);
    free(buf);
}

static bool path_is_dir(const char *path) {
    return ward_plat_is_dir(path);
}

static bool path_exists_file(const char *path) {
    return ward_plat_is_file(path);
}

static int ensure_dir(const char *path) {
    return ward_plat_mkdir(path);
}

static int rm_rf(const char *path) {
    return ward_plat_rm_rf(path);
}

/* ---------- Scroll Graph Loader (Multi-File Modules + C-Deps) ---------- */

typedef struct ScrollGraph {
    Arena *arena;
    SourceMap *sm;
    Interner *interner;
    DiagBag *diags;

    const char **visited_dirs;
    uint8_t *visit_state; /* 1=visiting, 2=done */
    size_t *visited_scroll_idx;
    size_t visited_count;
    size_t visited_cap;

    ModuleScrollSpec *scrolls;
    size_t scroll_count;
    size_t scroll_cap;
    size_t root_scroll_idx;

    ScrollCDep *c_deps;
    size_t c_dep_count;
    size_t c_dep_cap;

    ScrollManifest *root;
} ScrollGraph;

static const char *canonical_dir(Arena *arena, const char *dir) {
    char resolved[4096];
    if (ward_plat_realpath(dir, resolved, sizeof(resolved))) {
        return arena_strndup(arena, resolved, strlen(resolved));
    }
    return arena_strndup(arena, dir, strlen(dir));
}

static bool path_is_within_dir(const char *root_canon,
                               const char *child_canon) {
    if (root_canon == NULL || child_canon == NULL || root_canon[0] == '\0' ||
        child_canon[0] == '\0') {
        return false;
    }
    size_t rlen = strlen(root_canon);
    while (rlen > 1 &&
           (root_canon[rlen - 1] == '/' || root_canon[rlen - 1] == '\\')) {
        rlen--;
    }
    if (rlen == 1 && (root_canon[0] == '/' || root_canon[0] == '\\')) {
        return child_canon[0] == root_canon[0];
    }
    if (strncmp(child_canon, root_canon, rlen) != 0) {
        return false;
    }
    return child_canon[rlen] == '\0' || child_canon[rlen] == '/' ||
           child_canon[rlen] == '\\';
}

static bool load_scroll_rec(ScrollGraph *g, const char *dir, bool is_root,
                            size_t *out_scroll_idx) {
    const char *canon = canonical_dir(g->arena, dir);
    for (size_t i = 0; i < g->visited_count; i++) {
        if (strcmp(g->visited_dirs[i], canon) == 0) {
            if (g->visit_state[i] == 1) {
                diag_error(g->diags, "E0602", span_make(FILE_ID_INVALID, 0, 0),
                           "cyclic scroll dependency involving '%s'", canon);
                return false;
            }
            if (out_scroll_idx != NULL) {
                *out_scroll_idx = g->visited_scroll_idx[i];
            }
            return true; /* already loaded */
        }
    }

    if (g->visited_count == g->visited_cap) {
        size_t ncap = g->visited_cap == 0 ? 8 : g->visited_cap * 2;
        const char **nd = ARENA_NEW_ARRAY(g->arena, const char *, ncap);
        uint8_t *ns = ARENA_NEW_ARRAY(g->arena, uint8_t, ncap);
        size_t *ni = ARENA_NEW_ARRAY(g->arena, size_t, ncap);
        if (g->visited_count > 0) {
            memcpy(nd, g->visited_dirs, g->visited_count * sizeof(const char *));
            memcpy(ns, g->visit_state, g->visited_count * sizeof(uint8_t));
            memcpy(ni, g->visited_scroll_idx, g->visited_count * sizeof(size_t));
        }
        g->visited_dirs = nd;
        g->visit_state = ns;
        g->visited_scroll_idx = ni;
        g->visited_cap = ncap;
    }
    size_t v_idx = g->visited_count++;
    g->visited_dirs[v_idx] = canon;
    g->visit_state[v_idx] = 1;

    ScrollManifest *m = scroll_manifest_load(canon, g->sm, g->arena, g->diags);
    if (m == NULL) {
        return false;
    }
    if (!m->has_scroll) {
        diag_error(g->diags, "E0602", span_make(FILE_ID_INVALID, 0, 0),
                   "scroll '%s' is a virtual workspace, not a package", canon);
        return false;
    }
    if (is_root) {
        g->root = m;
    }

    ModuleScrollDepSpec *dep_specs =
        m->dep_count > 0
            ? ARENA_NEW_ARRAY(g->arena, ModuleScrollDepSpec, m->dep_count)
            : NULL;
    for (size_t i = 0; i < m->dep_count; i++) {
        size_t dep_idx = 0;
        if (!load_scroll_rec(g, m->deps[i].path, false, &dep_idx)) {
            return false;
        }
        dep_specs[i].alias = m->deps[i].name;
        dep_specs[i].target_scroll = dep_idx;
    }

    if (g->scroll_count == g->scroll_cap) {
        size_t ncap = g->scroll_cap == 0 ? 8 : g->scroll_cap * 2;
        ModuleScrollSpec *ns =
            ARENA_NEW_ARRAY(g->arena, ModuleScrollSpec, ncap);
        if (g->scroll_count > 0) {
            memcpy(ns, g->scrolls, g->scroll_count * sizeof(ModuleScrollSpec));
        }
        g->scrolls = ns;
        g->scroll_cap = ncap;
    }
    size_t my_idx = g->scroll_count++;
    g->scrolls[my_idx].name = m->name;
    g->scrolls[my_idx].entry_path = m->entry;
    g->scrolls[my_idx].deps = dep_specs;
    g->scrolls[my_idx].dep_count = m->dep_count;
    if (is_root) {
        g->root_scroll_idx = my_idx;
    }

    for (size_t i = 0; i < m->c_dep_count; i++) {
        if (g->c_dep_count == g->c_dep_cap) {
            size_t ncap = g->c_dep_cap == 0 ? 8 : g->c_dep_cap * 2;
            ScrollCDep *nc = ARENA_NEW_ARRAY(g->arena, ScrollCDep, ncap);
            if (g->c_dep_count > 0) {
                memcpy(nc, g->c_deps, g->c_dep_count * sizeof(ScrollCDep));
            }
            g->c_deps = nc;
            g->c_dep_cap = ncap;
        }
        g->c_deps[g->c_dep_count++] = m->c_deps[i];
    }

    g->visited_scroll_idx[v_idx] = my_idx;
    g->visit_state[v_idx] = 2;
    if (out_scroll_idx != NULL) {
        *out_scroll_idx = my_idx;
    }
    return true;
}

static void append_env_cc_flags(Arena *arena, char **argv, size_t *argc,
                                size_t max_argc) {
    const char *extra = getenv("WARD_CC_FLAGS");
    if (extra == NULL || extra[0] == '\0') {
        return;
    }
    const char *p = extra;
    while (*p != '\0' && *argc + 1 < max_argc) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            p++;
        }
        argv[(*argc)++] = arena_strndup(arena, start, (size_t)(p - start));
    }
}

static const char *detect_scroll_dir(Arena *arena, const char *input_path) {
    if (input_path == NULL) {
        return path_exists_file("scroll.toml") ? "." : NULL;
    }
    if (path_is_dir(input_path)) {
        char probe[512];
        (void)snprintf(probe, sizeof(probe), "%s/scroll.toml", input_path);
        return path_exists_file(probe) ? input_path : NULL;
    }
    size_t len = strlen(input_path);
    if (len >= 11 && strcmp(input_path + len - 11, "scroll.toml") == 0) {
        const char *slash = strrchr(input_path, '/');
        if (slash == NULL) {
            return ".";
        }
        if (slash == input_path) {
            return "/";
        }
        return arena_strndup(arena, input_path, (size_t)(slash - input_path));
    }
    return NULL;
}

static bool mir_has_entry_main(const MirModule *mir) {
    if (mir == NULL) {
        return false;
    }
    for (size_t i = 0; i < mir->fn_count; i++) {
        const MirFn *fn = &mir->fns[i];
        if (fn->is_extern) {
            continue;
        }
        const char *name = interner_cstr(mir->interner, fn->name);
        if (name != NULL && strcmp(name, "main") == 0 &&
            (fn->param_count == 0 || fn->param_count == 2)) {
            return true;
        }
    }
    return false;
}

static const char *find_enclosing_workspace(Arena *arena,
                                            const char *scroll_dir) {
    const char *target_canon = canonical_dir(arena, scroll_dir);
    char cur[4096];
    (void)snprintf(cur, sizeof(cur), "%s", target_canon);

    for (;;) {
        char *slash = strrchr(cur, '/');
        if (slash == NULL) {
            break;
        }
        if (slash == cur) {
            if (cur[1] == '\0') {
                break;
            }
            cur[1] = '\0';
        } else {
            *slash = '\0';
        }

        char probe[4200];
        if (strcmp(cur, "/") == 0) {
            (void)snprintf(probe, sizeof(probe), "/scroll.toml");
        } else {
            (void)snprintf(probe, sizeof(probe), "%s/scroll.toml", cur);
        }
        if (path_exists_file(probe)) {
            Arena tmp_arena;
            arena_init(&tmp_arena, 0);
            SourceMap tmp_sm;
            source_map_init(&tmp_sm, &tmp_arena);
            DiagBag tmp_diags;
            diag_bag_init(&tmp_diags, &tmp_arena);
            ScrollManifest *wm =
                scroll_manifest_load(cur, &tmp_sm, &tmp_arena, &tmp_diags);
            bool matched = false;
            if (wm != NULL && !diag_has_errors(&tmp_diags) &&
                wm->is_workspace) {
                for (size_t i = 0; i < wm->workspace_member_count; i++) {
                    const char *mc =
                        canonical_dir(&tmp_arena, wm->workspace_members[i]);
                    if (strcmp(mc, target_canon) == 0) {
                        matched = true;
                        break;
                    }
                }
            }
            arena_free_all(&tmp_arena);
            if (matched) {
                return arena_strndup(arena, cur, strlen(cur));
            }
        }
        if (strcmp(cur, "/") == 0) {
            break;
        }
    }
    return NULL;
}

static int run_single_scroll(const WardOptions *opts, const char *scroll_dir,
                             const char *build_root_dir, bool execute_if_run,
                             FILE *out_stream, FILE *err_stream,
                             bool *out_has_main, char *out_bin_path,
                             size_t out_bin_size) {
    if (out_has_main != NULL) {
        *out_has_main = false;
    }
    if (out_bin_path != NULL && out_bin_size > 0) {
        out_bin_path[0] = '\0';
    }

    Arena arena;
    arena_init(&arena, 0);

    SourceMap sm;
    source_map_init(&sm, &arena);

    DiagBag bag;
    diag_bag_init(&bag, &arena);

    Interner interner;
    interner_init(&interner, &arena, 128);

    ScrollGraph graph;
    memset(&graph, 0, sizeof(graph));
    graph.arena = &arena;
    graph.sm = &sm;
    graph.interner = &interner;
    graph.diags = &bag;

    if (!load_scroll_rec(&graph, scroll_dir, true, NULL) ||
        diag_has_errors(&bag) || graph.root == NULL) {
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    AstModule *mod = module_load_scrolls(graph.scrolls, graph.scroll_count,
                                         graph.root_scroll_idx, &sm, &arena,
                                         &interner, &bag);
    if (diag_has_errors(&bag) || mod == NULL) {
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    if (opts->emit == WARD_EMIT_AST) {
        if (out_stream != NULL) {
            size_t needed = ast_dump_module(mod, &interner, NULL, 0);
            char *ast_buf = arena_alloc_aligned(&arena, needed + 1, 1);
            if (ast_buf != NULL) {
                (void)ast_dump_module(mod, &interner, ast_buf, needed + 1);
                fputs(ast_buf, out_stream);
            }
        }
        arena_free_all(&arena);
        return 0;
    }

    ComptimeConfig ct_cfg;
    memset(&ct_cfg, 0, sizeof(ct_cfg));
    ct_cfg.enabled_features = scroll_manifest_enabled_features(
        graph.root, &arena, &ct_cfg.enabled_feature_count);

    mod = mono_module_with_config(mod, &arena, &interner, &bag, &ct_cfg);
    if (diag_has_errors(&bag) || mod == NULL) {
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    SemaModule *sema = sema_check_module(mod, &arena, &interner, &bag);
    if (diag_has_errors(&bag) || sema == NULL) {
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    MirModule *mir = mir_lower_module(sema, &arena, &interner);
    if (mir == NULL) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "MIR lowering failed");
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    if (!borrowck_check_module(mir, &bag) || diag_has_errors(&bag)) {
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    bool has_main = mir_has_entry_main(mir);
    if (out_has_main != NULL) {
        *out_has_main = has_main;
    }

    if (opts->cmd == WARD_CMD_CHECK) {
        arena_free_all(&arena);
        return 0;
    }

    if (opts->cmd == WARD_CMD_RUN && execute_if_run && !has_main &&
        opts->emit == WARD_EMIT_NONE) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "cannot run scroll '%s': no runnable 'fn main' entry point",
                   graph.root->name);
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    mir_drop_elaborate(mir, &interner);

    if (opts->emit == WARD_EMIT_MIR) {
        if (out_stream != NULL) {
            size_t needed = mir_dump_module(mir, NULL, 0);
            char *mir_buf = arena_alloc_aligned(&arena, needed + 1, 1);
            if (mir_buf != NULL) {
                (void)mir_dump_module(mir, mir_buf, needed + 1);
                fputs(mir_buf, out_stream);
            }
        }
        arena_free_all(&arena);
        return 0;
    }

    size_t c_needed = codegen_c_module(mir, NULL, 0);
    char *c_src = arena_alloc_aligned(&arena, c_needed + 1, 1);
    if (c_src == NULL) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "out of memory during C11 code generation");
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }
    (void)codegen_c_module(mir, c_src, c_needed + 1);

    if (opts->emit == WARD_EMIT_C) {
        if (out_stream != NULL) {
            fputs(c_src, out_stream);
        }
        arena_free_all(&arena);
        return 0;
    }

    if (!scroll_name_is_valid(graph.root->name)) {
        diag_error(&bag, "E0602", span_make(FILE_ID_INVALID, 0, 0),
                   "invalid scroll name '%s'",
                   graph.root->name != NULL ? graph.root->name : "");
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    const char *out_root =
        (build_root_dir != NULL && build_root_dir[0] != '\0') ? build_root_dir
                                                              : graph.root->dir;
    char ward_dir[1024];
    char build_dir[1056];
    char build_real[4096];
    char c_path[4352];
    char default_bin[4352];
    char default_obj[4352];
    int wn = snprintf(ward_dir, sizeof(ward_dir), "%s/.ward", out_root);
    int bn = snprintf(build_dir, sizeof(build_dir), "%s/build", ward_dir);
    if (wn < 0 || (size_t)wn >= sizeof(ward_dir) || bn < 0 ||
        (size_t)bn >= sizeof(build_dir) || ensure_dir(ward_dir) != 0 ||
        ensure_dir(build_dir) != 0 ||
        !ward_plat_realpath(build_dir, build_real, sizeof(build_real))) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "failed to create build directory '%s': %s", build_dir,
                   strerror(errno));
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }
    int cn = snprintf(c_path, sizeof(c_path), "%s/%s.c", build_real,
                      graph.root->name);
    int dn = snprintf(default_bin, sizeof(default_bin), "%s/%s%s", build_real,
                      graph.root->name, WARD_EXE_SUFFIX);
    int on = snprintf(default_obj, sizeof(default_obj), "%s/%s.o", build_real,
                      graph.root->name);
    if (cn < 0 || (size_t)cn >= sizeof(c_path) || dn < 0 ||
        (size_t)dn >= sizeof(default_bin) || on < 0 ||
        (size_t)on >= sizeof(default_obj)) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "output build path exceeds maximum length");
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }
    if (write_text_file(c_path, c_src) != 0) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "failed to write generated C file '%s': %s", c_path,
                   strerror(errno));
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    const char *cc = resolve_cc(opts->cc_path);
    const char *obj_paths[128];
    size_t obj_count = 0;

    /* Compile each vendored C dependency source to `.o` */
    for (size_t di = 0; di < graph.c_dep_count; di++) {
        const ScrollCDep *cd = &graph.c_deps[di];
        for (size_t si = 0; si < cd->source_count; si++) {
            if (obj_count >= 128) {
                break;
            }
            char obuf[4352];
            int obn = snprintf(obuf, sizeof(obuf), "%s/%s_cdep_%zu_%zu.o",
                               build_real, graph.root->name, di, si);
            if (obn < 0 || (size_t)obn >= sizeof(obuf)) {
                diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                           "C dependency object path exceeds maximum length");
                emit_diag_bag(&sm, &bag, err_stream);
                arena_free_all(&arena);
                return 1;
            }
            const char *opath = arena_strndup(&arena, obuf, strlen(obuf));

            char *argv[256];
            size_t argc = 0;
            argv[argc++] = (char *)cc;
            argv[argc++] = (char *)"-std=c11";
            append_env_cc_flags(&arena, argv, &argc, 250);
            for (size_t ii = 0; ii < cd->include_count && argc + 2 < 250;
                 ii++) {
                char iflag[640];
                (void)snprintf(iflag, sizeof(iflag), "-I%s", cd->includes[ii]);
                argv[argc++] = arena_strndup(&arena, iflag, strlen(iflag));
            }
            for (size_t df = 0; df < cd->define_count && argc + 2 < 250; df++) {
                char dflag[256];
                (void)snprintf(dflag, sizeof(dflag), "-D%s", cd->defines[df]);
                argv[argc++] = arena_strndup(&arena, dflag, strlen(dflag));
            }
            argv[argc++] = (char *)"-c";
            argv[argc++] = (char *)cd->sources[si];
            argv[argc++] = (char *)"-o";
            argv[argc++] = (char *)opath;
            argv[argc] = NULL;

            char cc_err[1024];
            int rc = run_cc_argv(cc, argv, cc_err, sizeof(cc_err));
            if (rc != 0) {
                diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                           "C dependency compilation failed (%s): %s",
                           cd->sources[si],
                           cc_err[0] != '\0' ? cc_err : "unknown error");
                emit_diag_bag(&sm, &bag, err_stream);
                arena_free_all(&arena);
                return 1;
            }
            obj_paths[obj_count++] = opath;
        }
    }

    if (!has_main) {
        const char *obj_out =
            (opts->output_path != NULL && opts->output_path[0] != '\0')
                ? opts->output_path
                : default_obj;
        char *cc_argv[256];
        size_t cc_argc = 0;
        cc_argv[cc_argc++] = (char *)cc;
        cc_argv[cc_argc++] = (char *)"-std=c11";
        append_env_cc_flags(&arena, cc_argv, &cc_argc, 245);
        cc_argv[cc_argc++] = (char *)"-c";
        cc_argv[cc_argc++] = c_path;
        cc_argv[cc_argc++] = (char *)"-o";
        cc_argv[cc_argc++] = (char *)obj_out;
        cc_argv[cc_argc] = NULL;

        char cc_err[1024];
        int cc_rc = run_cc_argv(cc, cc_argv, cc_err, sizeof(cc_err));
        if (cc_rc != 0) {
            diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                       "C compiler failed: %s",
                       cc_err[0] != '\0' ? cc_err : "unknown error");
            emit_diag_bag(&sm, &bag, err_stream);
            arena_free_all(&arena);
            return 1;
        }
        arena_free_all(&arena);
        return 0;
    }

    const char *bin_path =
        (opts->output_path != NULL && opts->output_path[0] != '\0')
            ? opts->output_path
            : default_bin;

    char *link_argv[256];
    size_t link_argc = 0;
    link_argv[link_argc++] = (char *)cc;
    link_argv[link_argc++] = (char *)"-std=c11";
    append_env_cc_flags(&arena, link_argv, &link_argc, 240);
    link_argv[link_argc++] = c_path;
    for (size_t oi = 0; oi < obj_count && link_argc + 4 < 250; oi++) {
        link_argv[link_argc++] = (char *)obj_paths[oi];
    }
    link_argv[link_argc++] = (char *)"-o";
    link_argv[link_argc++] = (char *)bin_path;
    for (size_t di = 0; di < graph.c_dep_count; di++) {
        const ScrollCDep *cd = &graph.c_deps[di];
        for (size_t li = 0; li < cd->link_count && link_argc + 1 < 255; li++) {
            char lflag[128];
            (void)snprintf(lflag, sizeof(lflag), "-l%s", cd->links[li]);
            link_argv[link_argc++] =
                arena_strndup(&arena, lflag, strlen(lflag));
        }
    }
    link_argv[link_argc] = NULL;

    char cc_err[1024];
    int link_rc = run_cc_argv(cc, link_argv, cc_err, sizeof(cc_err));
    if (link_rc != 0) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "C compiler/linker failed: %s",
                   cc_err[0] != '\0' ? cc_err : "unknown error");
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    if (out_bin_path != NULL && out_bin_size > 0) {
        (void)snprintf(out_bin_path, out_bin_size, "%s", bin_path);
    }

    int result = 0;
    if (opts->cmd == WARD_CMD_RUN && execute_if_run) {
        int child_exit = 1;
        int exec_rc = ward_exec_binary_args(bin_path, opts->run_args,
                                            opts->run_arg_count, &child_exit);
        if (exec_rc != 0) {
            diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                       "failed to execute compiled binary");
            emit_diag_bag(&sm, &bag, err_stream);
            arena_free_all(&arena);
            return 1;
        }
        result = child_exit;
    }
    arena_free_all(&arena);
    return result;
}

typedef struct WorkspaceTarget {
    const char *dir;
    const char *name;
} WorkspaceTarget;

static int run_workspace(const WardOptions *opts, const ScrollManifest *ws,
                         Arena *arena, SourceMap *sm, DiagBag *bag,
                         FILE *out_stream, FILE *err_stream) {
    const char *ws_canon = canonical_dir(arena, ws->dir);
    size_t max_targets = ws->workspace_member_count + (ws->has_scroll ? 1 : 0);
    WorkspaceTarget *targets =
        max_targets > 0 ? ARENA_NEW_ARRAY(arena, WorkspaceTarget, max_targets)
                        : NULL;
    size_t target_count = 0;

    const char **seen_member_canons =
        ws->workspace_member_count > 0
            ? ARENA_NEW_ARRAY(arena, const char *, ws->workspace_member_count)
            : NULL;
    size_t seen_member_count = 0;

    if (ws->has_scroll) {
        targets[target_count].dir = ws->dir;
        targets[target_count].name = ws->name;
        target_count++;
    }

    for (size_t i = 0; i < ws->workspace_member_count; i++) {
        const char *mdir = ws->workspace_members[i];
        char probe[1024];
        (void)snprintf(probe, sizeof(probe), "%s/scroll.toml", mdir);
        if (!path_exists_file(probe)) {
            diag_error(bag, "E0602", span_make(FILE_ID_INVALID, 0, 0),
                       "workspace member '%s' does not contain a scroll.toml",
                       mdir);
            emit_diag_bag(sm, bag, err_stream);
            return 1;
        }

        const char *mcanon = canonical_dir(arena, mdir);
        if (!path_is_within_dir(ws_canon, mcanon)) {
            diag_error(bag, "E0602", span_make(FILE_ID_INVALID, 0, 0),
                       "workspace member '%s' resolves outside workspace root",
                       mdir);
            emit_diag_bag(sm, bag, err_stream);
            return 1;
        }
        for (size_t j = 0; j < seen_member_count; j++) {
            if (strcmp(seen_member_canons[j], mcanon) == 0) {
                diag_error(bag, "E0602", span_make(FILE_ID_INVALID, 0, 0),
                           "duplicate workspace member '%s'", mdir);
                emit_diag_bag(sm, bag, err_stream);
                return 1;
            }
        }
        seen_member_canons[seen_member_count++] = mcanon;

        if (ws->has_scroll && strcmp(mcanon, ws_canon) == 0) {
            continue; /* root scroll already added */
        }

        ScrollManifest *mm = scroll_manifest_load(mdir, sm, arena, bag);
        if (mm == NULL || diag_has_errors(bag)) {
            emit_diag_bag(sm, bag, err_stream);
            return 1;
        }
        if (!mm->has_scroll) {
            diag_error(bag, "E0602", span_make(FILE_ID_INVALID, 0, 0),
                       "workspace member '%s' must define [scroll] "
                       "(nested virtual workspaces are not supported)",
                       mdir);
            emit_diag_bag(sm, bag, err_stream);
            return 1;
        }
        targets[target_count].dir = mm->dir;
        targets[target_count].name = mm->name;
        target_count++;
    }

    if (opts->package_name != NULL) {
        size_t found_idx = target_count;
        for (size_t i = 0; i < target_count; i++) {
            if (strcmp(targets[i].name, opts->package_name) == 0) {
                found_idx = i;
                break;
            }
        }
        if (found_idx == target_count) {
            diag_error(bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                       "workspace member '%s' not found", opts->package_name);
            emit_diag_bag(sm, bag, err_stream);
            return 1;
        }
        targets[0] = targets[found_idx];
        target_count = 1;
    }

    if (target_count == 0) {
        if (opts->cmd == WARD_CMD_RUN) {
            diag_error(bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                       "no runnable member found in workspace");
            emit_diag_bag(sm, bag, err_stream);
            return 1;
        }
        return 0;
    }

    if (target_count == 1) {
        return run_single_scroll(opts, targets[0].dir, ws->dir, true,
                                 out_stream, err_stream, NULL, NULL, 0);
    }

    if (opts->output_path != NULL && opts->output_path[0] != '\0') {
        diag_error(bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "-o cannot be used with multiple workspace members "
                   "(use -p <name> to select one)");
        emit_diag_bag(sm, bag, err_stream);
        return 1;
    }
    if (opts->emit != WARD_EMIT_NONE) {
        diag_error(bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "--emit cannot be used with multiple workspace members "
                   "(use -p <name> to select one)");
        emit_diag_bag(sm, bag, err_stream);
        return 1;
    }

    if (opts->cmd == WARD_CMD_CHECK || opts->cmd == WARD_CMD_BUILD) {
        for (size_t i = 0; i < target_count; i++) {
            int rc = run_single_scroll(opts, targets[i].dir, ws->dir, false,
                                       out_stream, err_stream, NULL, NULL, 0);
            if (rc != 0) {
                return rc;
            }
        }
        return 0;
    }

    /* WARD_CMD_RUN with multiple targets: build all, run unique binary */
    WardOptions build_opts = *opts;
    build_opts.cmd = WARD_CMD_BUILD;

    size_t runnable_count = 0;
    char runnable_bin[4352];
    runnable_bin[0] = '\0';

    for (size_t i = 0; i < target_count; i++) {
        bool has_main = false;
        char bin_buf[4352];
        int rc =
            run_single_scroll(&build_opts, targets[i].dir, ws->dir, false,
                              out_stream, err_stream, &has_main, bin_buf,
                              sizeof(bin_buf));
        if (rc != 0) {
            return rc;
        }
        if (has_main) {
            runnable_count++;
            if (runnable_count == 1) {
                (void)snprintf(runnable_bin, sizeof(runnable_bin), "%s",
                               bin_buf);
            }
        }
    }

    if (runnable_count == 0) {
        diag_error(bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "no runnable member found in workspace "
                   "(no member defines 'fn main')");
        emit_diag_bag(sm, bag, err_stream);
        return 1;
    }
    if (runnable_count > 1) {
        diag_error(bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "multiple runnable members found in workspace; "
                   "specify one with '-p <name>'");
        emit_diag_bag(sm, bag, err_stream);
        return 1;
    }

    int child_exit = 1;
    if (ward_exec_binary_args(runnable_bin, opts->run_args,
                              opts->run_arg_count, &child_exit) != 0) {
        diag_error(bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "failed to execute compiled binary '%s'", runnable_bin);
        emit_diag_bag(sm, bag, err_stream);
        return 1;
    }
    return child_exit;
}

int ward_driver_run(const WardOptions *opts, FILE *out_stream,
                    FILE *err_stream) {
    if (opts == NULL) {
        if (err_stream != NULL) {
            fprintf(err_stream, "error: invalid driver options\n");
        }
        return 1;
    }

    if (opts->cmd == WARD_CMD_HELP) {
        if (out_stream != NULL) {
            fputs("Usage:\n"
                  "  ward <command> [path] [options] [-- <args...>]\n"
                  "  ward [options]\n"
                  "\n"
                  "Commands:\n"
                  "  build [path]    Compile a .wd file or scroll.toml project\n"
                  "  run   [path]    Build and execute a .wd file or "
                  "scroll.toml project\n"
                  "                  (pass program args after '--')\n"
                  "  check [path]    Type-check and borrow-check without "
                  "generating code\n"
                  "  clean [dir]     Remove the .ward build directory\n"
                  "\n"
                  "Options:\n"
                  "  --emit=<kind>       Emit intermediate output "
                  "(ast, mir, or c)\n"
                  "  -o <path>           Write output binary to <path>\n"
                  "  -p, --package <pkg> Select a workspace member by name\n"
                  "  -h, --help          Print this help message and exit\n"
                  "  -V, --version       Print version information and exit\n",
                  out_stream);
        }
        return 0;
    }

    if (opts->cmd == WARD_CMD_VERSION) {
        if (out_stream != NULL) {
            fprintf(out_stream, "ward %s\n", WARD_VERSION);
        }
        return 0;
    }

    if (opts->cmd == WARD_CMD_CLEAN) {
        const char *base =
            (opts->input_path != NULL && opts->input_path[0] != '\0')
                ? opts->input_path
                : ".";

        /* If base is a workspace, validate manifest & member containment
         * before deleting anything. */
        char probe[1056];
        (void)snprintf(probe, sizeof(probe), "%s/scroll.toml", base);
        if (path_exists_file(probe)) {
            Arena clean_arena;
            arena_init(&clean_arena, 0);
            SourceMap clean_sm;
            source_map_init(&clean_sm, &clean_arena);
            DiagBag clean_diags;
            diag_bag_init(&clean_diags, &clean_arena);
            ScrollManifest *wm = scroll_manifest_load(
                base, &clean_sm, &clean_arena, &clean_diags);
            if (wm == NULL || diag_has_errors(&clean_diags)) {
                emit_diag_bag(&clean_sm, &clean_diags, err_stream);
                arena_free_all(&clean_arena);
                return 1;
            }
            if (wm->is_workspace) {
                char ws_real[4096];
                if (!ward_plat_realpath(base, ws_real, sizeof(ws_real))) {
                    if (err_stream != NULL) {
                        fprintf(err_stream,
                                "error: failed to resolve workspace directory "
                                "'%s'\n",
                                base);
                    }
                    arena_free_all(&clean_arena);
                    return 1;
                }
                const char **clean_targets =
                    wm->workspace_member_count > 0
                        ? ARENA_NEW_ARRAY(&clean_arena, const char *,
                                          wm->workspace_member_count)
                        : NULL;
                size_t clean_target_count = 0;
                for (size_t i = 0; i < wm->workspace_member_count; i++) {
                    char m_real[4096];
                    if (!ward_plat_realpath(wm->workspace_members[i], m_real,
                                            sizeof(m_real))) {
                        continue; /* Non-existent member dir has no .ward */
                    }
                    if (!path_is_within_dir(ws_real, m_real)) {
                        diag_error(&clean_diags, "E0602",
                                   span_make(FILE_ID_INVALID, 0, 0),
                                   "workspace member '%s' resolves outside "
                                   "workspace root",
                                   wm->workspace_members[i]);
                        emit_diag_bag(&clean_sm, &clean_diags, err_stream);
                        arena_free_all(&clean_arena);
                        return 1;
                    }
                    clean_targets[clean_target_count++] =
                        arena_strndup(&clean_arena, m_real, strlen(m_real));
                }

                char ward_dir[4128];
                (void)snprintf(ward_dir, sizeof(ward_dir), "%s/.ward", ws_real);
                if (rm_rf(ward_dir) != 0) {
                    if (err_stream != NULL) {
                        fprintf(err_stream, "error: failed to clean '%s': %s\n",
                                ward_dir, strerror(errno));
                    }
                    arena_free_all(&clean_arena);
                    return 1;
                }
                for (size_t i = 0; i < clean_target_count; i++) {
                    char mward[4128];
                    (void)snprintf(mward, sizeof(mward), "%s/.ward",
                                   clean_targets[i]);
                    (void)rm_rf(mward);
                }
                arena_free_all(&clean_arena);
                return 0;
            }
            arena_free_all(&clean_arena);
        }

        char ward_dir[1056];
        (void)snprintf(ward_dir, sizeof(ward_dir), "%s/.ward", base);
        if (rm_rf(ward_dir) != 0) {
            if (err_stream != NULL) {
                fprintf(err_stream, "error: failed to clean '%s': %s\n",
                        ward_dir, strerror(errno));
            }
            return 1;
        }
        return 0;
    }

    Arena arena;
    arena_init(&arena, 0);

    SourceMap sm;
    source_map_init(&sm, &arena);

    DiagBag bag;
    diag_bag_init(&bag, &arena);

    const char *scroll_dir = detect_scroll_dir(&arena, opts->input_path);
    if (scroll_dir != NULL) {
        ScrollManifest *root_m =
            scroll_manifest_load(scroll_dir, &sm, &arena, &bag);
        if (root_m == NULL || diag_has_errors(&bag)) {
            emit_diag_bag(&sm, &bag, err_stream);
            arena_free_all(&arena);
            return 1;
        }
        int rc = 0;
        if (root_m->is_workspace) {
            rc = run_workspace(opts, root_m, &arena, &sm, &bag, out_stream,
                               err_stream);
        } else {
            if (opts->package_name != NULL &&
                strcmp(opts->package_name, root_m->name) != 0) {
                diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                           "package '%s' not found (manifest defines '%s')",
                           opts->package_name, root_m->name);
                emit_diag_bag(&sm, &bag, err_stream);
                arena_free_all(&arena);
                return 1;
            }
            const char *ws_root = find_enclosing_workspace(&arena, scroll_dir);
            const char *build_root = ws_root != NULL ? ws_root : root_m->dir;
            rc = run_single_scroll(opts, scroll_dir, build_root, true,
                                   out_stream, err_stream, NULL, NULL, 0);
        }
        arena_free_all(&arena);
        return rc;
    }

    /* Single-file mode */
    if (opts->package_name != NULL) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "-p/--package can only be used with a scroll.toml manifest");
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }
    if (opts->input_path == NULL) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "missing input file (and no scroll.toml found in "
                   "current directory)");
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    Interner interner;
    interner_init(&interner, &arena, 128);

    AstModule *mod = NULL;
    if (opts->emit == WARD_EMIT_AST) {
        size_t src_len = 0;
        char *src = read_file_to_arena(&arena, opts->input_path, &src_len);
        if (src == NULL) {
            diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                       "could not read input file '%s': %s", opts->input_path,
                       strerror(errno));
            emit_diag_bag(&sm, &bag, err_stream);
            arena_free_all(&arena);
            return 1;
        }
        FileId fid = source_map_add(&sm, opts->input_path, src, src_len);
        Parser parser;
        parser_init(&parser, fid, &sm, &arena, &interner, &bag);
        mod = parser_parse_module(&parser);
    } else {
        mod = module_load_root(opts->input_path, &sm, &arena, &interner, &bag);
    }

    if (diag_has_errors(&bag) || mod == NULL) {
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    if (opts->emit == WARD_EMIT_AST) {
        if (out_stream != NULL) {
            size_t needed = ast_dump_module(mod, &interner, NULL, 0);
            char *ast_buf = arena_alloc_aligned(&arena, needed + 1, 1);
            if (ast_buf != NULL) {
                (void)ast_dump_module(mod, &interner, ast_buf, needed + 1);
                fputs(ast_buf, out_stream);
            }
        }
        arena_free_all(&arena);
        return 0;
    }

    ComptimeConfig ct_cfg;
    memset(&ct_cfg, 0, sizeof(ct_cfg));
    mod = mono_module_with_config(mod, &arena, &interner, &bag, &ct_cfg);
    if (diag_has_errors(&bag) || mod == NULL) {
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    SemaModule *sema = sema_check_module(mod, &arena, &interner, &bag);
    if (diag_has_errors(&bag) || sema == NULL) {
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    MirModule *mir = mir_lower_module(sema, &arena, &interner);
    if (mir == NULL) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "MIR lowering failed");
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    if (!borrowck_check_module(mir, &bag) || diag_has_errors(&bag)) {
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    if (opts->cmd == WARD_CMD_CHECK) {
        arena_free_all(&arena);
        return 0;
    }

    mir_drop_elaborate(mir, &interner);

    if (opts->emit == WARD_EMIT_MIR) {
        if (out_stream != NULL) {
            size_t needed = mir_dump_module(mir, NULL, 0);
            char *mir_buf = arena_alloc_aligned(&arena, needed + 1, 1);
            if (mir_buf != NULL) {
                (void)mir_dump_module(mir, mir_buf, needed + 1);
                fputs(mir_buf, out_stream);
            }
        }
        arena_free_all(&arena);
        return 0;
    }

    size_t c_needed = codegen_c_module(mir, NULL, 0);
    char *c_src = arena_alloc_aligned(&arena, c_needed + 1, 1);
    if (c_src == NULL) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "out of memory during C11 code generation");
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }
    (void)codegen_c_module(mir, c_src, c_needed + 1);

    if (opts->emit == WARD_EMIT_C) {
        if (out_stream != NULL) {
            fputs(c_src, out_stream);
        }
        arena_free_all(&arena);
        return 0;
    }

    char tmp_dir[512];
    if (ward_plat_mkdtemp("ward_drv_", tmp_dir, sizeof(tmp_dir)) != 0) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "failed to create temporary directory: %s", strerror(errno));
        emit_diag_bag(&sm, &bag, err_stream);
        arena_free_all(&arena);
        return 1;
    }

    char c_path[640];
    (void)snprintf(c_path, sizeof(c_path), "%s/ward_out.c", tmp_dir);

    if (write_text_file(c_path, c_src) != 0) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "failed to write temporary C file '%s': %s", c_path,
                   strerror(errno));
        emit_diag_bag(&sm, &bag, err_stream);
        (void)ward_plat_remove_file(c_path);
        (void)ward_plat_rmdir(tmp_dir);
        arena_free_all(&arena);
        return 1;
    }

    char default_out[512];
    char run_bin_path[640];
    const char *bin_path = NULL;

    if (opts->cmd == WARD_CMD_RUN) {
        (void)snprintf(run_bin_path, sizeof(run_bin_path), "%s/ward_prog%s",
                       tmp_dir, WARD_EXE_SUFFIX);
        bin_path = run_bin_path;
    } else {
        if (opts->output_path != NULL && opts->output_path[0] != '\0') {
            bin_path = opts->output_path;
        } else {
            derive_default_output(opts->input_path, default_out,
                                  sizeof(default_out));
            bin_path = default_out;
        }
    }

    char cc_err[1024];
    int cc_rc = ward_cc_compile_c11(opts->cc_path, c_path, bin_path, cc_err,
                                    sizeof(cc_err));
    (void)ward_plat_remove_file(c_path);

    if (cc_rc != 0) {
        diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "C compiler failed: %s",
                   cc_err[0] != '\0' ? cc_err : "unknown error");
        emit_diag_bag(&sm, &bag, err_stream);
        if (opts->cmd == WARD_CMD_RUN) {
            (void)ward_plat_remove_file(run_bin_path);
        }
        (void)ward_plat_rmdir(tmp_dir);
        arena_free_all(&arena);
        return 1;
    }

    int result = 0;
    if (opts->cmd == WARD_CMD_RUN) {
        int child_exit = 1;
        int exec_rc = ward_exec_binary_args(run_bin_path, opts->run_args,
                                            opts->run_arg_count, &child_exit);
        (void)ward_plat_remove_file(run_bin_path);
        (void)ward_plat_rmdir(tmp_dir);
        if (exec_rc != 0) {
            diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                       "failed to execute compiled binary");
            emit_diag_bag(&sm, &bag, err_stream);
            arena_free_all(&arena);
            return 1;
        }
        result = child_exit;
    } else {
        (void)ward_plat_rmdir(tmp_dir);
    }

    arena_free_all(&arena);
    return result;
}
