#ifndef WARD_MONO_H
#define WARD_MONO_H

#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/comptime.h"
#include "ward/diag.h"
#include "ward/intern.h"

/* Evaluate comptime constructs and monomorphize generic functions on demand.
 * Each unique (fn_sym, comptime_args) call site is specialized into a concrete
 * function with a deterministic mangled name (e.g. `max__i32`), dead
 * `comptime if` branches are pruned per specialization, and all generic
 * template items are removed so the returned AstModule is ready for Sema ->
 * MIR -> Borrow Checker -> Drop Elaboration -> C11 Codegen. */
AstModule *mono_module(AstModule *ast, Arena *arena, Interner *interner,
                       DiagBag *diags);

AstModule *mono_module_with_config(AstModule *ast, Arena *arena,
                                   Interner *interner, DiagBag *diags,
                                   const ComptimeConfig *config);

#endif /* WARD_MONO_H */
