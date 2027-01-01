#include "ward/manifest.h"

#include "ward/toml.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static bool is_ascii_alpha(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool is_ascii_alnum(char c) {
    return is_ascii_alpha(c) || (c >= '0' && c <= '9');
}

bool scroll_name_is_valid(const char *name) {
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    if (!is_ascii_alnum(name[0]) && name[0] != '_') {
        return false;
    }
    for (size_t i = 1; name[i] != '\0'; i++) {
        char c = name[i];
        if (!is_ascii_alnum(c) && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

bool scroll_member_path_is_valid(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    /* Reject POSIX absolute, UNC/root backslash, and Windows drive-letter paths. */
    if (path[0] == '/' || path[0] == '\\') {
        return false;
    }
    if (is_ascii_alpha(path[0]) && path[1] == ':') {
        return false;
    }
    /* Reject any '..' path component separated by '/' or '\'. */
    const char *p = path;
    while (*p != '\0') {
        const char *seg = p;
        while (*p != '\0' && *p != '/' && *p != '\\') {
            p++;
        }
        size_t len = (size_t)(p - seg);
        if (len == 2 && seg[0] == '.' && seg[1] == '.') {
            return false;
        }
        while (*p == '/' || *p == '\\') {
            p++;
        }
    }
    return true;
}

static const char *join_path(Arena *arena, const char *base_dir,
                             const char *rel) {
    if (rel == NULL) {
        return NULL;
    }
    if (rel[0] == '/' || base_dir == NULL || base_dir[0] == '\0' ||
        strcmp(base_dir, ".") == 0) {
        return arena_strndup(arena, rel, strlen(rel));
    }
    size_t blen = strlen(base_dir);
    while (blen > 1 && base_dir[blen - 1] == '/') {
        blen--;
    }
    size_t rlen = strlen(rel);
    char *out = arena_alloc_aligned(arena, blen + 1 + rlen + 1, 1);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, base_dir, blen);
    out[blen] = '/';
    memcpy(out + blen + 1, rel, rlen + 1);
    return out;
}

static bool file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f != NULL) {
        fclose(f);
        return true;
    }
    return false;
}

static bool extract_str_array(const TomlTable *tbl, const char *key,
                              const char *resolve_dir, Arena *arena,
                              DiagBag *diags, const char ***out_items,
                              size_t *out_count) {
    *out_items = NULL;
    *out_count = 0;
    const TomlVal *v = toml_table_get(tbl, key);
    if (v == NULL) {
        return true;
    }
    if (v->kind != TOML_ARRAY) {
        diag_error(diags, "E0602", v->span, "'%s' must be an array of strings",
                   key);
        return false;
    }
    size_t n = v->as.array.count;
    if (n == 0) {
        return true;
    }
    const char **arr = ARENA_NEW_ARRAY(arena, const char *, n);
    if (arr == NULL) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const TomlVal *elem = v->as.array.items[i];
        if (elem->kind != TOML_STRING) {
            diag_error(diags, "E0602", elem->span,
                       "elements of '%s' must be strings", key);
            return false;
        }
        arr[i] = resolve_dir != NULL ? join_path(arena, resolve_dir, elem->as.str)
                                     : elem->as.str;
    }
    *out_items = arr;
    *out_count = n;
    return true;
}

static bool parse_one_cdep(const char *name, const TomlTable *tbl,
                           const char *manifest_dir, Arena *arena,
                           DiagBag *diags, ScrollCDep *out) {
    memset(out, 0, sizeof(*out));
    out->name = name;
    if (!extract_str_array(tbl, "sources", manifest_dir, arena, diags,
                           &out->sources, &out->source_count)) {
        return false;
    }
    if (!extract_str_array(tbl, "include", manifest_dir, arena, diags,
                           &out->includes, &out->include_count)) {
        return false;
    }
    if (!extract_str_array(tbl, "defines", NULL, arena, diags, &out->defines,
                           &out->define_count)) {
        return false;
    }
    if (!extract_str_array(tbl, "link", NULL, arena, diags, &out->links,
                           &out->link_count)) {
        return false;
    }
    return true;
}

static bool cdep_table_is_flat(const TomlTable *tbl) {
    return toml_table_get(tbl, "sources") != NULL ||
           toml_table_get(tbl, "include") != NULL ||
           toml_table_get(tbl, "defines") != NULL ||
           toml_table_get(tbl, "link") != NULL;
}

static void add_feature(ScrollManifest *m, Arena *arena, const char *name,
                        bool enabled) {
    for (size_t i = 0; i < m->feature_count; i++) {
        if (strcmp(m->features[i].name, name) == 0) {
            m->features[i].enabled = enabled;
            return;
        }
    }
    ScrollFeature *next =
        ARENA_NEW_ARRAY(arena, ScrollFeature, m->feature_count + 1);
    if (next == NULL) {
        return;
    }
    if (m->feature_count > 0) {
        memcpy(next, m->features, m->feature_count * sizeof(ScrollFeature));
    }
    next[m->feature_count].name = name;
    next[m->feature_count].enabled = enabled;
    m->features = next;
    m->feature_count++;
}

