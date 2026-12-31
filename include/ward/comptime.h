#ifndef WARD_COMPTIME_H
#define WARD_COMPTIME_H

#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/diag.h"
#include "ward/intern.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct CtCtx CtCtx;
typedef struct CtVal CtVal;

typedef struct ComptimeConfig {
    const char *const *enabled_features;
    size_t enabled_feature_count;
    const char *target_os;     /* NULL -> host default */
    const char *target_arch;   /* NULL -> host default */
    uint32_t target_ptr_width; /* 0 -> host default (sizeof(void *) * 8) */
} ComptimeConfig;

/* Callback invoked when comptime AST expansion encounters a call to a generic
 * function (one with `comptime` parameters and a non-`type` return type).
 * Returns the mangled SymId of the concrete specialization, or SYM_INVALID on
 * error. */
typedef SymId (*ComptimeSpecializeFn)(void *user_data, CtCtx *ctx,
                                      const AstItem *fn_template,
                                      const CtVal *comptime_args,
                                      size_t comptime_arg_count,
                                      Span call_span);

typedef SymId (*ComptimeSpecializeMethodFn)(
    void *user_data, CtCtx *ctx, SymId target_struct, const AstItem *impl_item,
    const AstItem *method_template, const CtVal *comptime_args,
    size_t comptime_arg_count, Span call_span);

/* Evaluate comptime blocks, comptime asserts, type calls, and comptime if
 * dead-branch pruning on `ast`, returning a rewritten AstModule ready for
 * Sema. */
AstModule *comptime_eval_module(AstModule *ast, Arena *arena,
                                Interner *interner, DiagBag *diags);

/* Same as comptime_eval_module, additionally invoking `mono_cb` whenever a
 * call to a generic function needs on-demand monomorphization. */
AstModule *comptime_eval_module_with_mono(AstModule *ast, Arena *arena,
                                          Interner *interner, DiagBag *diags,
                                          ComptimeSpecializeFn mono_cb,
                                          void *mono_user);

AstModule *comptime_eval_module_ex(AstModule *ast, Arena *arena,
                                   Interner *interner, DiagBag *diags,
                                   const ComptimeConfig *config,
                                   ComptimeSpecializeFn mono_cb,
                                   void *mono_user);

AstModule *comptime_eval_module_full(AstModule *ast, Arena *arena,
                                     Interner *interner, DiagBag *diags,
                                     const ComptimeConfig *config,
                                     ComptimeSpecializeFn mono_cb,
                                     ComptimeSpecializeMethodFn mono_method_cb,
                                     void *mono_user);

/* Helpers exposed for the monomorphization pass (`src/mono.c`). */
bool ct_val_arrays_equal(const CtVal *a, const CtVal *b, size_t count);
CtVal *ct_val_clone_array(Arena *arena, const CtVal *vals, size_t count);
SymId ct_mangle_sym(CtCtx *ctx, SymId fn_name, const CtVal *args,
                    size_t arg_count);
void ct_ctx_expand_specialized_fn(CtCtx *ctx, AstItem *spec_fn,
                                  const AstItem *fn_template,
                                  const CtVal *comptime_args,
                                  size_t comptime_arg_count);
void ct_ctx_expand_specialized_method(CtCtx *ctx, SymId target_struct,
                                      const AstItem *impl_item,
                                      AstItem *spec_method,
                                      const AstItem *method_template,
                                      const CtVal *comptime_args,
                                      size_t comptime_arg_count);

#endif /* WARD_COMPTIME_H */
