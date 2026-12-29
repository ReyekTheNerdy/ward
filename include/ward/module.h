#ifndef WARD_MODULE_H
#define WARD_MODULE_H

#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/diag.h"
#include "ward/intern.h"

/* Load a root Ward `.wd` file and recursively resolve all file-based `mod`,
 * `pub`, and `use` declarations relative to each file's directory.
 * Returns a single flattened, module-qualified AstModule ready for comptime,
 * monomorphization, and semantic analysis, or NULL on error. */
AstModule *module_load_root(const char *root_file_path, SourceMap *sm,
                            Arena *arena, Interner *interner,
                            DiagBag *diags);

#endif /* WARD_MODULE_H */
