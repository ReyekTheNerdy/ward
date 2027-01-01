#include "ward/module.h"

#include "ward/parser.h"
#include "ward/platform.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

typedef struct ModExport {
    SymId local_name;
    SymId canonical_name;
    bool is_pub;
    AstItemKind kind;
} ModExport;

typedef struct ModImport {
    SymId local_name;
    SymId canonical_name;
    AstItemKind kind;
} ModImport;

typedef struct ModChild {
    SymId name;
    uint32_t mod_id;
    bool is_pub;
    Span span;
} ModChild;

typedef struct ModExtDep {
    SymId alias;
    uint32_t target_mod_id;
} ModExtDep;

typedef struct ModDef {
    uint32_t id;             /* 1-based unique ID across all loaded scrolls */
    uint32_t scroll_root_id; /* ModDef.id of this module's own scroll root */
    SymId name;              /* SYM_INVALID for root scroll root */
    const char *prefix;
    const char *file_path;
    const char *dir_path;
    bool is_mod_rs_style;
    FileId file_id;
    AstModule *ast;
    uint32_t parent_id; /* 0 for any scroll root */

    ModChild *children;
    size_t child_count;
    size_t child_cap;

    ModExtDep *ext_deps; /* populated on scroll roots from [dependencies] */
    size_t ext_dep_count;

    ModExport *exports;
    size_t export_count;
    size_t export_cap;

    ModImport *imports;
    size_t import_count;
    size_t import_cap;
} ModDef;

typedef struct ModLoader {
    Arena *arena;
    SourceMap *sm;
    Interner *interner;
    DiagBag *diags;

    SymId sym_super;
    SymId sym_scroll;

    ModDef **mods;
    size_t mod_count;
    size_t mod_cap;

    const char **visiting;
    size_t visiting_count;
    size_t visiting_cap;
} ModLoader;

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
    if (len > 0 && fread(buf, 1, len, f) != len) {
        fclose(f);
        return NULL;
    }
    buf[len] = '\0';
    fclose(f);
    if (out_len != NULL) {
        *out_len = len;
    }
    return buf;
}

static const char *canonical_path(Arena *arena, const char *path) {
    char resolved[4096];
    if (ward_plat_realpath(path, resolved, sizeof(resolved))) {
        return arena_strndup(arena, resolved, strlen(resolved));
    }
    return arena_strndup(arena, path, strlen(path));
}

static const char *dir_of_path(Arena *arena, const char *path) {
    const char *slash = strrchr(path, '/');
#ifdef _WIN32
    const char *bslash = strrchr(path, '\\');
    if (bslash != NULL && (slash == NULL || bslash > slash)) {
        slash = bslash;
    }
#endif
    if (slash == NULL) {
        return ".";
    }
    if (slash == path) {
        return "/";
    }
    return arena_strndup(arena, path, (size_t)(slash - path));
}

static ModDef *get_mod(const ModLoader *ld, uint32_t id) {
    if (id == 0 || id > ld->mod_count) {
        return NULL;
    }
    return ld->mods[id - 1];
}

static void mod_add_export(Arena *arena, ModDef *m, SymId local_name,
                           SymId canonical_name, bool is_pub,
                           AstItemKind kind) {
    for (size_t i = 0; i < m->export_count; i++) {
        if (m->exports[i].local_name == local_name) {
            return;
        }
    }
    if (m->export_count == m->export_cap) {
        size_t ncap = m->export_cap == 0 ? 8 : m->export_cap * 2;
        ModExport *ne = ARENA_NEW_ARRAY(arena, ModExport, ncap);
        if (ne == NULL) {
            return;
        }
        if (m->export_count > 0) {
            memcpy(ne, m->exports, m->export_count * sizeof(ModExport));
        }
        m->exports = ne;
        m->export_cap = ncap;
    }
    m->exports[m->export_count].local_name = local_name;
    m->exports[m->export_count].canonical_name = canonical_name;
    m->exports[m->export_count].is_pub = is_pub;
    m->exports[m->export_count].kind = kind;
    m->export_count++;
}

static const ModExport *mod_find_export(const ModDef *m, SymId name) {
    if (m == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < m->export_count; i++) {
        if (m->exports[i].local_name == name) {
            return &m->exports[i];
        }
    }
    return NULL;
}

static void mod_add_import(Arena *arena, ModDef *m, SymId local_name,
                           SymId canonical_name, AstItemKind kind) {
    for (size_t i = 0; i < m->import_count; i++) {
        if (m->imports[i].local_name == local_name) {
            m->imports[i].canonical_name = canonical_name;
            m->imports[i].kind = kind;
            return;
        }
    }
    if (m->import_count == m->import_cap) {
        size_t ncap = m->import_cap == 0 ? 8 : m->import_cap * 2;
        ModImport *ni = ARENA_NEW_ARRAY(arena, ModImport, ncap);
        if (ni == NULL) {
            return;
        }
        if (m->import_count > 0) {
            memcpy(ni, m->imports, m->import_count * sizeof(ModImport));
        }
        m->imports = ni;
        m->import_cap = ncap;
    }
    m->imports[m->import_count].local_name = local_name;
    m->imports[m->import_count].canonical_name = canonical_name;
    m->imports[m->import_count].kind = kind;
    m->import_count++;
}

static const ModImport *mod_find_import(const ModDef *m, SymId name) {
    if (m == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < m->import_count; i++) {
        if (m->imports[i].local_name == name) {
            return &m->imports[i];
        }
    }
    return NULL;
}

static const ModChild *mod_find_child(const ModDef *m, SymId name) {
    if (m == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < m->child_count; i++) {
        if (m->children[i].name == name) {
            return &m->children[i];
        }
    }
    return NULL;
}

static const ModExtDep *mod_find_ext_dep(const ModDef *m, SymId alias) {
    if (m == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < m->ext_dep_count; i++) {
        if (m->ext_deps[i].alias == alias) {
            return &m->ext_deps[i];
        }
    }
    return NULL;
}

static const char *sanitize_scroll_prefix(Arena *arena, const char *name) {
    if (name == NULL || name[0] == '\0') {
        return "";
    }
    size_t len = strlen(name);
    char *out = arena_alloc_aligned(arena, len + 1, 1);
    if (out == NULL) {
        return "";
    }
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_';
        out[i] = ok ? c : '_';
    }
    out[len] = '\0';
    return out;
}

