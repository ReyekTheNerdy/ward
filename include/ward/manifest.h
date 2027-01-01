#ifndef WARD_MANIFEST_H
#define WARD_MANIFEST_H

#include "ward/arena.h"
#include "ward/diag.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct ScrollDep {
    const char *name;
    const char *path; /* path resolved relative to manifest dir */
} ScrollDep;

typedef struct ScrollFeature {
    const char *name;
    bool enabled;
} ScrollFeature;

typedef struct ScrollCDep {
    const char *name;
    const char **sources;
    size_t source_count;
    const char **includes;
    size_t include_count;
    const char **defines;
    size_t define_count;
    const char **links;
    size_t link_count;
} ScrollCDep;

typedef struct ScrollManifest {
    const char *dir;     /* directory containing scroll.toml */
    bool has_scroll;     /* true when [scroll] is present */
    const char *name;    /* [scroll] name (NULL for virtual workspace) */
    const char *version; /* [scroll] version (default "0.1.0") */
    const char *entry;   /* resolved path to entry .wd file */

    bool is_workspace;              /* true when [workspace] is present */
    const char **workspace_members; /* resolved paths to member directories */
    size_t workspace_member_count;

    ScrollDep *deps;
    size_t dep_count;

    ScrollFeature *features;
    size_t feature_count;

    ScrollCDep *c_deps;
    size_t c_dep_count;
} ScrollManifest;

/* Parse a `scroll.toml` document already loaded in `sm` at `fid`, resolving
 * relative paths against `manifest_dir`. Emits `E0601`/`E0602` on errors. */
ScrollManifest *scroll_manifest_parse(FileId fid, const SourceMap *sm,
                                      const char *manifest_dir, Arena *arena,
                                      DiagBag *diags);

/* Load and parse `<dir>/scroll.toml` from disk. */
ScrollManifest *scroll_manifest_load(const char *dir, SourceMap *sm,
                                     Arena *arena, DiagBag *diags);

bool scroll_name_is_valid(const char *name);
bool scroll_member_path_is_valid(const char *path);

bool scroll_manifest_has_feature(const ScrollManifest *m, const char *name);

/* Collect enabled feature names into an arena-allocated array for ComptimeConfig. */
const char *const *scroll_manifest_enabled_features(const ScrollManifest *m,
                                                    Arena *arena,
                                                    size_t *out_count);

#endif /* WARD_MANIFEST_H */