ScrollManifest *scroll_manifest_parse(FileId fid, const SourceMap *sm,
                                      const char *manifest_dir, Arena *arena,
                                      DiagBag *diags) {
    TomlTable *root = toml_parse(fid, sm, arena, diags);
    if (root == NULL || diag_has_errors(diags)) {
        return NULL;
    }

    const TomlTable *scroll = toml_table_get_table(root, "scroll");
    const TomlTable *workspace = toml_table_get_table(root, "workspace");
    if (scroll == NULL && workspace == NULL) {
        diag_error(diags, "E0602", span_make(fid, 0, 0),
                   "missing required [scroll] or [workspace] section in "
                   "scroll.toml");
        return NULL;
    }

    ScrollManifest *m = ARENA_NEW(arena, ScrollManifest);
    if (m == NULL) {
        return NULL;
    }
    m->dir = manifest_dir != NULL
                 ? arena_strndup(arena, manifest_dir, strlen(manifest_dir))
                 : ".";

    /* [workspace] */
    if (workspace != NULL) {
        m->is_workspace = true;
        const TomlVal *members_val = toml_table_get(workspace, "members");
        if (members_val == NULL) {
            diag_error(diags, "E0602", span_make(fid, 0, 0),
                       "missing required 'members' array in [workspace]");
            return NULL;
        }
        if (members_val->kind == TOML_ARRAY) {
            for (size_t i = 0; i < members_val->as.array.count; i++) {
                const TomlVal *elem = members_val->as.array.items[i];
                if (elem->kind == TOML_STRING) {
                    if (elem->as.str[0] == '\0') {
                        diag_error(diags, "E0602", elem->span,
                                   "workspace member path cannot be empty");
                        return NULL;
                    }
                    if (!scroll_member_path_is_valid(elem->as.str)) {
                        diag_error(diags, "E0602", elem->span,
                                   "workspace member path '%s' must be a "
                                   "relative path within the workspace",
                                   elem->as.str);
                        return NULL;
                    }
                }
            }
        }
        if (!extract_str_array(workspace, "members", m->dir, arena, diags,
                               &m->workspace_members,
                               &m->workspace_member_count)) {
            return NULL;
        }
    }

    /* Virtual workspace (no [scroll]): reject package-only sections */
    if (scroll == NULL) {
        const char *pkg_sections[] = {"dependencies", "features",
                                      "c-dependencies"};
        for (size_t i = 0; i < 3; i++) {
            const TomlVal *pv = toml_table_get(root, pkg_sections[i]);
            if (pv != NULL) {
                diag_error(diags, "E0602", pv->span,
                           "virtual workspace manifest cannot define [%s] "
                           "without [scroll]",
                           pkg_sections[i]);
                return NULL;
            }
        }
        return m;
    }

    const TomlVal *name_val = toml_table_get(scroll, "name");
    const char *name =
        (name_val != NULL && name_val->kind == TOML_STRING) ? name_val->as.str
                                                            : NULL;
    if (name == NULL || name[0] == '\0') {
        diag_error(diags, "E0602",
                   name_val != NULL ? name_val->span : span_make(fid, 0, 0),
                   "missing required 'name' string in [scroll]");
        return NULL;
    }
    if (!scroll_name_is_valid(name)) {
        diag_error(diags, "E0602", name_val->span,
                   "invalid scroll name '%s': must start with an ASCII "
                   "letter, digit, or '_' and contain only ASCII letters, "
                   "digits, '_', or '-'",
                   name);
        return NULL;
    }
    m->has_scroll = true;
    m->name = name;
    const char *ver = toml_table_get_str(scroll, "version");
    m->version = ver != NULL ? ver : "0.1.0";

    const char *entry = toml_table_get_str(scroll, "entry");
    if (entry != NULL) {
        m->entry = join_path(arena, m->dir, entry);
    } else {
        const char *main_p = join_path(arena, m->dir, "src/main.wd");
        const char *lib_p = join_path(arena, m->dir, "src/lib.wd");
        if (file_exists(main_p)) {
            m->entry = main_p;
        } else if (file_exists(lib_p)) {
            m->entry = lib_p;
        } else {
            m->entry = main_p;
        }
    }

    /* [dependencies] */
    const TomlTable *deps = toml_table_get_table(root, "dependencies");
    if (deps != NULL && deps->count > 0) {
        m->deps = ARENA_NEW_ARRAY(arena, ScrollDep, deps->count);
        for (size_t i = 0; i < deps->count; i++) {
            const TomlKV *kv = &deps->items[i];
            const char *dep_path = NULL;
            if (kv->val->kind == TOML_STRING) {
                dep_path = kv->val->as.str;
            } else if (kv->val->kind == TOML_TABLE) {
                dep_path = toml_table_get_str(&kv->val->as.table, "path");
            }
            if (dep_path == NULL) {
                diag_error(diags, "E0602", kv->key_span,
                           "dependency '%s' must specify a local 'path' string",
                           kv->key);
                return NULL;
            }
            m->deps[m->dep_count].name = kv->key;
            m->deps[m->dep_count].path = join_path(arena, m->dir, dep_path);
            m->dep_count++;
        }
    }

    /* [features] */
    const TomlTable *feats = toml_table_get_table(root, "features");
    if (feats != NULL) {
        for (size_t i = 0; i < feats->count; i++) {
            const TomlKV *kv = &feats->items[i];
            if (kv->val->kind == TOML_BOOL) {
                add_feature(m, arena, kv->key, kv->val->as.bool_val);
            } else if (strcmp(kv->key, "default") == 0 &&
                       kv->val->kind == TOML_ARRAY) {
                for (size_t j = 0; j < kv->val->as.array.count; j++) {
                    const TomlVal *ev = kv->val->as.array.items[j];
                    if (ev->kind == TOML_STRING) {
                        add_feature(m, arena, ev->as.str, true);
                    }
                }
            } else if (kv->val->kind == TOML_ARRAY) {
                /* Feature declared as `feat = []` (disabled unless in default) */
                if (!scroll_manifest_has_feature(m, kv->key)) {
                    add_feature(m, arena, kv->key, false);
                }
            } else {
                diag_error(diags, "E0602", kv->val->span,
                           "feature '%s' must be a boolean or array", kv->key);
                return NULL;
            }
        }
    }

    /* [c-dependencies] */
    const TomlTable *cdeps = toml_table_get_table(root, "c-dependencies");
    if (cdeps != NULL && cdeps->count > 0) {
        if (cdep_table_is_flat(cdeps)) {
            m->c_deps = ARENA_NEW_ARRAY(arena, ScrollCDep, 1);
            if (!parse_one_cdep("default", cdeps, m->dir, arena, diags,
                                &m->c_deps[0])) {
                return NULL;
            }
            m->c_dep_count = 1;
        } else {
            m->c_deps = ARENA_NEW_ARRAY(arena, ScrollCDep, cdeps->count);
            for (size_t i = 0; i < cdeps->count; i++) {
                const TomlKV *kv = &cdeps->items[i];
                if (kv->val->kind != TOML_TABLE) {
                    diag_error(diags, "E0602", kv->val->span,
                               "c-dependency '%s' must be a table", kv->key);
                    return NULL;
                }
                if (!parse_one_cdep(kv->key, &kv->val->as.table, m->dir, arena,
                                    diags, &m->c_deps[m->c_dep_count])) {
                    return NULL;
                }
                m->c_dep_count++;
            }
        }
    }

    return m;
}