static void mod_add_child(Arena *arena, ModDef *m, SymId name, uint32_t mod_id,
                          bool is_pub, Span span) {
    if (m->child_count == m->child_cap) {
        size_t ncap = m->child_cap == 0 ? 4 : m->child_cap * 2;
        ModChild *nc = ARENA_NEW_ARRAY(arena, ModChild, ncap);
        if (nc == NULL) {
            return;
        }
        if (m->child_count > 0) {
            memcpy(nc, m->children, m->child_count * sizeof(ModChild));
        }
        m->children = nc;
        m->child_cap = ncap;
    }
    m->children[m->child_count].name = name;
    m->children[m->child_count].mod_id = mod_id;
    m->children[m->child_count].is_pub = is_pub;
    m->children[m->child_count].span = span;
    m->child_count++;
}

static SymId make_canonical_sym(ModLoader *ld, const ModDef *m,
                                const AstItem *item) {
    if (m->prefix[0] == '\0' || item->kind == AST_ITEM_EXTERN_FN ||
        item->kind == AST_ITEM_EXTERN_STRUCT) {
        return item->name;
    }
    const char *orig = interner_cstr(ld->interner, item->name);
    char buf[512];
    (void)snprintf(buf, sizeof(buf), "%s__%s", m->prefix,
                   orig != NULL ? orig : "");
    return interner_intern_cstr(ld->interner, buf);
}

static bool resolve_child_file(ModLoader *ld, const ModDef *parent,
                               const char *cname, Span decl_span,
                               char *out_path, size_t out_cap,
                               bool *out_is_mod_rs) {
    char cand_file[1024];
    char cand_dir[1024];

    if (!parent->is_mod_rs_style && parent->name != SYM_INVALID) {
        const char *pname = interner_cstr(ld->interner, parent->name);
        (void)snprintf(cand_file, sizeof(cand_file), "%s/%s/%s.wd",
                       parent->dir_path, pname, cname);
        (void)snprintf(cand_dir, sizeof(cand_dir), "%s/%s/%s/mod.wd",
                       parent->dir_path, pname, cname);
        bool has_f = ward_plat_is_file(cand_file);
        bool has_d = ward_plat_is_file(cand_dir);
        if (has_f && has_d) {
            diag_error(ld->diags, "E0312", decl_span,
                       "ambiguous module '%s': both '%s' and '%s' exist", cname,
                       cand_file, cand_dir);
            return false;
        }
        if (has_f) {
            (void)snprintf(out_path, out_cap, "%s", cand_file);
            *out_is_mod_rs = false;
            return true;
        }
        if (has_d) {
            (void)snprintf(out_path, out_cap, "%s", cand_dir);
            *out_is_mod_rs = true;
            return true;
        }
    }

    (void)snprintf(cand_file, sizeof(cand_file), "%s/%s.wd", parent->dir_path,
                   cname);
    (void)snprintf(cand_dir, sizeof(cand_dir), "%s/%s/mod.wd", parent->dir_path,
                   cname);
    bool has_f = ward_plat_is_file(cand_file);
    bool has_d = ward_plat_is_file(cand_dir);
    if (has_f && has_d) {
        diag_error(ld->diags, "E0312", decl_span,
                   "ambiguous module '%s': both '%s' and '%s' exist", cname,
                   cand_file, cand_dir);
        return false;
    }
    if (has_f) {
        (void)snprintf(out_path, out_cap, "%s", cand_file);
        *out_is_mod_rs = false;
        return true;
    }
    if (has_d) {
        (void)snprintf(out_path, out_cap, "%s", cand_dir);
        *out_is_mod_rs = true;
        return true;
    }

    diag_error(ld->diags, "E0312", decl_span,
               "module file not found for 'mod %s' (looked for '%s' and '%s')",
               cname, cand_file, cand_dir);
    return false;
}

static uint32_t load_module_rec(ModLoader *ld, const char *file_path,
                                SymId mod_name, uint32_t parent_id,
                                uint32_t scroll_root_id, const char *prefix,
                                bool is_mod_rs_style, Span decl_span) {
    const char *canon = canonical_path(ld->arena, file_path);

    for (size_t i = 0; i < ld->visiting_count; i++) {
        if (strcmp(ld->visiting[i], canon) == 0) {
            const char *mname = mod_name != SYM_INVALID
                                    ? interner_cstr(ld->interner, mod_name)
                                    : file_path;
            diag_error(ld->diags, "E0312", decl_span,
                       "circular module dependency involving '%s'",
                       mname != NULL ? mname : file_path);
            return 0;
        }
    }

    size_t src_len = 0;
    char *src = read_file_to_arena(ld->arena, file_path, &src_len);
    if (src == NULL) {
        diag_error(ld->diags, "E0000", decl_span,
                   parent_id == 0 ? "could not read input file '%s': %s"
                                  : "could not read module file '%s': %s",
                   file_path, strerror(errno));
        return 0;
    }

    if (ld->visiting_count == ld->visiting_cap) {
        size_t ncap = ld->visiting_cap == 0 ? 8 : ld->visiting_cap * 2;
        const char **nv = ARENA_NEW_ARRAY(ld->arena, const char *, ncap);
        if (nv == NULL) {
            return 0;
        }
        if (ld->visiting_count > 0) {
            memcpy(nv, ld->visiting, ld->visiting_count * sizeof(const char *));
        }
        ld->visiting = nv;
        ld->visiting_cap = ncap;
    }
    ld->visiting[ld->visiting_count++] = canon;

    FileId fid = source_map_add(ld->sm, file_path, src, src_len);
    Parser parser;
    parser_init(&parser, fid, ld->sm, ld->arena, ld->interner, ld->diags);
    AstModule *ast = parser_parse_module(&parser);
    if (ast == NULL) {
        ld->visiting_count--;
        return 0;
    }

    ModDef *m = ARENA_NEW(ld->arena, ModDef);
    if (m == NULL) {
        ld->visiting_count--;
        return 0;
    }
    if (ld->mod_count == ld->mod_cap) {
        size_t ncap = ld->mod_cap == 0 ? 8 : ld->mod_cap * 2;
        ModDef **nm = ARENA_NEW_ARRAY(ld->arena, ModDef *, ncap);
        if (nm == NULL) {
            ld->visiting_count--;
            return 0;
        }
        if (ld->mod_count > 0) {
            memcpy(nm, ld->mods, ld->mod_count * sizeof(ModDef *));
        }
        ld->mods = nm;
        ld->mod_cap = ncap;
    }

    m->id = (uint32_t)(ld->mod_count + 1);
    m->scroll_root_id = scroll_root_id != 0 ? scroll_root_id : m->id;
    m->name = mod_name;
    m->prefix = prefix;
    m->file_path = canon;
    m->dir_path = dir_of_path(ld->arena, canon);
    m->is_mod_rs_style = is_mod_rs_style;
    m->file_id = fid;
    m->ast = ast;
    m->parent_id = parent_id;
    ld->mods[ld->mod_count++] = m;

    /* Pass A: stamp owner_mod_id and register direct item declarations */
    for (size_t i = 0; i < ast->item_count; i++) {
        AstItem *item = ast->items[i];
        item->owner_mod_id = m->id;
        if (item->kind == AST_ITEM_IMPL) {
            for (size_t j = 0; j < item->method_count; j++) {
                item->methods[j]->owner_mod_id = m->id;
            }
            continue;
        }
        if (item->kind == AST_ITEM_MOD || item->kind == AST_ITEM_USE) {
            continue;
        }
        SymId csym = make_canonical_sym(ld, m, item);
        mod_add_export(ld->arena, m, item->name, csym, item->is_pub,
                       item->kind);
    }

    /* Pass B: recursively load child `mod foo;` declarations */
    for (size_t i = 0; i < ast->item_count; i++) {
        AstItem *item = ast->items[i];
        if (item->kind != AST_ITEM_MOD) {
            continue;
        }
        if (mod_find_child(m, item->name) != NULL) {
            diag_error(ld->diags, "E0301", item->name_span,
                       "duplicate module declaration '%s'",
                       interner_cstr(ld->interner, item->name));
            continue;
        }
        const char *cname = interner_cstr(ld->interner, item->name);
        char child_path[1024];
        bool child_mod_rs = false;
        if (!resolve_child_file(ld, m, cname, item->span, child_path,
                                sizeof(child_path), &child_mod_rs)) {
            continue;
        }
        char pbuf[512];
        if (m->prefix[0] == '\0') {
            (void)snprintf(pbuf, sizeof(pbuf), "%s", cname);
        } else {
            (void)snprintf(pbuf, sizeof(pbuf), "%s__%s", m->prefix, cname);
        }
        const char *child_prefix = arena_strndup(ld->arena, pbuf, strlen(pbuf));
        uint32_t cid = load_module_rec(ld, child_path, item->name, m->id,
                                       m->scroll_root_id, child_prefix,
                                       child_mod_rs, item->span);
        if (cid != 0) {
            mod_add_child(ld->arena, m, item->name, cid, item->is_pub,
                          item->span);
        }
    }

    ld->visiting_count--;
    return m->id;
}

