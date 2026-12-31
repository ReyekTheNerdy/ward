#ifndef WARD_MODULE_H
#define WARD_MODULE_H

#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/diag.h"
#include "ward/intern.h"

#include <stddef.h>

typedef struct ModuleScrollDepSpec {
    const char *alias;    /* dependency key in [dependencies] */
    size_t target_scroll; /* index into scrolls[] */
} ModuleScrollDepSpec;

typedef struct ModuleScrollSpec {
    const char *name;       /* scroll package name (used for mangling prefix) */
    const char *entry_path; /* path to scroll entry .wd file */
    const ModuleScrollDepSpec *deps;
    size_t dep_count;
} ModuleScrollSpec;

/* Load a root Ward `.wd` file and recursively resolve all file-based `mod`,
 * `pub`, and `use` declarations relative to each file's directory.
 * Returns a single flattened, module-qualified AstModule ready for comptime,
 * monomorphization, and semantic analysis, or NULL on error. */
AstModule *module_load_root(const char *root_file_path, SourceMap *sm,
                            Arena *arena, Interner *interner,
                            DiagBag *diags);

/* Load a graph of scrolls into a single module namespace. `root_scroll_idx`
 * identifies the root scroll (whose root items remain unmangled); other
 * scrolls are namespaced by their scroll name and mounted on dependents via
 * their declared `[dependencies]` aliases with full `pub` visibility checks. */
AstModule *module_load_scrolls(const ModuleScrollSpec *scrolls,
                               size_t scroll_count, size_t root_scroll_idx,
                               SourceMap *sm, Arena *arena, Interner *interner,
                               DiagBag *diags);

#endif /* WARD_MODULE_H */