ScrollManifest *scroll_manifest_load(const char *dir, SourceMap *sm,
                                     Arena *arena, DiagBag *diags) {
    if (dir == NULL || sm == NULL || arena == NULL || diags == NULL) {
        return NULL;
    }
    const char *path = join_path(arena, dir, "scroll.toml");
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        diag_error(diags, "E0000", span_make(FILE_ID_INVALID, 0, 0),
                   "could not read '%s': %s", path, strerror(errno));
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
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

    FileId fid = source_map_add(sm, path, buf, len);
    return scroll_manifest_parse(fid, sm, dir, arena, diags);
}

bool scroll_manifest_has_feature(const ScrollManifest *m, const char *name) {
    if (m == NULL || name == NULL) {
        return false;
    }
    for (size_t i = 0; i < m->feature_count; i++) {
        if (strcmp(m->features[i].name, name) == 0) {
            return m->features[i].enabled;
        }
    }
    return false;
}

const char *const *scroll_manifest_enabled_features(const ScrollManifest *m,
                                                    Arena *arena,
                                                    size_t *out_count) {
    if (out_count != NULL) {
        *out_count = 0;
    }
    if (m == NULL || arena == NULL) {
        return NULL;
    }
    size_t n = 0;
    for (size_t i = 0; i < m->feature_count; i++) {
        if (m->features[i].enabled) {
            n++;
        }
    }
    if (n == 0) {
        return NULL;
    }
    const char **arr = ARENA_NEW_ARRAY(arena, const char *, n);
    if (arr == NULL) {
        return NULL;
    }
    size_t idx = 0;
    for (size_t i = 0; i < m->feature_count; i++) {
        if (m->features[i].enabled) {
            arr[idx++] = m->features[i].name;
        }
    }
    if (out_count != NULL) {
        *out_count = n;
    }
    return arr;
}