static bool mod_is_ancestor_or_self(const ModLoader *ld, uint32_t ancestor_id,
                                    uint32_t mod_id) {
    uint32_t cur = mod_id;
    while (cur != 0) {
        if (cur == ancestor_id) {
            return true;
        }
        const ModDef *m = get_mod(ld, cur);
        if (m == NULL) {
            break;
        }
        cur = m->parent_id;
    }
    return false;
}

static bool seg_starts_module_in(const ModLoader *ld, const ModDef *from,
                                 SymId seg) {
    if (seg == ld->sym_super && from->parent_id != 0) {
        return true;
    }
    if (seg == ld->sym_scroll) {
        return true;
    }
    if (mod_find_child(from, seg) != NULL) {
        return true;
    }
    const ModDef *sroot = get_mod(ld, from->scroll_root_id);
    return mod_find_ext_dep(sroot, seg) != NULL;
}

static ModDef *resolve_mod_path(ModLoader *ld, const ModDef *from,
                                const SymId *segs, const Span *spans,
                                size_t seg_count) {
    ModDef *cur = get_mod(ld, from->id);
    for (size_t i = 0; i < seg_count; i++) {
        SymId s = segs[i];
        if (i == 0 && s == ld->sym_super) {
            if (cur->parent_id == 0) {
                diag_error(ld->diags, "E0302", spans[i],
                           "root module has no 'super' parent module");
                return NULL;
            }
            cur = get_mod(ld, cur->parent_id);
            continue;
        }
        if (i == 0 && s == ld->sym_scroll) {
            cur = get_mod(ld, from->scroll_root_id);
            continue;
        }
        const ModChild *ch = mod_find_child(cur, s);
        if (ch == NULL) {
            if (i == 0) {
                const ModDef *sroot = get_mod(ld, from->scroll_root_id);
                const ModExtDep *ext = mod_find_ext_dep(sroot, s);
                if (ext != NULL) {
                    cur = get_mod(ld, ext->target_mod_id);
                    continue;
                }
            }
            diag_error(ld->diags, "E0302", spans[i], "unresolved module '%s'",
                       interner_cstr(ld->interner, s));
            return NULL;
        }
        if (!ch->is_pub && !mod_is_ancestor_or_self(ld, cur->id, from->id)) {
            diag_error(ld->diags, "E0311", spans[i], "module '%s' is private",
                       interner_cstr(ld->interner, s));
            return NULL;
        }
        cur = get_mod(ld, ch->mod_id);
    }
    return cur;
}

static const ModExport *resolve_item_in_target(ModLoader *ld,
                                               const ModDef *from,
                                               const ModDef *target,
                                               SymId item_name, Span span) {
    const ModExport *exp = mod_find_export(target, item_name);
    if (exp == NULL) {
        const char *mname = target->name != SYM_INVALID
                                ? interner_cstr(ld->interner, target->name)
                                : "root";
        diag_error(ld->diags, "E0302", span,
                   "unresolved item '%s' in module '%s'",
                   interner_cstr(ld->interner, item_name), mname);
        return NULL;
    }
    if (!exp->is_pub && !mod_is_ancestor_or_self(ld, target->id, from->id)) {
        const char *mname = target->name != SYM_INVALID
                                ? interner_cstr(ld->interner, target->name)
                                : "root";
        diag_error(ld->diags, "E0311", span,
                   "item '%s' in module '%s' is private",
                   interner_cstr(ld->interner, item_name), mname);
        return NULL;
    }
    return exp;
}

/* Post-order resolution of `use` declarations so child `pub use` re-exports
 * are available to parents. */
