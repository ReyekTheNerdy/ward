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
                "[--emit=ast|mir|c] [-o <out>]");
        return false;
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
        if (strncmp(arg, "--emit=", 7) == 0) {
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
    size_t visited_count;
    size_t visited_cap;

    AstModule **modules;
    size_t module_count;
    size_t module_cap;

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

static bool load_scroll_rec(ScrollGraph *g, const char *dir, bool is_root) {
    const char *canon = canonical_dir(g->arena, dir);
    for (size_t i = 0; i < g->visited_count; i++) {
        if (strcmp(g->visited_dirs[i], canon) == 0) {
            if (g->visit_state[i] == 1) {
                diag_error(g->diags, "E0602", span_make(FILE_ID_INVALID, 0, 0),
                           "cyclic scroll dependency involving '%s'", canon);
                return false;
            }
            return true; /* already loaded */
        }
    }

    if (g->visited_count == g->visited_cap) {
        size_t ncap = g->visited_cap == 0 ? 8 : g->visited_cap * 2;
        const char **nd = ARENA_NEW_ARRAY(g->arena, const char *, ncap);
        uint8_t *ns = ARENA_NEW_ARRAY(g->arena, uint8_t, ncap);
        if (g->visited_count > 0) {
            memcpy(nd, g->visited_dirs, g->visited_count * sizeof(const char *));
            memcpy(ns, g->visit_state, g->visited_count * sizeof(uint8_t));
        }
        g->visited_dirs = nd;
        g->visit_state = ns;
        g->visited_cap = ncap;
    }
    size_t v_idx = g->visited_count++;
    g->visited_dirs[v_idx] = canon;
    g->visit_state[v_idx] = 1;

    ScrollManifest *m = scroll_manifest_load(canon, g->sm, g->arena, g->diags);
    if (m == NULL) {
        return false;
    }
    if (is_root) {
        g->root = m;
    }

    for (size_t i = 0; i < m->dep_count; i++) {
        if (!load_scroll_rec(g, m->deps[i].path, false)) {
            return false;
        }
    }

    /* Load and resolve this scroll's entry `.wd` file and any child `mod`s */
    AstModule *mod = module_load_root(m->entry, g->sm, g->arena, g->interner,
                                      g->diags);
    if (diag_has_errors(g->diags) || mod == NULL) {
        return false;
    }

    if (g->module_count == g->module_cap) {
        size_t ncap = g->module_cap == 0 ? 8 : g->module_cap * 2;
        AstModule **nm = ARENA_NEW_ARRAY(g->arena, AstModule *, ncap);
        if (g->module_count > 0) {
            memcpy(nm, g->modules, g->module_count * sizeof(AstModule *));
        }
        g->modules = nm;
        g->module_cap = ncap;
    }
    g->modules[g->module_count++] = mod;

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

    g->visit_state[v_idx] = 2;
    return true;
}

static AstModule *merge_modules(Arena *arena, AstModule *const *mods,
                                size_t count) {
    size_t total = 0;
    for (size_t i = 0; i < count; i++) {
        total += mods[i]->item_count;
    }
    AstModule *out = ARENA_NEW(arena, AstModule);
    if (out == NULL) {
        return NULL;
    }
    out->file_id = count > 0 ? mods[count - 1]->file_id : FILE_ID_INVALID;
    out->item_count = 0;
    if (total > 0) {
        out->items = ARENA_NEW_ARRAY(arena, AstItem *, total);
        SymId *seen_ext_fn = ARENA_NEW_ARRAY(arena, SymId, total);
        size_t seen_ext_fn_count = 0;
        SymId *seen_ext_st = ARENA_NEW_ARRAY(arena, SymId, total);
        size_t seen_ext_st_count = 0;
        for (size_t i = 0; i < count; i++) {
            for (size_t j = 0; j < mods[i]->item_count; j++) {
                AstItem *item = mods[i]->items[j];
                if (item->kind == AST_ITEM_EXTERN_FN) {
                    bool dup = false;
                    for (size_t k = 0; k < seen_ext_fn_count; k++) {
                        if (seen_ext_fn[k] == item->name) {
                            dup = true;
                            break;
                        }
                    }
                    if (dup) {
                        continue;
                    }
                    seen_ext_fn[seen_ext_fn_count++] = item->name;
                } else if (item->kind == AST_ITEM_EXTERN_STRUCT) {
                    bool dup = false;
                    for (size_t k = 0; k < seen_ext_st_count; k++) {
                        if (seen_ext_st[k] == item->name) {
                            dup = true;
                            break;
                        }
                    }
                    if (dup) {
                        continue;
                    }
                    seen_ext_st[seen_ext_st_count++] = item->name;
                }
                out->items[out->item_count++] = item;
            }
        }
    }
    return out;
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

int ward_driver_run(const WardOptions *opts, FILE *out_stream,
                    FILE *err_stream) {
    if (opts == NULL) {
        if (err_stream != NULL) {
            fprintf(err_stream, "error: invalid driver options\n");
        }
        return 1;
    }

    if (opts->cmd == WARD_CMD_CLEAN) {
        const char *base =
            (opts->input_path != NULL && opts->input_path[0] != '\0')
                ? opts->input_path
                : ".";
        char ward_dir[512];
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

    Interner interner;
    interner_init(&interner, &arena, 128);

    const char *scroll_dir = detect_scroll_dir(&arena, opts->input_path);
    ScrollGraph graph;
    memset(&graph, 0, sizeof(graph));
    AstModule *mod = NULL;
    ComptimeConfig ct_cfg;
    memset(&ct_cfg, 0, sizeof(ct_cfg));

    if (scroll_dir != NULL) {
        graph.arena = &arena;
        graph.sm = &sm;
        graph.interner = &interner;
        graph.diags = &bag;
        if (!load_scroll_rec(&graph, scroll_dir, true) ||
            diag_has_errors(&bag)) {
            emit_diag_bag(&sm, &bag, err_stream);
            arena_free_all(&arena);
            return 1;
        }
        mod = merge_modules(&arena, graph.modules, graph.module_count);
        ct_cfg.enabled_features = scroll_manifest_enabled_features(
            graph.root, &arena, &ct_cfg.enabled_feature_count);
    } else {
        if (opts->input_path == NULL) {
            diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                       "missing input file (and no scroll.toml found in "
                       "current directory)");
            emit_diag_bag(&sm, &bag, err_stream);
            arena_free_all(&arena);
            return 1;
        }
        if (opts->emit == WARD_EMIT_AST) {
            size_t src_len = 0;
            char *src = read_file_to_arena(&arena, opts->input_path, &src_len);
            if (src == NULL) {
                diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                           "could not read input file '%s': %s",
                           opts->input_path, strerror(errno));
                emit_diag_bag(&sm, &bag, err_stream);
                arena_free_all(&arena);
                return 1;
            }
            FileId fid = source_map_add(&sm, opts->input_path, src, src_len);
            Parser parser;
            parser_init(&parser, fid, &sm, &arena, &interner, &bag);
            mod = parser_parse_module(&parser);
        } else {
            mod = module_load_root(opts->input_path, &sm, &arena, &interner,
                                   &bag);
        }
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

    /* Scroll manifest build/run -> build into <root>/.ward/build/ with [c-dependencies] */
    if (scroll_dir != NULL && graph.root != NULL) {
        char ward_dir[512];
        char build_dir[544];
        char c_path[640];
        char default_bin[640];
        (void)snprintf(ward_dir, sizeof(ward_dir), "%s/.ward", graph.root->dir);
        (void)snprintf(build_dir, sizeof(build_dir), "%s/build", ward_dir);
        if (ensure_dir(ward_dir) != 0 || ensure_dir(build_dir) != 0) {
            diag_error(&bag, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                       "failed to create build directory '%s': %s", build_dir,
                       strerror(errno));
            emit_diag_bag(&sm, &bag, err_stream);
            arena_free_all(&arena);
            return 1;
        }
        (void)snprintf(c_path, sizeof(c_path), "%s/%s.c", build_dir,
                       graph.root->name);
        (void)snprintf(default_bin, sizeof(default_bin), "%s/%s%s", build_dir,
                       graph.root->name, WARD_EXE_SUFFIX);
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
                char obuf[640];
                (void)snprintf(obuf, sizeof(obuf), "%s/cdep_%zu_%zu.o",
                               build_dir, di, si);
                const char *opath = arena_strndup(&arena, obuf, strlen(obuf));

                char *argv[256];
                size_t argc = 0;
                argv[argc++] = (char *)cc;
                argv[argc++] = (char *)"-std=c11";
                append_env_cc_flags(&arena, argv, &argc, 250);
                for (size_t ii = 0; ii < cd->include_count && argc + 2 < 250;
                     ii++) {
                    char iflag[640];
                    (void)snprintf(iflag, sizeof(iflag), "-I%s",
                                   cd->includes[ii]);
                    argv[argc++] =
                        arena_strndup(&arena, iflag, strlen(iflag));
                }
                for (size_t df = 0; df < cd->define_count && argc + 2 < 250;
                     df++) {
                    char dflag[256];
                    (void)snprintf(dflag, sizeof(dflag), "-D%s",
                                   cd->defines[df]);
                    argv[argc++] =
                        arena_strndup(&arena, dflag, strlen(dflag));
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
            for (size_t li = 0; li < cd->link_count && link_argc + 1 < 255;
                 li++) {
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

        int result = 0;
        if (opts->cmd == WARD_CMD_RUN) {
            int child_exit = 1;
            int exec_rc = ward_exec_binary(bin_path, &child_exit);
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

    /* Single-file mode */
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
        int exec_rc = ward_exec_binary(run_bin_path, &child_exit);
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
