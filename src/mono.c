#include "ward/mono.h"

#include "ward/comptime.h"

#include <string.h>

/* ---------- Specialization Memo Table & Callback ---------- */

typedef struct MonoEntry {
    SymId template_name;
    CtVal *comptime_args;
    size_t comptime_arg_count;
    SymId mangled_name;
} MonoEntry;

typedef struct MonoMethodEntry {
    SymId target_struct;
    SymId method_name;
    CtVal *comptime_args;
    size_t comptime_arg_count;
    SymId mangled_method_name;
} MonoMethodEntry;

typedef struct MonoState {
    Arena *arena;
    MonoEntry *entries;
    size_t count;
    size_t cap;
    MonoMethodEntry *method_entries;
    size_t method_count;
    size_t method_cap;
} MonoState;

static SymId mono_lookup(const MonoState *st, SymId template_name,
                         const CtVal *args, size_t arg_count) {
    for (size_t i = 0; i < st->count; i++) {
        const MonoEntry *e = &st->entries[i];
        if (e->template_name != template_name ||
            e->comptime_arg_count != arg_count) {
            continue;
        }
        if (ct_val_arrays_equal(e->comptime_args, args, arg_count)) {
            return e->mangled_name;
        }
    }
    return SYM_INVALID;
}

static void mono_insert(MonoState *st, SymId template_name, const CtVal *args,
                        size_t arg_count, SymId mangled_name) {
    if (st->count == st->cap) {
        size_t ncap = st->cap == 0 ? 16 : st->cap * 2;
        MonoEntry *next = ARENA_NEW_ARRAY(st->arena, MonoEntry, ncap);
        if (next == NULL) {
            return;
        }
        if (st->count > 0) {
            memcpy(next, st->entries, st->count * sizeof(MonoEntry));
        }
        st->entries = next;
        st->cap = ncap;
    }
    MonoEntry *e = &st->entries[st->count++];
    e->template_name = template_name;
    e->comptime_args = ct_val_clone_array(st->arena, args, arg_count);
    e->comptime_arg_count = arg_count;
    e->mangled_name = mangled_name;
}

static SymId mono_specialize_cb(void *user_data, CtCtx *ctx,
                                const AstItem *fn_template,
                                const CtVal *comptime_args,
                                size_t comptime_arg_count, Span call_span) {
    (void)call_span;
    MonoState *st = (MonoState *)user_data;

    SymId existing = mono_lookup(st, fn_template->name, comptime_args,
                                 comptime_arg_count);
    if (existing != SYM_INVALID) {
        return existing;
    }

    SymId mangled =
        ct_mangle_sym(ctx, fn_template->name, comptime_args, comptime_arg_count);

    /* Register before expanding body so recursive generic calls reuse `mangled`
     * without infinite recursion. */
    mono_insert(st, fn_template->name, comptime_args, comptime_arg_count,
                mangled);

    AstItem *spec_fn = ast_clone_fn_item(st->arena, fn_template, mangled, true);
    if (spec_fn == NULL) {
        return SYM_INVALID;
    }

    ct_ctx_expand_specialized_fn(ctx, spec_fn, fn_template, comptime_args,
                                 comptime_arg_count);
    return mangled;
}

static SymId mono_lookup_method(const MonoState *st, SymId target_struct,
                                SymId method_name, const CtVal *args,
                                size_t arg_count) {
    for (size_t i = 0; i < st->method_count; i++) {
        const MonoMethodEntry *e = &st->method_entries[i];
        if (e->target_struct != target_struct || e->method_name != method_name ||
            e->comptime_arg_count != arg_count) {
            continue;
        }
        if (ct_val_arrays_equal(e->comptime_args, args, arg_count)) {
            return e->mangled_method_name;
        }
    }
    return SYM_INVALID;
}

static void mono_insert_method(MonoState *st, SymId target_struct,
                               SymId method_name, const CtVal *args,
                               size_t arg_count, SymId mangled_method_name) {
    if (st->method_count == st->method_cap) {
        size_t ncap = st->method_cap == 0 ? 16 : st->method_cap * 2;
        MonoMethodEntry *next = ARENA_NEW_ARRAY(st->arena, MonoMethodEntry, ncap);
        if (next == NULL) {
            return;
        }
        if (st->method_count > 0) {
            memcpy(next, st->method_entries,
                   st->method_count * sizeof(MonoMethodEntry));
        }
        st->method_entries = next;
        st->method_cap = ncap;
    }
    MonoMethodEntry *e = &st->method_entries[st->method_count++];
    e->target_struct = target_struct;
    e->method_name = method_name;
    e->comptime_args = ct_val_clone_array(st->arena, args, arg_count);
    e->comptime_arg_count = arg_count;
    e->mangled_method_name = mangled_method_name;
}

static SymId mono_specialize_method_cb(
    void *user_data, CtCtx *ctx, SymId target_struct, const AstItem *impl_item,
    const AstItem *method_template, const CtVal *comptime_args,
    size_t comptime_arg_count, Span call_span) {
    (void)call_span;
    MonoState *st = (MonoState *)user_data;

    SymId existing = mono_lookup_method(st, target_struct, method_template->name,
                                        comptime_args, comptime_arg_count);
    if (existing != SYM_INVALID) {
        return existing;
    }

    SymId mangled = ct_mangle_sym(ctx, method_template->name, comptime_args,
                                  comptime_arg_count);

    mono_insert_method(st, target_struct, method_template->name, comptime_args,
                       comptime_arg_count, mangled);

    AstItem *spec_meth =
        ast_clone_fn_item(st->arena, method_template, mangled, true);
    if (spec_meth == NULL) {
        return SYM_INVALID;
    }

    ct_ctx_expand_specialized_method(ctx, target_struct, impl_item, spec_meth,
                                     method_template, comptime_args,
                                     comptime_arg_count);
    return mangled;
}

AstModule *mono_module_with_config(AstModule *ast, Arena *arena,
                                   Interner *interner, DiagBag *diags,
                                   const ComptimeConfig *config) {
    if (ast == NULL || arena == NULL || interner == NULL || diags == NULL) {
        return NULL;
    }
    MonoState state;
    memset(&state, 0, sizeof(state));
    state.arena = arena;

    return comptime_eval_module_full(ast, arena, interner, diags, config,
                                     mono_specialize_cb,
                                     mono_specialize_method_cb, &state);
}

AstModule *mono_module(AstModule *ast, Arena *arena, Interner *interner,
                       DiagBag *diags) {
    return mono_module_with_config(ast, arena, interner, diags, NULL);
}