static void resolve_uses_postorder(ModLoader *ld, ModDef *m) {
    for (size_t i = 0; i < m->child_count; i++) {
        ModDef *child = get_mod(ld, m->children[i].mod_id);
        if (child != NULL) {
            resolve_uses_postorder(ld, child);
        }
    }

    for (size_t i = 0; i < m->ast->item_count; i++) {
        AstItem *item = m->ast->items[i];
        if (item->kind != AST_ITEM_USE) {
            continue;
        }
        ModDef *target = resolve_mod_path(ld, m, item->use_path,
                                          item->use_path_spans,
                                          item->use_path_len);
        if (target == NULL) {
            continue;
        }
        for (size_t k = 0; k < item->use_name_count; k++) {
            const ModExport *exp = resolve_item_in_target(
                ld, m, target, item->use_names[k], item->use_name_spans[k]);
            if (exp == NULL) {
                continue;
            }
            SymId local_name = (item->use_aliases != NULL &&
                                item->use_aliases[k] != SYM_INVALID)
                                   ? item->use_aliases[k]
                                   : item->use_names[k];
            Span local_span = (item->use_aliases != NULL &&
                               item->use_aliases[k] != SYM_INVALID)
                                  ? item->use_alias_spans[k]
                                  : item->use_name_spans[k];
            const ModImport *prev_imp = mod_find_import(m, local_name);
            if (prev_imp != NULL &&
                prev_imp->canonical_name != exp->canonical_name) {
                diag_error(ld->diags, "E0301", local_span,
                           "duplicate import '%s'; use 'as' to rename",
                           interner_cstr(ld->interner, local_name));
                continue;
            }
            mod_add_import(ld->arena, m, local_name, exp->canonical_name,
                           exp->kind);
            if (item->is_pub) {
                mod_add_export(ld->arena, m, local_name, exp->canonical_name,
                               true, exp->kind);
            }
        }
    }
}

/* ---------- AST Name Rewriter per Module ---------- */

typedef struct RewriteCtx {
    ModLoader *ld;
    ModDef *mod;
    SymId *locals;
    size_t local_count;
    size_t local_cap;
    uint32_t depth;
} RewriteCtx;

#define RW_MAX_DEPTH 512u

static void rw_push_local(RewriteCtx *rc, SymId sym) {
    if (sym == SYM_INVALID) {
        return;
    }
    if (rc->local_count == rc->local_cap) {
        size_t ncap = rc->local_cap == 0 ? 16 : rc->local_cap * 2;
        SymId *nl = ARENA_NEW_ARRAY(rc->ld->arena, SymId, ncap);
        if (nl == NULL) {
            return;
        }
        if (rc->local_count > 0) {
            memcpy(nl, rc->locals, rc->local_count * sizeof(SymId));
        }
        rc->locals = nl;
        rc->local_cap = ncap;
    }
    rc->locals[rc->local_count++] = sym;
}

static bool rw_is_local(const RewriteCtx *rc, SymId sym) {
    for (size_t i = rc->local_count; i > 0; i--) {
        if (rc->locals[i - 1] == sym) {
            return true;
        }
    }
    return false;
}

static SymId rw_resolve_unqualified(const RewriteCtx *rc, SymId sym) {
    const ModExport *exp = mod_find_export(rc->mod, sym);
    if (exp != NULL) {
        return exp->canonical_name;
    }
    const ModImport *imp = mod_find_import(rc->mod, sym);
    if (imp != NULL) {
        return imp->canonical_name;
    }
    return sym;
}

static SymId rw_resolve_qualified(RewriteCtx *rc, const SymId *mod_path,
                                  const Span *mod_spans, size_t mod_len,
                                  SymId name, Span name_span) {
    ModDef *target =
        resolve_mod_path(rc->ld, rc->mod, mod_path, mod_spans, mod_len);
    if (target == NULL) {
        return name;
    }
    const ModExport *exp =
        resolve_item_in_target(rc->ld, rc->mod, target, name, name_span);
    return exp != NULL ? exp->canonical_name : name;
}

static void rw_type(RewriteCtx *rc, AstType *ty);
static void rw_expr(RewriteCtx *rc, AstExpr *e);
static void rw_block(RewriteCtx *rc, AstBlock *blk);
static void rw_stmt(RewriteCtx *rc, AstStmt *s);
static void rw_fn_item(RewriteCtx *rc, AstItem *fn, bool rename_top);

static void rw_type_inner(RewriteCtx *rc, AstType *ty) {
    switch (ty->kind) {
    case AST_TYPE_UNIT:
    case AST_TYPE_TYPE:
        return;
    case AST_TYPE_NAMED:
        if (ty->as.named.mod_path_len > 0) {
            ty->as.named.name = rw_resolve_qualified(
                rc, ty->as.named.mod_path, ty->as.named.mod_path_spans,
                ty->as.named.mod_path_len, ty->as.named.name, ty->span);
            ty->as.named.mod_path = NULL;
            ty->as.named.mod_path_spans = NULL;
            ty->as.named.mod_path_len = 0;
        } else if (!rw_is_local(rc, ty->as.named.name)) {
            ty->as.named.name = rw_resolve_unqualified(rc, ty->as.named.name);
        }
        for (size_t i = 0; i < ty->as.named.type_arg_count; i++) {
            rw_type(rc, ty->as.named.type_args[i]);
        }
        return;
    case AST_TYPE_CALL:
        if (ty->as.type_call.mod_path_len > 0) {
            ty->as.type_call.callee = rw_resolve_qualified(
                rc, ty->as.type_call.mod_path, ty->as.type_call.mod_path_spans,
                ty->as.type_call.mod_path_len, ty->as.type_call.callee,
                ty->as.type_call.callee_span);
            ty->as.type_call.mod_path = NULL;
            ty->as.type_call.mod_path_spans = NULL;
            ty->as.type_call.mod_path_len = 0;
        } else if (!rw_is_local(rc, ty->as.type_call.callee)) {
            ty->as.type_call.callee =
                rw_resolve_unqualified(rc, ty->as.type_call.callee);
        }
        for (size_t i = 0; i < ty->as.type_call.arg_count; i++) {
            rw_expr(rc, ty->as.type_call.args[i]);
        }
        return;
    case AST_TYPE_PTR:
        rw_type(rc, ty->as.ptr.pointee);
        return;
    case AST_TYPE_REF:
        rw_type(rc, ty->as.ref.inner);
        return;
    case AST_TYPE_ARRAY:
        rw_type(rc, ty->as.array.elem);
        rw_expr(rc, ty->as.array.len_expr);
        return;
    case AST_TYPE_SLICE:
        rw_type(rc, ty->as.slice_elem);
        return;
    case AST_TYPE_DYN:
        if (ty->as.dyn.mod_path_len > 0) {
            ty->as.dyn.trait_name = rw_resolve_qualified(
                rc, ty->as.dyn.mod_path, ty->as.dyn.mod_path_spans,
                ty->as.dyn.mod_path_len, ty->as.dyn.trait_name,
                ty->as.dyn.trait_span);
            ty->as.dyn.mod_path = NULL;
            ty->as.dyn.mod_path_spans = NULL;
            ty->as.dyn.mod_path_len = 0;
        } else {
            ty->as.dyn.trait_name =
                rw_resolve_unqualified(rc, ty->as.dyn.trait_name);
        }
        return;
    case AST_TYPE_FN_PTR:
        for (size_t i = 0; i < ty->as.fn_ptr.param_count; i++) {
            rw_type(rc, ty->as.fn_ptr.param_types[i]);
        }
        rw_type(rc, ty->as.fn_ptr.ret_type);
        return;
    }
}

static void rw_type(RewriteCtx *rc, AstType *ty) {
    if (ty == NULL || rc->depth >= RW_MAX_DEPTH) {
        return;
    }
    rc->depth++;
    rw_type_inner(rc, ty);
    rc->depth--;
}

static void rw_pattern(RewriteCtx *rc, AstPattern *pat, bool push_bindings) {
    if (pat == NULL) {
        return;
    }
    if (pat->kind == AST_PAT_OR) {
        for (size_t i = 0; i < pat->alt_count; i++) {
            rw_pattern(rc, pat->alts[i], push_bindings);
        }
        return;
    }
    if (pat->kind == AST_PAT_VARIANT) {
        if (pat->mod_path_len > 0) {
            pat->type_name = rw_resolve_qualified(
                rc, pat->mod_path, pat->mod_path_spans, pat->mod_path_len,
                pat->type_name, pat->type_span);
            pat->mod_path = NULL;
            pat->mod_path_spans = NULL;
            pat->mod_path_len = 0;
        } else {
            pat->type_name = rw_resolve_unqualified(rc, pat->type_name);
        }
    }
    if (push_bindings) {
        for (size_t i = 0; i < pat->binding_count; i++) {
            rw_push_local(rc, pat->bindings[i]);
        }
    }
}

static void rw_path_expr(RewriteCtx *rc, AstExpr *e) {
    if (e->as.path.type_call != NULL) {
        rw_expr(rc, e->as.path.type_call);
        return;
    }
    /* Gather all segments: [type_name, member, extra_segs...] */
    SymId segs[18];
    Span spans[18];
    size_t total = 2 + e->as.path.extra_seg_count;
    if (total > 18) {
        total = 18;
    }
    segs[0] = e->as.path.type_name;
    spans[0] = e->as.path.type_span;
    segs[1] = e->as.path.member;
    spans[1] = e->as.path.member_span;
    for (size_t i = 2; i < total; i++) {
        segs[i] = e->as.path.extra_segs[i - 2];
        spans[i] = e->as.path.extra_seg_spans[i - 2];
    }

    if (seg_starts_module_in(rc->ld, rc->mod, segs[0])) {
        /* Walk child module chain as far as segments match modules. */
        ModDef *cur = get_mod(rc->ld, rc->mod->id);
        size_t idx = 0;
        while (idx + 1 < total) {
            SymId s = segs[idx];
            if (idx == 0 && s == rc->ld->sym_super) {
                if (cur->parent_id == 0) {
                    diag_error(rc->ld->diags, "E0302", spans[idx],
                               "root module has no 'super' parent module");
                    return;
                }
                cur = get_mod(rc->ld, cur->parent_id);
                idx++;
                continue;
            }
            if (idx == 0 && s == rc->ld->sym_scroll) {
                cur = get_mod(rc->ld, rc->mod->scroll_root_id);
                idx++;
                continue;
            }
            const ModChild *ch = mod_find_child(cur, s);
            if (ch == NULL) {
                if (idx == 0) {
                    const ModDef *sroot =
                        get_mod(rc->ld, rc->mod->scroll_root_id);
                    const ModExtDep *ext = mod_find_ext_dep(sroot, s);
                    if (ext != NULL) {
                        cur = get_mod(rc->ld, ext->target_mod_id);
                        idx++;
                        continue;
                    }
                }
                break;
            }
            if (!ch->is_pub &&
                !mod_is_ancestor_or_self(rc->ld, cur->id, rc->mod->id)) {
                diag_error(rc->ld->diags, "E0311", spans[idx],
                           "module '%s' is private",
                           interner_cstr(rc->ld->interner, s));
                return;
            }
            cur = get_mod(rc->ld, ch->mod_id);
            idx++;
        }

        if (idx == total - 1) {
            /* Module item: `mod_path::item` -> AST_EXPR_IDENT(canonical) */
            const ModExport *exp = resolve_item_in_target(
                rc->ld, rc->mod, cur, segs[idx], spans[idx]);
            if (exp != NULL) {
                e->kind = AST_EXPR_IDENT;
                e->as.ident = exp->canonical_name;
            }
            return;
        }
        if (idx == total - 2) {
            /* Type member: `mod_path::Type::member` -> AST_EXPR_PATH(canon, member) */
            const ModExport *exp = resolve_item_in_target(
                rc->ld, rc->mod, cur, segs[idx], spans[idx]);
            if (exp != NULL) {
                e->as.path.type_name = exp->canonical_name;
                e->as.path.type_span = spans[idx];
                e->as.path.member = segs[idx + 1];
                e->as.path.member_span = spans[idx + 1];
                e->as.path.extra_segs = NULL;
                e->as.path.extra_seg_spans = NULL;
                e->as.path.extra_seg_count = 0;
            }
            return;
        }
        diag_error(rc->ld->diags, "E0302", spans[idx],
                   "unresolved module '%s'",
                   interner_cstr(rc->ld->interner, segs[idx]));
        return;
    }

    /* Not a module path: e.g. `Enum::Variant`, `Struct::assoc`, `Option::Some` */
    if (!rw_is_local(rc, e->as.path.type_name)) {
        e->as.path.type_name =
            rw_resolve_unqualified(rc, e->as.path.type_name);
    }
}

static void rw_expr_inner(RewriteCtx *rc, AstExpr *e) {
    if (e == NULL) {
        return;
    }
    switch (e->kind) {
    case AST_EXPR_INT_LIT:
    case AST_EXPR_FLOAT_LIT:
    case AST_EXPR_CHAR_LIT:
    case AST_EXPR_BYTE_LIT:
    case AST_EXPR_BOOL_LIT:
    case AST_EXPR_STR_LIT:
    case AST_EXPR_UNIT_LIT:
        return;
    case AST_EXPR_IDENT:
        if (!rw_is_local(rc, e->as.ident)) {
            e->as.ident = rw_resolve_unqualified(rc, e->as.ident);
        }
        return;
    case AST_EXPR_PATH:
        rw_path_expr(rc, e);
        return;
    case AST_EXPR_UNARY:
        rw_expr(rc, e->as.unary.operand);
        return;
    case AST_EXPR_BINARY:
        rw_expr(rc, e->as.binary.lhs);
        rw_expr(rc, e->as.binary.rhs);
        return;
    case AST_EXPR_CALL:
        rw_expr(rc, e->as.call.callee);
        for (size_t i = 0; i < e->as.call.arg_count; i++) {
            rw_expr(rc, e->as.call.args[i]);
        }
        return;
    case AST_EXPR_FIELD:
        rw_expr(rc, e->as.field.base);
        return;
    case AST_EXPR_STRUCT_LIT:
        if (e->as.struct_lit.type_call != NULL) {
            rw_expr(rc, e->as.struct_lit.type_call);
        } else if (e->as.struct_lit.mod_path_len > 0) {
            e->as.struct_lit.type_name = rw_resolve_qualified(
                rc, e->as.struct_lit.mod_path, e->as.struct_lit.mod_path_spans,
                e->as.struct_lit.mod_path_len, e->as.struct_lit.type_name,
                e->as.struct_lit.type_span);
            e->as.struct_lit.mod_path = NULL;
            e->as.struct_lit.mod_path_spans = NULL;
            e->as.struct_lit.mod_path_len = 0;
        } else if (!rw_is_local(rc, e->as.struct_lit.type_name)) {
            e->as.struct_lit.type_name =
                rw_resolve_unqualified(rc, e->as.struct_lit.type_name);
        }
        for (size_t i = 0; i < e->as.struct_lit.field_count; i++) {
            rw_expr(rc, e->as.struct_lit.fields[i].value);
        }
        return;
    case AST_EXPR_MATCH:
        rw_expr(rc, e->as.match_expr.scrutinee);
        for (size_t i = 0; i < e->as.match_expr.arm_count; i++) {
            size_t saved = rc->local_count;
            rw_pattern(rc, e->as.match_expr.arms[i].pat, true);
            if (e->as.match_expr.arms[i].block_body != NULL) {
                rw_block(rc, e->as.match_expr.arms[i].block_body);
            }
            if (e->as.match_expr.arms[i].expr_body != NULL) {
                rw_expr(rc, e->as.match_expr.arms[i].expr_body);
            }
            rc->local_count = saved;
        }
        return;
    case AST_EXPR_TRY:
        rw_expr(rc, e->as.try_expr.operand);
        return;
    case AST_EXPR_COMPTIME_BLOCK:
        rw_block(rc, e->as.comptime_block);
        return;
    case AST_EXPR_UNSAFE_BLOCK:
        rw_block(rc, e->as.unsafe_block);
        return;
    case AST_EXPR_ANON_STRUCT:
        for (size_t i = 0; i < e->as.anon_struct.field_count; i++) {
            rw_type(rc, e->as.anon_struct.fields[i].type);
        }
        for (size_t i = 0; i < e->as.anon_struct.method_count; i++) {
            e->as.anon_struct.methods[i]->owner_mod_id = rc->mod->id;
            rw_fn_item(rc, e->as.anon_struct.methods[i], false);
        }
        for (size_t i = 0; i < e->as.anon_struct.trait_impl_count; i++) {
            AstItem *ti = e->as.anon_struct.trait_impls[i];
            ti->owner_mod_id = rc->mod->id;
            if (ti->trait_mod_path_len > 0) {
                ti->trait_name = rw_resolve_qualified(
                    rc, ti->trait_mod_path, ti->trait_mod_path_spans,
                    ti->trait_mod_path_len, ti->trait_name,
                    ti->trait_name_span);
                ti->trait_mod_path = NULL;
                ti->trait_mod_path_spans = NULL;
                ti->trait_mod_path_len = 0;
            } else if (ti->trait_name != SYM_INVALID) {
                ti->trait_name = rw_resolve_unqualified(rc, ti->trait_name);
            }
            for (size_t j = 0; j < ti->method_count; j++) {
                ti->methods[j]->owner_mod_id = rc->mod->id;
                rw_fn_item(rc, ti->methods[j], false);
            }
        }
        return;
    case AST_EXPR_TYPE_LIT:
        rw_type(rc, e->as.type_lit);
        return;
    case AST_EXPR_STATIC_REF:
        rw_expr(rc, e->as.static_ref.value);
        return;
    case AST_EXPR_ARRAY_REPEAT:
        rw_expr(rc, e->as.array_repeat.elem);
        rw_expr(rc, e->as.array_repeat.len_expr);
        return;
    case AST_EXPR_ARRAY_LIT:
        for (size_t i = 0; i < e->as.array_lit.elem_count; i++) {
            rw_expr(rc, e->as.array_lit.elems[i]);
        }
        return;
    case AST_EXPR_INDEX:
        rw_expr(rc, e->as.index.base);
        rw_expr(rc, e->as.index.index);
        return;
    case AST_EXPR_SLICE:
        rw_expr(rc, e->as.slice.base);
        rw_expr(rc, e->as.slice.start);
        rw_expr(rc, e->as.slice.end);
        return;
    case AST_EXPR_CAST:
        rw_expr(rc, e->as.cast.expr);
        rw_type(rc, e->as.cast.target_type);
        return;
    }
}

static void rw_expr(RewriteCtx *rc, AstExpr *e) {
    if (e == NULL || rc->depth >= RW_MAX_DEPTH) {
        return;
    }
    rc->depth++;
    rw_expr_inner(rc, e);
    rc->depth--;
}

static void rw_stmt_inner(RewriteCtx *rc, AstStmt *s) {
    if (s == NULL) {
        return;
    }
    switch (s->kind) {
    case AST_STMT_LET:
    case AST_STMT_VAR:
        rw_type(rc, s->as.binding.type);
        rw_expr(rc, s->as.binding.init);
        rw_push_local(rc, s->as.binding.name);
        return;
    case AST_STMT_ASSIGN:
        rw_expr(rc, s->as.assign.target);
        rw_expr(rc, s->as.assign.value);
        return;
    case AST_STMT_IF:
        rw_expr(rc, s->as.if_stmt.cond);
        rw_block(rc, s->as.if_stmt.then_block);
        rw_stmt(rc, s->as.if_stmt.else_if);
        rw_block(rc, s->as.if_stmt.else_block);
        return;
    case AST_STMT_IF_LET: {
        rw_expr(rc, s->as.if_let_stmt.expr);
        size_t saved = rc->local_count;
        rw_pattern(rc, s->as.if_let_stmt.pat, true);
        rw_block(rc, s->as.if_let_stmt.then_block);
        rc->local_count = saved;
        rw_stmt(rc, s->as.if_let_stmt.else_if);
        rw_block(rc, s->as.if_let_stmt.else_block);
        return;
    }
    case AST_STMT_WHILE:
        rw_expr(rc, s->as.while_stmt.cond);
        rw_block(rc, s->as.while_stmt.body);
        return;
    case AST_STMT_FOR: {
        rw_expr(rc, s->as.for_stmt.start_expr);
        rw_expr(rc, s->as.for_stmt.end_expr);
        size_t saved = rc->local_count;
        rw_push_local(rc, s->as.for_stmt.var_name);
        rw_block(rc, s->as.for_stmt.body);
        rc->local_count = saved;
        return;
    }
    case AST_STMT_BREAK:
    case AST_STMT_CONTINUE:
        return;
    case AST_STMT_RETURN:
        rw_expr(rc, s->as.ret_stmt.value);
        return;
    case AST_STMT_EXPR:
        rw_expr(rc, s->as.expr_stmt.expr);
        return;
    case AST_STMT_BLOCK:
        rw_block(rc, s->as.block);
        return;
    case AST_STMT_COMPTIME_ASSERT:
        rw_expr(rc, s->as.comptime_assert.cond);
        rw_expr(rc, s->as.comptime_assert.msg);
        return;
    }
}

static void rw_stmt(RewriteCtx *rc, AstStmt *s) {
    if (s == NULL || rc->depth >= RW_MAX_DEPTH) {
        return;
    }
    rc->depth++;
    rw_stmt_inner(rc, s);
    rc->depth--;
}

static void rw_block(RewriteCtx *rc, AstBlock *blk) {
    if (blk == NULL || rc->depth >= RW_MAX_DEPTH) {
        return;
    }
    rc->depth++;
    size_t saved = rc->local_count;
    for (size_t i = 0; i < blk->stmt_count; i++) {
        rw_stmt(rc, blk->stmts[i]);
    }
    rw_expr(rc, blk->tail_expr);
    rc->local_count = saved;
    rc->depth--;
}

static void rw_fn_item(RewriteCtx *rc, AstItem *fn, bool rename_top) {
    if (fn == NULL) {
        return;
    }
    if (rename_top) {
        const ModExport *exp = mod_find_export(rc->mod, fn->name);
        if (exp != NULL) {
            fn->name = exp->canonical_name;
        }
    }
    size_t saved = rc->local_count;
    for (size_t p = 0; p < fn->param_count; p++) {
        rw_type(rc, fn->params[p].type);
        for (size_t b = 0; b < fn->params[p].extra_bound_count; b++) {
            rw_type(rc, fn->params[p].extra_bounds[b]);
        }
        rw_push_local(rc, fn->params[p].name);
    }
    rw_type(rc, fn->ret_type);
    rw_block(rc, fn->body);
    rc->local_count = saved;
}

static void rewrite_module_ast(ModLoader *ld, ModDef *m) {
    RewriteCtx rc;
    memset(&rc, 0, sizeof(rc));
    rc.ld = ld;
    rc.mod = m;

    for (size_t i = 0; i < m->ast->item_count; i++) {
        AstItem *item = m->ast->items[i];
        switch (item->kind) {
        case AST_ITEM_MOD:
        case AST_ITEM_USE:
            break;
        case AST_ITEM_FN:
        case AST_ITEM_EXTERN_FN:
            rw_fn_item(&rc, item, true);
            break;
        case AST_ITEM_STRUCT:
        case AST_ITEM_EXTERN_STRUCT: {
            const ModExport *exp = mod_find_export(m, item->name);
            if (exp != NULL) {
                item->name = exp->canonical_name;
            }
            for (size_t f = 0; f < item->field_count; f++) {
                rw_type(&rc, item->fields[f].type);
            }
            break;
        }
        case AST_ITEM_ENUM: {
            const ModExport *exp = mod_find_export(m, item->name);
            if (exp != NULL) {
                item->name = exp->canonical_name;
            }
            for (size_t v = 0; v < item->variant_count; v++) {
                for (size_t p = 0; p < item->variants[v].payload_count; p++) {
                    rw_type(&rc, item->variants[v].payload_types[p]);
                }
            }
            break;
        }
        case AST_ITEM_TRAIT: {
            const ModExport *exp = mod_find_export(m, item->name);
            if (exp != NULL) {
                item->name = exp->canonical_name;
            }
            for (size_t j = 0; j < item->method_count; j++) {
                rw_fn_item(&rc, item->methods[j], false);
            }
            break;
        }
        case AST_ITEM_IMPL: {
            size_t saved_locals = rc.local_count;
            for (size_t p = 0; p < item->param_count; p++) {
                rw_type(&rc, item->params[p].type);
                for (size_t b = 0; b < item->params[p].extra_bound_count; b++) {
                    rw_type(&rc, item->params[p].extra_bounds[b]);
                }
                rw_push_local(&rc, item->params[p].name);
            }
            if (item->target_type != NULL) {
                rw_type(&rc, item->target_type);
            } else if (item->target_mod_path_len > 0) {
                item->name = rw_resolve_qualified(
                    &rc, item->target_mod_path, item->target_mod_path_spans,
                    item->target_mod_path_len, item->name, item->name_span);
                item->target_mod_path = NULL;
                item->target_mod_path_spans = NULL;
                item->target_mod_path_len = 0;
            } else {
                item->name = rw_resolve_unqualified(&rc, item->name);
            }
            if (item->trait_mod_path_len > 0) {
                item->trait_name = rw_resolve_qualified(
                    &rc, item->trait_mod_path, item->trait_mod_path_spans,
                    item->trait_mod_path_len, item->trait_name,
                    item->trait_name_span);
                item->trait_mod_path = NULL;
                item->trait_mod_path_spans = NULL;
                item->trait_mod_path_len = 0;
            } else if (item->trait_name != SYM_INVALID) {
                item->trait_name =
                    rw_resolve_unqualified(&rc, item->trait_name);
            }
            for (size_t j = 0; j < item->method_count; j++) {
                rw_fn_item(&rc, item->methods[j], false);
            }
            rc.local_count = saved_locals;
            break;
        }
        case AST_ITEM_CONST:
        case AST_ITEM_STATIC: {
            const ModExport *exp = mod_find_export(m, item->name);
            if (exp != NULL) {
                item->name = exp->canonical_name;
            }
            rw_type(&rc, item->ret_type);
            rw_expr(&rc, item->init_expr);
            break;
        }
        case AST_ITEM_TYPE_ALIAS: {
            const ModExport *exp = mod_find_export(m, item->name);
            if (exp != NULL) {
                item->name = exp->canonical_name;
            }
            rw_type(&rc, item->ret_type);
            break;
        }
        }
    }
}

static void resolve_scroll_uses_dfs(ModLoader *ld,
                                    const ModuleScrollSpec *scrolls,
                                    const uint32_t *scroll_root_ids,
                                    uint8_t *done, size_t idx) {
    if (done[idx]) {
        return;
    }
    done[idx] = 1;
    for (size_t i = 0; i < scrolls[idx].dep_count; i++) {
        size_t tgt = scrolls[idx].deps[i].target_scroll;
        resolve_scroll_uses_dfs(ld, scrolls, scroll_root_ids, done, tgt);
    }
    ModDef *sroot = get_mod(ld, scroll_root_ids[idx]);
    if (sroot != NULL) {
        resolve_uses_postorder(ld, sroot);
    }
}

AstModule *module_load_scrolls(const ModuleScrollSpec *scrolls,
                               size_t scroll_count, size_t root_scroll_idx,
                               SourceMap *sm, Arena *arena, Interner *interner,
                               DiagBag *diags) {
    if (scrolls == NULL || scroll_count == 0 ||
        root_scroll_idx >= scroll_count || sm == NULL || arena == NULL ||
        interner == NULL || diags == NULL) {
        return NULL;
    }

    ModLoader ld;
    memset(&ld, 0, sizeof(ld));
    ld.arena = arena;
    ld.sm = sm;
    ld.interner = interner;
    ld.diags = diags;
    ld.sym_super = interner_intern_cstr(interner, "super");
    ld.sym_scroll = interner_intern_cstr(interner, "scroll");

    uint32_t *scroll_root_ids = ARENA_NEW_ARRAY(arena, uint32_t, scroll_count);
    const char **used_prefixes =
        ARENA_NEW_ARRAY(arena, const char *, scroll_count);
    if (scroll_root_ids == NULL || used_prefixes == NULL) {
        return NULL;
    }

    for (size_t s = 0; s < scroll_count; s++) {
        const char *prefix = "";
        SymId mod_name = SYM_INVALID;
        if (s != root_scroll_idx) {
            const char *base = sanitize_scroll_prefix(arena, scrolls[s].name);
            if (base[0] == '\0') {
                base = "scroll";
            }
            bool dup = false;
            for (size_t k = 0; k < s; k++) {
                if (used_prefixes[k] != NULL &&
                    strcmp(used_prefixes[k], base) == 0) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                char pbuf[256];
                (void)snprintf(pbuf, sizeof(pbuf), "%s_%zu", base, s);
                prefix = arena_strndup(arena, pbuf, strlen(pbuf));
            } else {
                prefix = base;
            }
            used_prefixes[s] = prefix;
            mod_name = scrolls[s].name != NULL
                           ? interner_intern_cstr(interner, scrolls[s].name)
                           : SYM_INVALID;
        }
        uint32_t rid = load_module_rec(
            &ld, scrolls[s].entry_path, mod_name, 0, 0, prefix, true,
            span_make(FILE_ID_INVALID, 0, 0));
        if (rid == 0 || diag_has_errors(diags)) {
            return NULL;
        }
        scroll_root_ids[s] = rid;
    }

    /* Mount declared [dependencies] aliases onto each scroll's root module */
    for (size_t s = 0; s < scroll_count; s++) {
        if (scrolls[s].dep_count == 0) {
            continue;
        }
        ModDef *sroot = get_mod(&ld, scroll_root_ids[s]);
        ModExtDep *exts =
            ARENA_NEW_ARRAY(arena, ModExtDep, scrolls[s].dep_count);
        if (sroot == NULL || exts == NULL) {
            return NULL;
        }
        size_t cnt = 0;
        for (size_t d = 0; d < scrolls[s].dep_count; d++) {
            const ModuleScrollDepSpec *ds = &scrolls[s].deps[d];
            if (ds->alias == NULL || ds->target_scroll >= scroll_count) {
                continue;
            }
            exts[cnt].alias = interner_intern_cstr(interner, ds->alias);
            exts[cnt].target_mod_id = scroll_root_ids[ds->target_scroll];
            cnt++;
        }
        sroot->ext_deps = exts;
        sroot->ext_dep_count = cnt;
    }

    /* Resolve `use` declarations in dependency-first order across scrolls */
    uint8_t *done = ARENA_NEW_ARRAY(arena, uint8_t, scroll_count);
    if (done == NULL) {
        return NULL;
    }
    for (size_t s = 0; s < scroll_count; s++) {
        resolve_scroll_uses_dfs(&ld, scrolls, scroll_root_ids, done, s);
    }
    if (diag_has_errors(diags)) {
        return NULL;
    }

    for (size_t i = 0; i < ld.mod_count; i++) {
        rewrite_module_ast(&ld, ld.mods[i]);
    }
    if (diag_has_errors(diags)) {
        return NULL;
    }

    /* Flatten all modules into one AstModule, stripping mod/use items and
     * deduplicating identical extern "C" declarations across modules. */
    size_t max_items = 0;
    for (size_t i = 0; i < ld.mod_count; i++) {
        max_items += ld.mods[i]->ast->item_count;
    }

    ModDef *root = get_mod(&ld, scroll_root_ids[root_scroll_idx]);
    AstModule *out = ARENA_NEW(arena, AstModule);
    if (out == NULL) {
        return NULL;
    }
    out->file_id = root != NULL ? root->file_id : FILE_ID_INVALID;
    out->items = max_items > 0 ? ARENA_NEW_ARRAY(arena, AstItem *, max_items)
                               : NULL;
    out->item_count = 0;

    SymId *seen_ext_fn = max_items > 0
                             ? ARENA_NEW_ARRAY(arena, SymId, max_items)
                             : NULL;
    size_t seen_ext_fn_count = 0;
    SymId *seen_ext_st = max_items > 0
                             ? ARENA_NEW_ARRAY(arena, SymId, max_items)
                             : NULL;
    size_t seen_ext_st_count = 0;

    for (size_t mi = 0; mi < ld.mod_count; mi++) {
        AstModule *mast = ld.mods[mi]->ast;
        for (size_t i = 0; i < mast->item_count; i++) {
            AstItem *item = mast->items[i];
            if (item->kind == AST_ITEM_MOD || item->kind == AST_ITEM_USE) {
                continue;
            }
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

    return out;
}

AstModule *module_load_root(const char *root_file_path, SourceMap *sm,
                            Arena *arena, Interner *interner,
                            DiagBag *diags) {
    if (root_file_path == NULL) {
        return NULL;
    }
    ModuleScrollSpec spec;
    spec.name = "";
    spec.entry_path = root_file_path;
    spec.deps = NULL;
    spec.dep_count = 0;
    return module_load_scrolls(&spec, 1, 0, sm, arena, interner, diags);
}
