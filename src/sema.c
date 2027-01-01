#include "ward/sema.h"

#include <stdio.h>
#include <string.h>

typedef struct ScopeBinding {
    SymId name;
    uint32_t var_id;
    TypeId type;
    bool is_mut;
    Span span;
} ScopeBinding;

typedef struct Scope {
    struct Scope *parent;
    ScopeBinding *bindings;
    size_t count;
    size_t cap;
} Scope;

typedef struct SemaTypeAlias {
    const AstItem *ast;
    SymId name;
    TypeId resolved;
    uint8_t state; /* 0 = unresolved, 1 = resolving, 2 = resolved */
} SemaTypeAlias;

typedef struct SemaCtx {
    SemaModule *mod;
    Arena *arena;
    Interner *interner;
    DiagBag *diags;

    SymId sym_i8;
    SymId sym_i16;
    SymId sym_i32;
    SymId sym_u8;
    SymId sym_u16;
    SymId sym_usize;
    SymId sym_isize;
    SymId sym_u32;
    SymId sym_u64;
    SymId sym_i64;
    SymId sym_f32;
    SymId sym_f64;
    SymId sym_bool;
    SymId sym_str;
    SymId sym_option;
    SymId sym_result;
    SymId sym_some;
    SymId sym_none;
    SymId sym_ok;
    SymId sym_err;
    SymId sym_self_type;
    SymId sym_drop;
    SymId sym_take;
    SymId sym_len;
    SymId sym_is_empty;
    SymId sym_as_ptr;
    SymId sym_as_mut_ptr;
    SymId sym_add;
    SymId sym_sub;
    SymId sym_as_slice;
    SymId sym_as_mut_slice;
    SymId sym_read;
    SymId sym_write;
    SymId sym_drop_in_place;
    SymId sym_lt_static;
    SymId sym_underscore;

    TypeId cur_self_type;
    const SymId *cur_lifetimes;
    size_t cur_lifetime_count;
    const SymId *cur_outer_lifetimes;
    size_t cur_outer_lifetime_count;
    bool in_struct_def;
    bool in_trait_def;
    uint32_t loop_depth;
    uint32_t unsafe_depth;
    uint32_t walk_depth;
    uint32_t cur_mod_id;
    SemaFn *cur_fn;
    Scope *cur_scope;
    SemaTypeAlias *type_aliases;
    size_t type_alias_count;
} SemaCtx;

static bool lifetime_is_in_scope(const SemaCtx *ctx, SymId lt) {
    if (lt == SYM_INVALID || lt == ctx->sym_lt_static) {
        return true;
    }
    for (size_t i = 0; i < ctx->cur_lifetime_count; i++) {
        if (ctx->cur_lifetimes[i] == lt) {
            return true;
        }
    }
    for (size_t i = 0; i < ctx->cur_outer_lifetime_count; i++) {
        if (ctx->cur_outer_lifetimes[i] == lt) {
            return true;
        }
    }
    return false;
}

typedef struct LtScan {
    bool has_ref;
    bool has_elided;
    SymId explicit_lts[16];
    size_t explicit_count;
} LtScan;

static void lt_scan_add(LtScan *scan, SymId lt) {
    for (size_t i = 0; i < scan->explicit_count; i++) {
        if (scan->explicit_lts[i] == lt) {
            return;
        }
    }
    if (scan->explicit_count < 16) {
        scan->explicit_lts[scan->explicit_count++] = lt;
    }
}

static void scan_ast_type_lifetimes(const SemaCtx *ctx, const AstType *ty,
                                    LtScan *out) {
    if (ty == NULL) {
        return;
    }
    switch (ty->kind) {
    case AST_TYPE_UNIT:
    case AST_TYPE_TYPE:
    case AST_TYPE_CALL:
    case AST_TYPE_DYN:
    case AST_TYPE_FN_PTR:
        return;
    case AST_TYPE_PTR:
        scan_ast_type_lifetimes(ctx, ty->as.ptr.pointee, out);
        return;
    case AST_TYPE_ARRAY:
        scan_ast_type_lifetimes(ctx, ty->as.array.elem, out);
        return;
    case AST_TYPE_SLICE:
        scan_ast_type_lifetimes(ctx, ty->as.slice_elem, out);
        return;
    case AST_TYPE_REF:
        out->has_ref = true;
        if (ty->as.ref.lifetime == SYM_INVALID) {
            out->has_elided = true;
        } else {
            lt_scan_add(out, ty->as.ref.lifetime);
        }
        scan_ast_type_lifetimes(ctx, ty->as.ref.inner, out);
        return;
    case AST_TYPE_NAMED: {
        SymId name = ty->as.named.name;
        if (name == ctx->sym_option || name == ctx->sym_result) {
            for (size_t i = 0; i < ty->as.named.type_arg_count; i++) {
                scan_ast_type_lifetimes(ctx, ty->as.named.type_args[i], out);
            }
            return;
        }
        if (name == ctx->sym_self_type && ctx->cur_self_type != TYPE_ERROR) {
            const Type *st = sema_get_type(ctx->mod, ctx->cur_self_type);
            if (st != NULL && st->kind == TY_STRUCT) {
                const SemaStruct *s = sema_get_struct(ctx->mod, st->def_id);
                if (s != NULL && s->lifetime_param_count > 0) {
                    out->has_ref = true;
                    if (ctx->cur_outer_lifetime_count > 0) {
                        for (size_t k = 0; k < ctx->cur_outer_lifetime_count;
                             k++) {
                            lt_scan_add(out, ctx->cur_outer_lifetimes[k]);
                        }
                    } else {
                        for (size_t k = 0; k < s->lifetime_param_count; k++) {
                            lt_scan_add(out, s->lifetime_params[k]);
                        }
                    }
                }
            }
            return;
        }
        for (size_t i = 0; i < ctx->mod->struct_count; i++) {
            const SemaStruct *s = &ctx->mod->structs[i];
            if (s->name == name && s->lifetime_param_count > 0) {
                out->has_ref = true;
                if (ty->as.named.lifetime_arg_count == 0) {
                    out->has_elided = true;
                } else {
                    for (size_t k = 0; k < ty->as.named.lifetime_arg_count; k++) {
                        lt_scan_add(out, ty->as.named.lifetime_args[k]);
                    }
                }
                break;
            }
        }
        return;
    }
    }
}

static void scan_mut_ref_inner_lifetimes(const SemaCtx *ctx, const AstType *ty,
                                         LtScan *out) {
    if (ty == NULL) {
        return;
    }
    if (ty->kind == AST_TYPE_REF) {
        if (ty->as.ref.is_mut) {
            scan_ast_type_lifetimes(ctx, ty->as.ref.inner, out);
        }
        return;
    }
    if (ty->kind == AST_TYPE_NAMED) {
        SymId name = ty->as.named.name;
        if (name == ctx->sym_option || name == ctx->sym_result) {
            for (size_t i = 0; i < ty->as.named.type_arg_count; i++) {
                scan_mut_ref_inner_lifetimes(ctx, ty->as.named.type_args[i],
                                             out);
            }
            return;
        }
        scan_ast_type_lifetimes(ctx, ty, out);
        return;
    }
    if (ty->kind == AST_TYPE_ARRAY) {
        scan_mut_ref_inner_lifetimes(ctx, ty->as.array.elem, out);
        return;
    }
    if (ty->kind == AST_TYPE_SLICE) {
        scan_mut_ref_inner_lifetimes(ctx, ty->as.slice_elem, out);
        return;
    }
}

static void check_fn_lifetime_elision(SemaCtx *ctx, SemaFn *fn) {
    if (fn->is_extern || fn->ast == NULL) {
        return;
    }
    if (fn->param_count > 0) {
        fn->param_can_return =
            ARENA_NEW_ARRAY(ctx->arena, bool, fn->param_count);
        fn->param_can_write_to = ARENA_NEW_ARRAY(
            ctx->arena, bool, fn->param_count * fn->param_count);
        fn->param_is_static_ref =
            ARENA_NEW_ARRAY(ctx->arena, bool, fn->param_count);

        LtScan *param_scans =
            ARENA_NEW_ARRAY(ctx->arena, LtScan, fn->param_count);
        for (size_t p = 0; p < fn->param_count; p++) {
            memset(&param_scans[p], 0, sizeof(LtScan));
            scan_ast_type_lifetimes(ctx, fn->ast->params[p].type,
                                    &param_scans[p]);
            if (param_scans[p].has_ref && !param_scans[p].has_elided &&
                param_scans[p].explicit_count > 0) {
                bool all_static = true;
                for (size_t k = 0; k < param_scans[p].explicit_count; k++) {
                    if (param_scans[p].explicit_lts[k] != ctx->sym_lt_static) {
                        all_static = false;
                        break;
                    }
                }
                fn->param_is_static_ref[p] = all_static;
            }
        }

        for (size_t dst = 0; dst < fn->param_count; dst++) {
            LtScan dst_inner;
            memset(&dst_inner, 0, sizeof(dst_inner));
            scan_mut_ref_inner_lifetimes(ctx, fn->ast->params[dst].type,
                                         &dst_inner);
            for (size_t src = 0; src < fn->param_count; src++) {
                bool ok = false;
                if (dst == src || fn->param_is_static_ref[src]) {
                    ok = true;
                } else if (dst_inner.has_ref && param_scans[src].has_ref) {
                    for (size_t i = 0;
                         i < dst_inner.explicit_count && !ok; i++) {
                        for (size_t j = 0; j < param_scans[src].explicit_count;
                             j++) {
                            if (dst_inner.explicit_lts[i] ==
                                param_scans[src].explicit_lts[j]) {
                                ok = true;
                                break;
                            }
                        }
                    }
                }
                fn->param_can_write_to[dst * fn->param_count + src] = ok;
            }
        }
    }

    LtScan ret_scan;
    memset(&ret_scan, 0, sizeof(ret_scan));
    scan_ast_type_lifetimes(ctx, fn->ast->ret_type, &ret_scan);
    if (!ret_scan.has_ref) {
        return;
    }

    if (ret_scan.has_elided) {
        /* Rule 1: `&self` or `&mut self` method -> output inherits `self` */
        if (fn->self_type != TYPE_ERROR && fn->param_count > 0) {
            const Type *p0 = sema_get_type(ctx->mod, fn->param_types[0]);
            if (p0 != NULL && p0->kind == TY_REF &&
                p0->ref_inner == fn->self_type) {
                fn->param_can_return[0] = true;
                return;
            }
        }

        /* Rule 2: single input reference -> output inherits its lifetime */
        size_t ref_param_count = 0;
        size_t only_ref_idx = 0;
        for (size_t p = 0; p < fn->param_count; p++) {
            LtScan ps;
            memset(&ps, 0, sizeof(ps));
            scan_ast_type_lifetimes(ctx, fn->ast->params[p].type, &ps);
            if (ps.has_ref) {
                ref_param_count++;
                only_ref_idx = p;
            }
        }
        if (ref_param_count == 1) {
            fn->param_can_return[only_ref_idx] = true;
        } else if (ref_param_count >= 2) {
            diag_error(ctx->diags, "E0310", fn->ast->ret_type->span,
                       "missing lifetime specifier: ambiguous lifetime elision "
                       "with %zu input references",
                       ref_param_count);
        }
        return;
    }

    /* Explicit return lifetime(s): match against input parameter lifetimes */
    for (size_t p = 0; p < fn->param_count; p++) {
        if (fn->param_is_static_ref != NULL && fn->param_is_static_ref[p]) {
            fn->param_can_return[p] = true;
            continue;
        }
        LtScan ps;
        memset(&ps, 0, sizeof(ps));
        scan_ast_type_lifetimes(ctx, fn->ast->params[p].type, &ps);
        bool matches = false;
        for (size_t i = 0; i < ps.explicit_count && !matches; i++) {
            for (size_t j = 0; j < ret_scan.explicit_count; j++) {
                if (ps.explicit_lts[i] == ret_scan.explicit_lts[j]) {
                    matches = true;
                    break;
                }
            }
        }
        fn->param_can_return[p] = matches;
    }
}

static size_t ptr_hash(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (size_t)x;
}

static bool expr_map_grow(SemaModule *m, size_t new_cap) {
    SemaExprEntry *entries = ARENA_NEW_ARRAY(m->arena, SemaExprEntry, new_cap);
    if (entries == NULL) {
        return false;
    }
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < m->expr_map_cap; i++) {
        if (m->expr_map[i].key != NULL) {
            size_t idx = ptr_hash(m->expr_map[i].key) & mask;
            while (entries[idx].key != NULL) {
                idx = (idx + 1) & mask;
            }
            entries[idx] = m->expr_map[i];
        }
    }
    m->expr_map = entries;
    m->expr_map_cap = new_cap;
    return true;
}

static void expr_map_put_ex(SemaModule *m, const AstExpr *key, TypeId type,
                            uint32_t ref_id, uint32_t extra_id,
                            uint8_t ref_kind, bool auto_deref) {
    if (key == NULL) {
        return;
    }
    if (m->expr_map_cap == 0) {
        if (!expr_map_grow(m, 64)) {
            return;
        }
    } else if ((m->expr_map_count + 1) * 10 >= m->expr_map_cap * 7) {
        if (!expr_map_grow(m, m->expr_map_cap * 2)) {
            return;
        }
    }

    size_t mask = m->expr_map_cap - 1;
    size_t idx = ptr_hash(key) & mask;
    while (m->expr_map[idx].key != NULL && m->expr_map[idx].key != key) {
        idx = (idx + 1) & mask;
    }
    if (m->expr_map[idx].key == NULL) {
        m->expr_map_count++;
    }
    m->expr_map[idx].key = key;
    m->expr_map[idx].type = type;
    m->expr_map[idx].ref_id = ref_id;
    m->expr_map[idx].extra_id = extra_id;
    m->expr_map[idx].ref_kind = ref_kind;
    m->expr_map[idx].auto_deref = auto_deref;
}

static void expr_map_set_unsize(SemaModule *m, const AstExpr *key,
                                TypeId dst_ty, uint32_t trait_id,
                                TypeId src_inner) {
    if (m == NULL || key == NULL || m->expr_map_cap == 0) {
        return;
    }
    size_t mask = m->expr_map_cap - 1;
    size_t idx = ptr_hash(key) & mask;
    while (m->expr_map[idx].key != NULL) {
        if (m->expr_map[idx].key == key) {
            m->expr_map[idx].unsize_to = dst_ty;
            m->expr_map[idx].unsize_trait_id = trait_id;
            m->expr_map[idx].unsize_src_inner = src_inner;
            return;
        }
        idx = (idx + 1) & mask;
    }
}

static void expr_map_put(SemaModule *m, const AstExpr *key, TypeId type,
                         uint32_t ref_id, uint8_t ref_kind) {
    expr_map_put_ex(m, key, type, ref_id, 0, ref_kind, false);
}

static const SemaExprEntry *expr_map_get(const SemaModule *m,
                                         const AstExpr *key) {
    if (m == NULL || key == NULL || m->expr_map_cap == 0) {
        return NULL;
    }
    size_t mask = m->expr_map_cap - 1;
    size_t idx = ptr_hash(key) & mask;
    while (m->expr_map[idx].key != NULL) {
        if (m->expr_map[idx].key == key) {
            return &m->expr_map[idx];
        }
        idx = (idx + 1) & mask;
    }
    return NULL;
}

static bool stmt_map_grow(SemaModule *m, size_t new_cap) {
    SemaStmtEntry *entries = ARENA_NEW_ARRAY(m->arena, SemaStmtEntry, new_cap);
    if (entries == NULL) {
        return false;
    }
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < m->stmt_map_cap; i++) {
        if (m->stmt_map[i].key != NULL) {
            size_t idx = ptr_hash(m->stmt_map[i].key) & mask;
            while (entries[idx].key != NULL) {
                idx = (idx + 1) & mask;
            }
            entries[idx] = m->stmt_map[i];
        }
    }
    m->stmt_map = entries;
    m->stmt_map_cap = new_cap;
    return true;
}

static void stmt_map_put(SemaModule *m, const AstStmt *key, uint32_t var_id) {
    if (key == NULL) {
        return;
    }
    if (m->stmt_map_cap == 0) {
        if (!stmt_map_grow(m, 32)) {
            return;
        }
    } else if ((m->stmt_map_count + 1) * 10 >= m->stmt_map_cap * 7) {
        if (!stmt_map_grow(m, m->stmt_map_cap * 2)) {
            return;
        }
    }

    size_t mask = m->stmt_map_cap - 1;
    size_t idx = ptr_hash(key) & mask;
    while (m->stmt_map[idx].key != NULL && m->stmt_map[idx].key != key) {
        idx = (idx + 1) & mask;
    }
    if (m->stmt_map[idx].key == NULL) {
        m->stmt_map_count++;
    }
    m->stmt_map[idx].key = key;
    m->stmt_map[idx].var_id = var_id;
}

static bool pat_map_grow(SemaModule *m, size_t new_cap) {
    SemaPatEntry *entries = ARENA_NEW_ARRAY(m->arena, SemaPatEntry, new_cap);
    if (entries == NULL) {
        return false;
    }
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < m->pat_map_cap; i++) {
        if (m->pat_map[i].key != NULL) {
            size_t idx = ptr_hash(m->pat_map[i].key) & mask;
            while (entries[idx].key != NULL) {
                idx = (idx + 1) & mask;
            }
            entries[idx] = m->pat_map[i];
        }
    }
    m->pat_map = entries;
    m->pat_map_cap = new_cap;
    return true;
}

static void pat_map_put(SemaModule *m, const AstPattern *key, uint32_t tag,
                        uint32_t *binding_var_ids, size_t binding_count) {
    if (key == NULL) {
        return;
    }
    if (m->pat_map_cap == 0) {
        if (!pat_map_grow(m, 32)) {
            return;
        }
    } else if ((m->pat_map_count + 1) * 10 >= m->pat_map_cap * 7) {
        if (!pat_map_grow(m, m->pat_map_cap * 2)) {
            return;
        }
    }
    size_t mask = m->pat_map_cap - 1;
    size_t idx = ptr_hash(key) & mask;
    while (m->pat_map[idx].key != NULL && m->pat_map[idx].key != key) {
        idx = (idx + 1) & mask;
    }
    if (m->pat_map[idx].key == NULL) {
        m->pat_map_count++;
    }
    m->pat_map[idx].key = key;
    m->pat_map[idx].tag = tag;
    m->pat_map[idx].binding_var_ids = binding_var_ids;
    m->pat_map[idx].binding_count = binding_count;
}

static TypeId add_type(SemaModule *m, Type ty) {
    if (m->type_count == m->type_cap) {
        size_t new_cap = m->type_cap == 0 ? 16 : m->type_cap * 2;
        Type *next = ARENA_NEW_ARRAY(m->arena, Type, new_cap);
        if (next == NULL) {
            return TYPE_ERROR;
        }
        if (m->type_count > 0) {
            memcpy(next, m->types, m->type_count * sizeof(Type));
        }
        m->types = next;
        m->type_cap = new_cap;
    }
    TypeId id = (TypeId)m->type_count++;
    m->types[id] = ty;
    return id;
}

static TypeId intern_ptr_type(SemaModule *m, bool is_mut, TypeId pointee) {
    for (size_t i = 0; i < m->type_count; i++) {
        if (m->types[i].kind == TY_PTR && m->types[i].ptr_is_mut == is_mut &&
            m->types[i].ptr_pointee == pointee) {
            return (TypeId)i;
        }
    }
    Type t;
    memset(&t, 0, sizeof(t));
    t.kind = TY_PTR;
    t.ptr_is_mut = is_mut;
    t.ptr_pointee = pointee;
    return add_type(m, t);
}

static TypeId intern_ref_type(SemaModule *m, bool is_mut, TypeId inner) {
    for (size_t i = 0; i < m->type_count; i++) {
        if (m->types[i].kind == TY_REF && m->types[i].ref_is_mut == is_mut &&
            m->types[i].ref_inner == inner) {
            return (TypeId)i;
        }
    }
    Type t;
    memset(&t, 0, sizeof(t));
    t.kind = TY_REF;
    t.ref_is_mut = is_mut;
    t.ref_inner = inner;
    return add_type(m, t);
}

static TypeId intern_option_type(SemaModule *m, TypeId inner) {
    for (size_t i = 0; i < m->type_count; i++) {
        if (m->types[i].kind == TY_OPTION && m->types[i].opt_inner == inner) {
            return (TypeId)i;
        }
    }
    Type t;
    memset(&t, 0, sizeof(t));
    t.kind = TY_OPTION;
    t.opt_inner = inner;
    return add_type(m, t);
}

static TypeId intern_result_type(SemaModule *m, TypeId ok_ty, TypeId err_ty) {
    for (size_t i = 0; i < m->type_count; i++) {
        if (m->types[i].kind == TY_RESULT && m->types[i].res_ok == ok_ty &&
            m->types[i].res_err == err_ty) {
            return (TypeId)i;
        }
    }
    Type t;
    memset(&t, 0, sizeof(t));
    t.kind = TY_RESULT;
    t.res_ok = ok_ty;
    t.res_err = err_ty;
    return add_type(m, t);
}

static TypeId intern_array_type(SemaModule *m, TypeId elem, uint64_t len) {
    for (size_t i = 0; i < m->type_count; i++) {
        if (m->types[i].kind == TY_ARRAY && m->types[i].array_elem == elem &&
            m->types[i].array_len == len) {
            return (TypeId)i;
        }
    }
    Type t;
    memset(&t, 0, sizeof(t));
    t.kind = TY_ARRAY;
    t.array_elem = elem;
    t.array_len = len;
    return add_type(m, t);
}

static TypeId intern_slice_type(SemaModule *m, TypeId elem) {
    for (size_t i = 0; i < m->type_count; i++) {
        if (m->types[i].kind == TY_SLICE && m->types[i].slice_elem == elem) {
            return (TypeId)i;
        }
    }
    Type t;
    memset(&t, 0, sizeof(t));
    t.kind = TY_SLICE;
    t.slice_elem = elem;
    return add_type(m, t);
}

static TypeId intern_dyn_type(SemaModule *m, uint32_t trait_id) {
    for (size_t i = 0; i < m->type_count; i++) {
        if (m->types[i].kind == TY_DYN && m->types[i].def_id == trait_id) {
            return (TypeId)i;
        }
    }
    Type t;
    memset(&t, 0, sizeof(t));
    t.kind = TY_DYN;
    t.def_id = trait_id;
    return add_type(m, t);
}

static void init_builtin_types(SemaModule *m) {
    Type t;
    memset(&t, 0, sizeof(t));

    t.kind = TY_ERROR;
    (void)add_type(m, t); /* 0: TYPE_ERROR */

    t.kind = TY_UNIT;
    (void)add_type(m, t); /* 1: TYPE_UNIT */

    t.kind = TY_BOOL;
    (void)add_type(m, t); /* 2: TYPE_BOOL */

    t.kind = TY_I32;
    (void)add_type(m, t); /* 3: TYPE_I32 */

    t.kind = TY_U8;
    (void)add_type(m, t); /* 4: TYPE_U8 */

    t.kind = TY_PTR;
    t.ptr_is_mut = false;
    t.ptr_pointee = TYPE_U8;
    (void)add_type(m, t); /* 5: TYPE_PTR_CONST_U8 */

    t.kind = TY_PTR;
    t.ptr_is_mut = true;
    t.ptr_pointee = TYPE_U8;
    (void)add_type(m, t); /* 6: TYPE_PTR_MUT_U8 */

    memset(&t, 0, sizeof(t));
    t.kind = TY_USIZE;
    (void)add_type(m, t); /* 7: TYPE_USIZE */

    t.kind = TY_ISIZE;
    (void)add_type(m, t); /* 8: TYPE_ISIZE */

    t.kind = TY_U32;
    (void)add_type(m, t); /* 9: TYPE_U32 */

    t.kind = TY_U64;
    (void)add_type(m, t); /* 10: TYPE_U64 */

    t.kind = TY_I64;
    (void)add_type(m, t); /* 11: TYPE_I64 */

    memset(&t, 0, sizeof(t));
    t.kind = TY_SLICE;
    t.slice_elem = TYPE_U8;
    (void)add_type(m, t); /* 12: TYPE_STR_SLICE */

    memset(&t, 0, sizeof(t));
    t.kind = TY_REF;
    t.ref_is_mut = false;
    t.ref_inner = TYPE_STR_SLICE;
    (void)add_type(m, t); /* 13: TYPE_STR_REF */

    memset(&t, 0, sizeof(t));
    t.kind = TY_I8;
    (void)add_type(m, t); /* 14: TYPE_I8 */

    t.kind = TY_I16;
    (void)add_type(m, t); /* 15: TYPE_I16 */

    t.kind = TY_U16;
    (void)add_type(m, t); /* 16: TYPE_U16 */

    t.kind = TY_F32;
    (void)add_type(m, t); /* 17: TYPE_F32 */

    t.kind = TY_F64;
    (void)add_type(m, t); /* 18: TYPE_F64 */

    t.kind = TY_SELF_PARAM;
    (void)add_type(m, t); /* 19: TYPE_SELF_PLACEHOLDER */
}

static TypeId intern_fn_ptr_type(SemaModule *m, bool is_unsafe,
                                 const TypeId *params, size_t param_count,
                                 TypeId ret) {
    for (size_t i = 0; i < m->type_count; i++) {
        const Type *t = &m->types[i];
        if (t->kind == TY_FN_PTR && t->fn_is_unsafe == is_unsafe &&
            t->fn_ret == ret && t->fn_param_count == param_count) {
            bool same = true;
            for (size_t p = 0; p < param_count; p++) {
                if (t->fn_params[p] != params[p]) {
                    same = false;
                    break;
                }
            }
            if (same) {
                return (TypeId)i;
            }
        }
    }
    Type t;
    memset(&t, 0, sizeof(t));
    t.kind = TY_FN_PTR;
    t.fn_is_unsafe = is_unsafe;
    t.fn_param_count = param_count;
    if (param_count > 0) {
        t.fn_params = ARENA_NEW_ARRAY(m->arena, TypeId, param_count);
        memcpy(t.fn_params, params, param_count * sizeof(TypeId));
    }
    t.fn_ret = ret;
    return add_type(m, t);
}

static bool fn_ptr_safe_coercible(const SemaModule *sema, TypeId expected,
                                  TypeId actual) {
    const Type *et = sema_get_type(sema, expected);
    const Type *at = sema_get_type(sema, actual);
    if (et == NULL || at == NULL || et->kind != TY_FN_PTR ||
        at->kind != TY_FN_PTR) {
        return false;
    }
    if (!et->fn_is_unsafe || at->fn_is_unsafe) {
        return false;
    }
    if (et->fn_ret != at->fn_ret || et->fn_param_count != at->fn_param_count) {
        return false;
    }
    for (size_t i = 0; i < et->fn_param_count; i++) {
        if (et->fn_params[i] != at->fn_params[i]) {
            return false;
        }
    }
    return true;
}

const Type *sema_get_type(const SemaModule *sema, TypeId id) {
    if (sema == NULL || id >= sema->type_count) {
        return NULL;
    }
    return &sema->types[id];
}

const SemaStruct *sema_get_struct(const SemaModule *sema, uint32_t id) {
    if (sema == NULL || id >= sema->struct_count) {
        return NULL;
    }
    return &sema->structs[id];
}

const SemaEnum *sema_get_enum(const SemaModule *sema, uint32_t id) {
    if (sema == NULL || id >= sema->enum_count) {
        return NULL;
    }
    return &sema->enums[id];
}

const SemaTrait *sema_get_trait(const SemaModule *sema, uint32_t id) {
    if (sema == NULL || id >= sema->trait_count) {
        return NULL;
    }
    return &sema->traits[id];
}

const SemaConst *sema_get_const(const SemaModule *sema, uint32_t id) {
    if (sema == NULL || id >= sema->const_count) {
        return NULL;
    }
    return &sema->consts[id];
}

const SemaTraitImpl *sema_find_trait_impl(const SemaModule *sema,
                                          uint32_t trait_id,
                                          TypeId target_type) {
    if (sema == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < sema->trait_impl_count; i++) {
        if (sema->trait_impls[i].trait_id == trait_id &&
            sema->trait_impls[i].target_type == target_type) {
            return &sema->trait_impls[i];
        }
    }
    return NULL;
}

bool sema_type_is_zst(const SemaModule *sema, TypeId id) {
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        return false;
    }
    if (t->kind == TY_UNIT) {
        return true;
    }
    if (t->kind == TY_STRUCT) {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        if (s == NULL || s->is_extern_c) {
            return false;
        }
        for (size_t i = 0; i < s->field_count; i++) {
            if (!sema_type_is_zst(sema, s->fields[i].type)) {
                return false;
            }
        }
        return true;
    }
    if (t->kind == TY_ARRAY) {
        return t->array_len == 0 || sema_type_is_zst(sema, t->array_elem);
    }
    return false;
}

const char *sema_type_name(const SemaModule *sema, TypeId id, char *buf,
                           size_t buf_size) {
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        (void)snprintf(buf, buf_size, "<invalid>");
        return buf;
    }
    switch (t->kind) {
    case TY_ERROR:
        (void)snprintf(buf, buf_size, "<error>");
        return buf;
    case TY_UNIT:
        (void)snprintf(buf, buf_size, "()");
        return buf;
    case TY_BOOL:
        (void)snprintf(buf, buf_size, "bool");
        return buf;
    case TY_I8:
        (void)snprintf(buf, buf_size, "i8");
        return buf;
    case TY_I16:
        (void)snprintf(buf, buf_size, "i16");
        return buf;
    case TY_I32:
        (void)snprintf(buf, buf_size, "i32");
        return buf;
    case TY_U8:
        (void)snprintf(buf, buf_size, "u8");
        return buf;
    case TY_U16:
        (void)snprintf(buf, buf_size, "u16");
        return buf;
    case TY_USIZE:
        (void)snprintf(buf, buf_size, "usize");
        return buf;
    case TY_ISIZE:
        (void)snprintf(buf, buf_size, "isize");
        return buf;
    case TY_U32:
        (void)snprintf(buf, buf_size, "u32");
        return buf;
    case TY_U64:
        (void)snprintf(buf, buf_size, "u64");
        return buf;
    case TY_I64:
        (void)snprintf(buf, buf_size, "i64");
        return buf;
    case TY_F32:
        (void)snprintf(buf, buf_size, "f32");
        return buf;
    case TY_F64:
        (void)snprintf(buf, buf_size, "f64");
        return buf;
    case TY_PTR: {
        char inner[64];
        sema_type_name(sema, t->ptr_pointee, inner, sizeof(inner));
        (void)snprintf(buf, buf_size, "%s%s",
                       t->ptr_is_mut ? "*mut " : "*const ", inner);
        return buf;
    }
    case TY_REF: {
        char inner[64];
        sema_type_name(sema, t->ref_inner, inner, sizeof(inner));
        (void)snprintf(buf, buf_size, "%s%s", t->ref_is_mut ? "&mut " : "&",
                       inner);
        return buf;
    }
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        (void)snprintf(buf, buf_size, "%s",
                       s != NULL ? interner_cstr(sema->interner, s->name)
                                 : "<struct>");
        return buf;
    }
    case TY_ENUM: {
        const SemaEnum *e = sema_get_enum(sema, t->def_id);
        (void)snprintf(buf, buf_size, "%s",
                       e != NULL ? interner_cstr(sema->interner, e->name)
                                 : "<enum>");
        return buf;
    }
    case TY_OPTION: {
        char inner[64];
        sema_type_name(sema, t->opt_inner, inner, sizeof(inner));
        (void)snprintf(buf, buf_size, "Option<%s>", inner);
        return buf;
    }
    case TY_RESULT: {
        char ok_b[64];
        char err_b[64];
        sema_type_name(sema, t->res_ok, ok_b, sizeof(ok_b));
        sema_type_name(sema, t->res_err, err_b, sizeof(err_b));
        (void)snprintf(buf, buf_size, "Result<%s, %s>", ok_b, err_b);
        return buf;
    }
    case TY_ARRAY: {
        char eb[64];
        sema_type_name(sema, t->array_elem, eb, sizeof(eb));
        (void)snprintf(buf, buf_size, "[%s; %llu]", eb,
                       (unsigned long long)t->array_len);
        return buf;
    }
    case TY_SLICE: {
        char eb[64];
        sema_type_name(sema, t->slice_elem, eb, sizeof(eb));
        (void)snprintf(buf, buf_size, "[%s]", eb);
        return buf;
    }
    case TY_FN_PTR: {
        size_t pos = 0;
        pos += (size_t)snprintf(buf + pos, pos < buf_size ? buf_size - pos : 0,
                                "%sfn(", t->fn_is_unsafe ? "unsafe " : "");
        for (size_t i = 0; i < t->fn_param_count; i++) {
            if (i > 0 && pos < buf_size) {
                pos += (size_t)snprintf(buf + pos, buf_size - pos, ", ");
            }
            char pb[64];
            sema_type_name(sema, t->fn_params[i], pb, sizeof(pb));
            if (pos < buf_size) {
                pos += (size_t)snprintf(buf + pos, buf_size - pos, "%s", pb);
            }
        }
        char rb[64];
        sema_type_name(sema, t->fn_ret, rb, sizeof(rb));
        if (pos < buf_size) {
            (void)snprintf(buf + pos, buf_size - pos, ") -> %s", rb);
        }
        return buf;
    }
    case TY_DYN: {
        const SemaTrait *tr = sema_get_trait(sema, t->def_id);
        (void)snprintf(buf, buf_size, "dyn %s",
                       tr != NULL ? interner_cstr(sema->interner, tr->name)
                                  : "<trait>");
        return buf;
    }
    case TY_SELF_PARAM:
        (void)snprintf(buf, buf_size, "Self");
        return buf;
    }
    (void)snprintf(buf, buf_size, "<unknown>");
    return buf;
}

static bool type_contains_self_placeholder(const SemaModule *sema, TypeId id,
                                           int depth) {
    if (depth > 32) {
        return false;
    }
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        return false;
    }
    switch (t->kind) {
    case TY_SELF_PARAM:
        return true;
    case TY_PTR:
        return type_contains_self_placeholder(sema, t->ptr_pointee, depth + 1);
    case TY_REF:
        return type_contains_self_placeholder(sema, t->ref_inner, depth + 1);
    case TY_OPTION:
        return type_contains_self_placeholder(sema, t->opt_inner, depth + 1);
    case TY_RESULT:
        return type_contains_self_placeholder(sema, t->res_ok, depth + 1) ||
               type_contains_self_placeholder(sema, t->res_err, depth + 1);
    case TY_ARRAY:
        return type_contains_self_placeholder(sema, t->array_elem, depth + 1);
    case TY_SLICE:
        return type_contains_self_placeholder(sema, t->slice_elem, depth + 1);
    case TY_FN_PTR:
        if (type_contains_self_placeholder(sema, t->fn_ret, depth + 1)) {
            return true;
        }
        for (size_t i = 0; i < t->fn_param_count; i++) {
            if (type_contains_self_placeholder(sema, t->fn_params[i],
                                               depth + 1)) {
                return true;
            }
        }
        return false;
    default:
        return false;
    }
}

static const char *sema_type_mangle(const SemaModule *sema, TypeId id,
                                    char *buf, size_t buf_size) {
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        (void)snprintf(buf, buf_size, "err");
        return buf;
    }
    switch (t->kind) {
    case TY_UNIT:
        (void)snprintf(buf, buf_size, "unit");
        return buf;
    case TY_BOOL:
        (void)snprintf(buf, buf_size, "bool");
        return buf;
    case TY_I8:
        (void)snprintf(buf, buf_size, "i8");
        return buf;
    case TY_I16:
        (void)snprintf(buf, buf_size, "i16");
        return buf;
    case TY_I32:
        (void)snprintf(buf, buf_size, "i32");
        return buf;
    case TY_I64:
        (void)snprintf(buf, buf_size, "i64");
        return buf;
    case TY_ISIZE:
        (void)snprintf(buf, buf_size, "isize");
        return buf;
    case TY_U8:
        (void)snprintf(buf, buf_size, "u8");
        return buf;
    case TY_U16:
        (void)snprintf(buf, buf_size, "u16");
        return buf;
    case TY_U32:
        (void)snprintf(buf, buf_size, "u32");
        return buf;
    case TY_U64:
        (void)snprintf(buf, buf_size, "u64");
        return buf;
    case TY_USIZE:
        (void)snprintf(buf, buf_size, "usize");
        return buf;
    case TY_F32:
        (void)snprintf(buf, buf_size, "f32");
        return buf;
    case TY_F64:
        (void)snprintf(buf, buf_size, "f64");
        return buf;
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        (void)snprintf(buf, buf_size, "%s",
                       s != NULL ? interner_cstr(sema->interner, s->name)
                                 : "struct");
        return buf;
    }
    case TY_ENUM: {
        const SemaEnum *e = sema_get_enum(sema, t->def_id);
        (void)snprintf(buf, buf_size, "%s",
                       e != NULL ? interner_cstr(sema->interner, e->name)
                                 : "enum");
        return buf;
    }
    case TY_PTR: {
        char inner[64];
        sema_type_mangle(sema, t->ptr_pointee, inner, sizeof(inner));
        (void)snprintf(buf, buf_size, "ptr_%s_%s",
                       t->ptr_is_mut ? "mut" : "const", inner);
        return buf;
    }
    case TY_REF: {
        if (id == TYPE_STR_REF) {
            (void)snprintf(buf, buf_size, "ref_str");
            return buf;
        }
        char inner[64];
        sema_type_mangle(sema, t->ref_inner, inner, sizeof(inner));
        (void)snprintf(buf, buf_size, "%s_%s",
                       t->ref_is_mut ? "mut" : "ref", inner);
        return buf;
    }
    case TY_SLICE: {
        char elem[64];
        sema_type_mangle(sema, t->slice_elem, elem, sizeof(elem));
        (void)snprintf(buf, buf_size, "slice_%s", elem);
        return buf;
    }
    case TY_ARRAY: {
        char elem[64];
        sema_type_mangle(sema, t->array_elem, elem, sizeof(elem));
        (void)snprintf(buf, buf_size, "arr_%llu_%s",
                       (unsigned long long)t->array_len, elem);
        return buf;
    }
    case TY_OPTION: {
        char inner[64];
        sema_type_mangle(sema, t->opt_inner, inner, sizeof(inner));
        (void)snprintf(buf, buf_size, "opt_%s", inner);
        return buf;
    }
    case TY_RESULT: {
        char okb[48];
        char errb[48];
        sema_type_mangle(sema, t->res_ok, okb, sizeof(okb));
        sema_type_mangle(sema, t->res_err, errb, sizeof(errb));
        (void)snprintf(buf, buf_size, "res_%s_%s", okb, errb);
        return buf;
    }
    case TY_FN_PTR:
        (void)snprintf(buf, buf_size, "fn_%u", id);
        return buf;
    default:
        (void)snprintf(buf, buf_size, "ty_%u", id);
        return buf;
    }
}

static bool is_int_type(TypeId id) {
    return id == TYPE_I8 || id == TYPE_I16 || id == TYPE_I32 ||
           id == TYPE_I64 || id == TYPE_ISIZE || id == TYPE_U8 ||
           id == TYPE_U16 || id == TYPE_U32 || id == TYPE_U64 ||
           id == TYPE_USIZE;
}

static bool is_signed_int_type(TypeId id) {
    return id == TYPE_I8 || id == TYPE_I16 || id == TYPE_I32 ||
           id == TYPE_I64 || id == TYPE_ISIZE;
}

static bool is_float_type(TypeId id) {
    return id == TYPE_F32 || id == TYPE_F64;
}

static bool is_numeric_type(TypeId id) {
    return is_int_type(id) || is_float_type(id);
}

static bool int_val_fits_type(uint64_t val, TypeId ty) {
    switch (ty) {
    case TYPE_I8:
        return val <= 127ULL;
    case TYPE_U8:
        return val <= 255ULL;
    case TYPE_I16:
        return val <= 32767ULL;
    case TYPE_U16:
        return val <= 65535ULL;
    case TYPE_I32:
        return val <= 2147483647ULL;
    case TYPE_U32:
        return val <= 4294967295ULL;
    case TYPE_I64:
        return val <= 9223372036854775807ULL;
    case TYPE_ISIZE:
        return val <= (uint64_t)PTRDIFF_MAX;
    case TYPE_U64:
    case TYPE_USIZE:
        return true;
    default:
        return false;
    }
}

static SemaConst *lookup_const(SemaCtx *ctx, SymId name) {
    for (size_t i = 0; i < ctx->mod->const_count; i++) {
        if (ctx->mod->consts[i].name == name) {
            return &ctx->mod->consts[i];
        }
    }
    return NULL;
}

static SemaStruct *lookup_struct(SemaCtx *ctx, SymId name) {
    for (size_t i = 0; i < ctx->mod->struct_count; i++) {
        if (ctx->mod->structs[i].name == name) {
            return &ctx->mod->structs[i];
        }
    }
    return NULL;
}

static SemaEnum *lookup_enum(SemaCtx *ctx, SymId name) {
    for (size_t i = 0; i < ctx->mod->enum_count; i++) {
        if (ctx->mod->enums[i].name == name) {
            return &ctx->mod->enums[i];
        }
    }
    return NULL;
}

static SemaTrait *lookup_trait(SemaCtx *ctx, SymId name) {
    for (size_t i = 0; i < ctx->mod->trait_count; i++) {
        if (ctx->mod->traits[i].name == name) {
            return &ctx->mod->traits[i];
        }
    }
    return NULL;
}

static SemaTypeAlias *lookup_type_alias(SemaCtx *ctx, SymId name) {
    for (size_t i = 0; i < ctx->type_alias_count; i++) {
        if (ctx->type_aliases[i].name == name) {
            return &ctx->type_aliases[i];
        }
    }
    return NULL;
}

static TypeId resolve_ast_type(SemaCtx *ctx, const AstType *ty);

static TypeId resolve_type_alias(SemaCtx *ctx, SemaTypeAlias *ta) {
    if (ta == NULL) {
        return TYPE_ERROR;
    }
    if (ta->state == 2) {
        return ta->resolved;
    }
    if (ta->state == 1) {
        diag_error(ctx->diags, "E0302", ta->ast->name_span,
                   "cyclic type alias '%s'",
                   interner_cstr(ctx->interner, ta->name));
        ta->resolved = TYPE_ERROR;
        ta->state = 2;
        return TYPE_ERROR;
    }
    ta->state = 1;
    const SymId *saved_lts = ctx->cur_lifetimes;
    size_t saved_lt_cnt = ctx->cur_lifetime_count;
    const SymId *saved_outer_lts = ctx->cur_outer_lifetimes;
    size_t saved_outer_cnt = ctx->cur_outer_lifetime_count;
    bool saved_in_struct = ctx->in_struct_def;
    ctx->cur_lifetimes = ta->ast->lifetime_params;
    ctx->cur_lifetime_count = ta->ast->lifetime_param_count;
    ctx->cur_outer_lifetimes = NULL;
    ctx->cur_outer_lifetime_count = 0;
    ctx->in_struct_def = false;
    ta->resolved = resolve_ast_type(ctx, ta->ast->ret_type);
    ctx->cur_lifetimes = saved_lts;
    ctx->cur_lifetime_count = saved_lt_cnt;
    ctx->cur_outer_lifetimes = saved_outer_lts;
    ctx->cur_outer_lifetime_count = saved_outer_cnt;
    ctx->in_struct_def = saved_in_struct;
    ta->state = 2;
    return ta->resolved;
}

static TypeId lookup_impl_target_type(SemaCtx *ctx, SymId name,
                                      SemaStruct **out_struct,
                                      SemaEnum **out_enum) {
    if (out_struct != NULL) {
        *out_struct = NULL;
    }
    if (out_enum != NULL) {
        *out_enum = NULL;
    }
    SemaStruct *s = lookup_struct(ctx, name);
    if (s != NULL) {
        if (out_struct != NULL) {
            *out_struct = s;
        }
        return s->type_id;
    }
    SemaEnum *e = lookup_enum(ctx, name);
    if (e != NULL) {
        if (out_enum != NULL) {
            *out_enum = e;
        }
        return e->type_id;
    }
    if (name == ctx->sym_i8) {
        return TYPE_I8;
    }
    if (name == ctx->sym_i16) {
        return TYPE_I16;
    }
    if (name == ctx->sym_i32) {
        return TYPE_I32;
    }
    if (name == ctx->sym_u8) {
        return TYPE_U8;
    }
    if (name == ctx->sym_u16) {
        return TYPE_U16;
    }
    if (name == ctx->sym_usize) {
        return TYPE_USIZE;
    }
    if (name == ctx->sym_isize) {
        return TYPE_ISIZE;
    }
    if (name == ctx->sym_u32) {
        return TYPE_U32;
    }
    if (name == ctx->sym_u64) {
        return TYPE_U64;
    }
    if (name == ctx->sym_i64) {
        return TYPE_I64;
    }
    if (name == ctx->sym_f32) {
        return TYPE_F32;
    }
    if (name == ctx->sym_f64) {
        return TYPE_F64;
    }
    if (name == ctx->sym_bool) {
        return TYPE_BOOL;
    }
    SemaTypeAlias *ta = lookup_type_alias(ctx, name);
    if (ta != NULL) {
        TypeId resolved = resolve_type_alias(ctx, ta);
        const Type *rt = sema_get_type(ctx->mod, resolved);
        if (rt != NULL && rt->kind == TY_STRUCT && out_struct != NULL) {
            *out_struct = &ctx->mod->structs[rt->def_id];
        } else if (rt != NULL && rt->kind == TY_ENUM && out_enum != NULL) {
            *out_enum = &ctx->mod->enums[rt->def_id];
        }
        return resolved;
    }
    return TYPE_ERROR;
}

static SemaFn *lookup_fn(SemaCtx *ctx, SymId name) {
    for (size_t i = 0; i < ctx->mod->fn_count; i++) {
        if (ctx->mod->fns[i].name == name) {
            return &ctx->mod->fns[i];
        }
    }
    return NULL;
}

static bool type_name_exists(SemaCtx *ctx, SymId name) {
    return name == ctx->sym_i8 || name == ctx->sym_i16 ||
           name == ctx->sym_i32 || name == ctx->sym_u8 ||
           name == ctx->sym_u16 || name == ctx->sym_usize ||
           name == ctx->sym_isize || name == ctx->sym_u32 ||
           name == ctx->sym_u64 || name == ctx->sym_i64 ||
           name == ctx->sym_f32 || name == ctx->sym_f64 ||
           name == ctx->sym_bool || name == ctx->sym_str ||
           name == ctx->sym_option || name == ctx->sym_result ||
           lookup_struct(ctx, name) != NULL || lookup_enum(ctx, name) != NULL ||
           lookup_type_alias(ctx, name) != NULL;
}

static TypeId resolve_ast_type(SemaCtx *ctx, const AstType *ty) {
    if (ty == NULL) {
        return TYPE_ERROR;
    }
    switch (ty->kind) {
    case AST_TYPE_UNIT:
        return TYPE_UNIT;
    case AST_TYPE_TYPE:
    case AST_TYPE_CALL:
        return TYPE_ERROR;
    case AST_TYPE_NAMED: {
        SymId name = ty->as.named.name;
        if (name == ctx->sym_option) {
            if (ty->as.named.type_arg_count != 1) {
                diag_error(ctx->diags, "E0302", ty->span,
                           "Option expects 1 type argument, found %zu",
                           ty->as.named.type_arg_count);
                return TYPE_ERROR;
            }
            TypeId inner = resolve_ast_type(ctx, ty->as.named.type_args[0]);
            if (inner == TYPE_ERROR) {
                return TYPE_ERROR;
            }
            return intern_option_type(ctx->mod, inner);
        }
        if (name == ctx->sym_result) {
            if (ty->as.named.type_arg_count != 2) {
                diag_error(ctx->diags, "E0302", ty->span,
                           "Result expects 2 type arguments, found %zu",
                           ty->as.named.type_arg_count);
                return TYPE_ERROR;
            }
            TypeId ok_ty = resolve_ast_type(ctx, ty->as.named.type_args[0]);
            TypeId err_ty = resolve_ast_type(ctx, ty->as.named.type_args[1]);
            if (ok_ty == TYPE_ERROR || err_ty == TYPE_ERROR) {
                return TYPE_ERROR;
            }
            return intern_result_type(ctx->mod, ok_ty, err_ty);
        }
        if (ty->as.named.type_arg_count > 0) {
            diag_error(ctx->diags, "E0302", ty->span,
                       "type '%s' does not take type arguments",
                       interner_cstr(ctx->interner, name));
            return TYPE_ERROR;
        }
        if (name == ctx->sym_self_type) {
            if (ctx->in_trait_def) {
                return TYPE_SELF_PLACEHOLDER;
            }
            if (ctx->cur_self_type == TYPE_ERROR) {
                diag_error(ctx->diags, "E0302", ty->span,
                           "'Self' can only be used inside an impl block");
                return TYPE_ERROR;
            }
            return ctx->cur_self_type;
        }
        if (name == ctx->sym_i8) {
            return TYPE_I8;
        }
        if (name == ctx->sym_i16) {
            return TYPE_I16;
        }
        if (name == ctx->sym_i32) {
            return TYPE_I32;
        }
        if (name == ctx->sym_u8) {
            return TYPE_U8;
        }
        if (name == ctx->sym_u16) {
            return TYPE_U16;
        }
        if (name == ctx->sym_usize) {
            return TYPE_USIZE;
        }
        if (name == ctx->sym_isize) {
            return TYPE_ISIZE;
        }
        if (name == ctx->sym_u32) {
            return TYPE_U32;
        }
        if (name == ctx->sym_u64) {
            return TYPE_U64;
        }
        if (name == ctx->sym_i64) {
            return TYPE_I64;
        }
        if (name == ctx->sym_f32) {
            return TYPE_F32;
        }
        if (name == ctx->sym_f64) {
            return TYPE_F64;
        }
        if (name == ctx->sym_bool) {
            return TYPE_BOOL;
        }
        if (name == ctx->sym_str) {
            return TYPE_STR_SLICE;
        }
        SemaStruct *s = lookup_struct(ctx, name);
        if (s != NULL) {
            for (size_t i = 0; i < ty->as.named.lifetime_arg_count; i++) {
                if (!lifetime_is_in_scope(ctx, ty->as.named.lifetime_args[i])) {
                    diag_error(
                        ctx->diags, "E0310", ty->as.named.lifetime_arg_spans[i],
                        "use of undeclared lifetime name '%s'",
                        interner_cstr(ctx->interner,
                                      ty->as.named.lifetime_args[i]));
                }
            }
            if (ty->as.named.lifetime_arg_count > 0 &&
                ty->as.named.lifetime_arg_count != s->lifetime_param_count) {
                diag_error(ctx->diags, "E0310", ty->span,
                           "struct '%s' expects %zu lifetime argument(s), "
                           "found %zu",
                           interner_cstr(ctx->interner, s->name),
                           s->lifetime_param_count,
                           ty->as.named.lifetime_arg_count);
            } else if (ctx->in_struct_def && s->lifetime_param_count > 0 &&
                       ty->as.named.lifetime_arg_count == 0) {
                diag_error(ctx->diags, "E0310", ty->span,
                           "missing lifetime specifier on struct field of type '%s'",
                           interner_cstr(ctx->interner, s->name));
            }
            return s->type_id;
        }
        SemaEnum *e = lookup_enum(ctx, name);
        if (e != NULL) {
            return e->type_id;
        }
        SemaTypeAlias *ta = lookup_type_alias(ctx, name);
        if (ta != NULL) {
            for (size_t i = 0; i < ty->as.named.lifetime_arg_count; i++) {
                if (!lifetime_is_in_scope(ctx, ty->as.named.lifetime_args[i])) {
                    diag_error(
                        ctx->diags, "E0310", ty->as.named.lifetime_arg_spans[i],
                        "use of undeclared lifetime name '%s'",
                        interner_cstr(ctx->interner,
                                      ty->as.named.lifetime_args[i]));
                }
            }
            if (ty->as.named.lifetime_arg_count > 0 &&
                ty->as.named.lifetime_arg_count !=
                    ta->ast->lifetime_param_count) {
                diag_error(ctx->diags, "E0310", ty->span,
                           "type alias '%s' expects %zu lifetime argument(s), "
                           "found %zu",
                           interner_cstr(ctx->interner, ta->name),
                           ta->ast->lifetime_param_count,
                           ty->as.named.lifetime_arg_count);
            }
            return resolve_type_alias(ctx, ta);
        }
        diag_error(ctx->diags, "E0302", ty->span, "unknown type '%s'",
                   interner_cstr(ctx->interner, name));
        return TYPE_ERROR;
    }
    case AST_TYPE_PTR: {
        TypeId pointee = resolve_ast_type(ctx, ty->as.ptr.pointee);
        if (pointee == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        return intern_ptr_type(ctx->mod, ty->as.ptr.is_mut, pointee);
    }
    case AST_TYPE_REF: {
        if (ty->as.ref.lifetime != SYM_INVALID) {
            if (!lifetime_is_in_scope(ctx, ty->as.ref.lifetime)) {
                diag_error(ctx->diags, "E0310", ty->as.ref.lifetime_span,
                           "use of undeclared lifetime name '%s'",
                           interner_cstr(ctx->interner, ty->as.ref.lifetime));
            }
        } else if (ctx->in_struct_def) {
            diag_error(ctx->diags, "E0310", ty->span,
                       "missing lifetime specifier on reference in struct");
        }
        TypeId inner = resolve_ast_type(ctx, ty->as.ref.inner);
        if (inner == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        return intern_ref_type(ctx->mod, ty->as.ref.is_mut, inner);
    }
    case AST_TYPE_ARRAY: {
        TypeId elem = resolve_ast_type(ctx, ty->as.array.elem);
        if (elem == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (ty->as.array.len_expr == NULL ||
            ty->as.array.len_expr->kind != AST_EXPR_INT_LIT) {
            diag_error(ctx->diags, "E0304", ty->span,
                       "array length must be a compile-time constant integer");
            return TYPE_ERROR;
        }
        return intern_array_type(ctx->mod, elem,
                                 ty->as.array.len_expr->as.int_val);
    }
    case AST_TYPE_SLICE: {
        TypeId elem = resolve_ast_type(ctx, ty->as.slice_elem);
        if (elem == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        return intern_slice_type(ctx->mod, elem);
    }
    case AST_TYPE_FN_PTR: {
        TypeId *pts = NULL;
        if (ty->as.fn_ptr.param_count > 0) {
            pts = ARENA_NEW_ARRAY(ctx->arena, TypeId, ty->as.fn_ptr.param_count);
            for (size_t i = 0; i < ty->as.fn_ptr.param_count; i++) {
                pts[i] = resolve_ast_type(ctx, ty->as.fn_ptr.param_types[i]);
                if (pts[i] == TYPE_ERROR) {
                    return TYPE_ERROR;
                }
            }
        }
        TypeId rt = resolve_ast_type(ctx, ty->as.fn_ptr.ret_type);
        if (rt == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        return intern_fn_ptr_type(ctx->mod, ty->as.fn_ptr.is_unsafe, pts,
                                  ty->as.fn_ptr.param_count, rt);
    }
    case AST_TYPE_DYN: {
        SemaTrait *tr = lookup_trait(ctx, ty->as.dyn.trait_name);
        if (tr == NULL) {
            diag_error(ctx->diags, "E0302", ty->as.dyn.trait_span,
                       "unknown trait '%s'",
                       interner_cstr(ctx->interner, ty->as.dyn.trait_name));
            return TYPE_ERROR;
        }
        if (!tr->is_object_safe) {
            diag_error(ctx->diags, "E0304", ty->as.dyn.trait_span,
                       "trait '%s' is not object-safe (cannot be used as "
                       "'dyn %s')",
                       interner_cstr(ctx->interner, tr->name),
                       interner_cstr(ctx->interner, tr->name));
            return TYPE_ERROR;
        }
        return intern_dyn_type(ctx->mod, tr->id);
    }
    }
    return TYPE_ERROR;
}

static uint32_t fn_add_local(SemaCtx *ctx, SemaFn *fn, SymId name, TypeId type,
                             bool is_mut) {
    if (fn->local_count == fn->local_cap) {
        uint32_t new_cap = fn->local_cap == 0 ? 8 : fn->local_cap * 2;
        TypeId *new_types = ARENA_NEW_ARRAY(ctx->arena, TypeId, new_cap);
        SymId *new_names = ARENA_NEW_ARRAY(ctx->arena, SymId, new_cap);
        bool *new_muts = ARENA_NEW_ARRAY(ctx->arena, bool, new_cap);
        if (new_types == NULL || new_names == NULL || new_muts == NULL) {
            return 0;
        }
        if (fn->local_count > 0) {
            memcpy(new_types, fn->local_types,
                   fn->local_count * sizeof(TypeId));
            memcpy(new_names, fn->local_names, fn->local_count * sizeof(SymId));
            memcpy(new_muts, fn->local_is_mut, fn->local_count * sizeof(bool));
        }
        fn->local_types = new_types;
        fn->local_names = new_names;
        fn->local_is_mut = new_muts;
        fn->local_cap = new_cap;
    }
    uint32_t id = fn->local_count++;
    fn->local_types[id] = type;
    fn->local_names[id] = name;
    fn->local_is_mut[id] = is_mut;
    return id;
}

static void push_scope(SemaCtx *ctx) {
    Scope *s = ARENA_NEW(ctx->arena, Scope);
    if (s == NULL) {
        return;
    }
    s->parent = ctx->cur_scope;
    ctx->cur_scope = s;
}

static void pop_scope(SemaCtx *ctx) {
    if (ctx->cur_scope != NULL) {
        ctx->cur_scope = ctx->cur_scope->parent;
    }
}

static const ScopeBinding *scope_lookup_local(const Scope *scope, SymId name) {
    if (scope == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < scope->count; i++) {
        if (scope->bindings[i].name == name) {
            return &scope->bindings[i];
        }
    }
    return NULL;
}

static const ScopeBinding *scope_lookup(const Scope *scope, SymId name) {
    for (const Scope *s = scope; s != NULL; s = s->parent) {
        const ScopeBinding *b = scope_lookup_local(s, name);
        if (b != NULL) {
            return b;
        }
    }
    return NULL;
}

static uint32_t scope_declare(SemaCtx *ctx, SymId name, TypeId type,
                              bool is_mut, Span span) {
    if (name == ctx->sym_underscore) {
        return fn_add_local(ctx, ctx->cur_fn, name, type, is_mut);
    }
    if (ctx->cur_scope != NULL &&
        scope_lookup_local(ctx->cur_scope, name) != NULL) {
        diag_error(ctx->diags, "E0301", span,
                   "duplicate binding '%s' in the same scope",
                   interner_cstr(ctx->interner, name));
        return 0;
    }

    uint32_t var_id = fn_add_local(ctx, ctx->cur_fn, name, type, is_mut);
    Scope *s = ctx->cur_scope;
    if (s == NULL) {
        return var_id;
    }
    if (s->count == s->cap) {
        size_t new_cap = s->cap == 0 ? 8 : s->cap * 2;
        ScopeBinding *next = ARENA_NEW_ARRAY(ctx->arena, ScopeBinding, new_cap);
        if (next == NULL) {
            return var_id;
        }
        if (s->count > 0) {
            memcpy(next, s->bindings, s->count * sizeof(ScopeBinding));
        }
        s->bindings = next;
        s->cap = new_cap;
    }
    s->bindings[s->count].name = name;
    s->bindings[s->count].var_id = var_id;
    s->bindings[s->count].type = type;
    s->bindings[s->count].is_mut = is_mut;
    s->bindings[s->count].span = span;
    s->count++;
    return var_id;
}

static void report_type_mismatch(SemaCtx *ctx, Span span, TypeId expected,
                                 TypeId actual) {
    if (expected == TYPE_ERROR || actual == TYPE_ERROR) {
        return;
    }
    char exp_buf[64];
    char act_buf[64];
    sema_type_name(ctx->mod, expected, exp_buf, sizeof(exp_buf));
    sema_type_name(ctx->mod, actual, act_buf, sizeof(act_buf));
    diag_error(ctx->diags, "E0304", span,
               "type mismatch: expected '%s', found '%s'", exp_buf, act_buf);
}

static bool expr_is_place(const AstExpr *expr) {
    if (expr == NULL) {
        return false;
    }
    if (expr->kind == AST_EXPR_IDENT || expr->kind == AST_EXPR_FIELD ||
        expr->kind == AST_EXPR_INDEX) {
        return true;
    }
    if (expr->kind == AST_EXPR_UNARY && expr->as.unary.op == AST_UN_DEREF) {
        return true;
    }
    return false;
}

static bool expr_is_mutable_place(SemaCtx *ctx, const AstExpr *expr) {
    if (expr == NULL) {
        return false;
    }
    if (expr->kind == AST_EXPR_IDENT) {
        const ScopeBinding *b = scope_lookup(ctx->cur_scope, expr->as.ident);
        if (b != NULL) {
            return b->is_mut;
        }
        const SemaConst *c = lookup_const(ctx, expr->as.ident);
        return c != NULL && c->is_static && c->is_mut;
    }
    if (expr->kind == AST_EXPR_FIELD) {
        TypeId base_ty = sema_expr_type(ctx->mod, expr->as.field.base);
        const Type *bt = sema_get_type(ctx->mod, base_ty);
        if (bt == NULL) {
            return false;
        }
        if (bt->kind == TY_REF) {
            return bt->ref_is_mut;
        }
        if (bt->kind == TY_PTR) {
            return bt->ptr_is_mut;
        }
        if (bt->kind == TY_STRUCT) {
            return expr_is_mutable_place(ctx, expr->as.field.base);
        }
        return false;
    }
    if (expr->kind == AST_EXPR_INDEX) {
        TypeId base_ty = sema_expr_type(ctx->mod, expr->as.index.base);
        const Type *bt = sema_get_type(ctx->mod, base_ty);
        if (bt == NULL) {
            return false;
        }
        if (bt->kind == TY_REF) {
            return bt->ref_is_mut;
        }
        if (bt->kind == TY_ARRAY) {
            return expr_is_mutable_place(ctx, expr->as.index.base);
        }
        return false;
    }
    if (expr->kind == AST_EXPR_UNARY && expr->as.unary.op == AST_UN_DEREF) {
        TypeId op_ty = sema_expr_type(ctx->mod, expr->as.unary.operand);
        const Type *ot = sema_get_type(ctx->mod, op_ty);
        if (ot == NULL) {
            return false;
        }
        if (ot->kind == TY_REF) {
            return ot->ref_is_mut;
        }
        if (ot->kind == TY_PTR) {
            return ot->ptr_is_mut;
        }
        return false;
    }
    return false;
}

static TypeId check_expr(SemaCtx *ctx, const AstExpr *expr, TypeId expected);
static bool check_stmt(SemaCtx *ctx, const AstStmt *stmt);
static bool check_block_with_value(SemaCtx *ctx, const AstBlock *block,
                                   TypeId expected, TypeId *out_ty);
static TypeId check_match_expr(SemaCtx *ctx, const AstExpr *expr,
                               TypeId expected, bool *out_all_diverge);
static TypeId check_try_expr(SemaCtx *ctx, const AstExpr *expr);

static const SemaVariant *find_variant(const SemaEnum *e, SymId name) {
    for (size_t i = 0; i < e->variant_count; i++) {
        if (e->variants[i].name == name) {
            return &e->variants[i];
        }
    }
    return NULL;
}

static SemaEnum *lookup_enum_or_self(SemaCtx *ctx, SymId name);

static TypeId check_enum_variant_call(SemaCtx *ctx, const AstExpr *expr) {
    const AstExpr *callee = expr->as.call.callee;
    SemaEnum *e = lookup_enum_or_self(ctx, callee->as.path.type_name);
    if (e == NULL) {
        diag_error(ctx->diags, "E0303", callee->as.path.type_span,
                   "undefined enum '%s'",
                   interner_cstr(ctx->interner, callee->as.path.type_name));
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }

    const SemaVariant *v = find_variant(e, callee->as.path.member);
    if (v == NULL) {
        diag_error(ctx->diags, "E0308", callee->as.path.member_span,
                   "enum '%s' has no variant '%s'",
                   interner_cstr(ctx->interner, e->name),
                   interner_cstr(ctx->interner, callee->as.path.member));
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }

    if (expr->as.call.arg_count != v->payload_count) {
        diag_error(ctx->diags, "E0306", expr->span,
                   "enum variant '%s::%s' expects %zu argument(s), found %zu",
                   interner_cstr(ctx->interner, e->name),
                   interner_cstr(ctx->interner, v->name), v->payload_count,
                   expr->as.call.arg_count);
    }

    size_t n_check = expr->as.call.arg_count < v->payload_count
                         ? expr->as.call.arg_count
                         : v->payload_count;
    for (size_t i = 0; i < n_check; i++) {
        TypeId exp_ty = v->payload_types[i];
        TypeId act_ty = check_expr(ctx, expr->as.call.args[i], exp_ty);
        if (exp_ty != TYPE_ERROR && act_ty != TYPE_ERROR && act_ty != exp_ty) {
            report_type_mismatch(ctx, expr->as.call.args[i]->span, exp_ty,
                                 act_ty);
        }
    }
    for (size_t i = n_check; i < expr->as.call.arg_count; i++) {
        (void)check_expr(ctx, expr->as.call.args[i], TYPE_ERROR);
    }

    expr_map_put_ex(ctx->mod, expr, e->type_id, e->id, v->tag, 4, false);
    return e->type_id;
}

static TypeId check_builtin_some(SemaCtx *ctx, const AstExpr *expr,
                                 TypeId expected) {
    if (expr->as.call.arg_count != 1) {
        diag_error(ctx->diags, "E0306", expr->span,
                   "Some expects 1 argument, found %zu",
                   expr->as.call.arg_count);
        for (size_t i = 0; i < expr->as.call.arg_count; i++) {
            (void)check_expr(ctx, expr->as.call.args[i], TYPE_ERROR);
        }
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    TypeId hint = TYPE_ERROR;
    const Type *et = sema_get_type(ctx->mod, expected);
    if (et != NULL && et->kind == TY_OPTION) {
        hint = et->opt_inner;
    }
    TypeId val_ty = check_expr(ctx, expr->as.call.args[0], hint);
    if (val_ty == TYPE_ERROR) {
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    if (hint != TYPE_ERROR && val_ty != hint) {
        report_type_mismatch(ctx, expr->as.call.args[0]->span, hint, val_ty);
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    TypeId opt_ty = intern_option_type(ctx->mod, val_ty);
    expr_map_put_ex(ctx->mod, expr, opt_ty, 0, 1, 6, false);
    return opt_ty;
}

static TypeId check_builtin_result_ctor(SemaCtx *ctx, const AstExpr *expr,
                                        bool is_ok, TypeId expected) {
    const char *cname = is_ok ? "Ok" : "Err";
    if (expr->as.call.arg_count != 1) {
        diag_error(ctx->diags, "E0306", expr->span,
                   "%s expects 1 argument, found %zu", cname,
                   expr->as.call.arg_count);
        for (size_t i = 0; i < expr->as.call.arg_count; i++) {
            (void)check_expr(ctx, expr->as.call.args[i], TYPE_ERROR);
        }
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    const Type *et = sema_get_type(ctx->mod, expected);
    if (et == NULL || et->kind != TY_RESULT) {
        diag_error(ctx->diags, "E0304", expr->span,
                   "cannot infer Result type for '%s'; add a type annotation",
                   cname);
        (void)check_expr(ctx, expr->as.call.args[0], TYPE_ERROR);
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    TypeId exp_payload = is_ok ? et->res_ok : et->res_err;
    TypeId act_ty = check_expr(ctx, expr->as.call.args[0], exp_payload);
    if (exp_payload != TYPE_ERROR && act_ty != TYPE_ERROR &&
        act_ty != exp_payload) {
        report_type_mismatch(ctx, expr->as.call.args[0]->span, exp_payload,
                             act_ty);
    }
    expr_map_put_ex(ctx->mod, expr, expected, 0, is_ok ? 0 : 1, 7, false);
    return expected;
}

static SemaStruct *lookup_struct_or_self(SemaCtx *ctx, SymId name) {
    if (name == ctx->sym_self_type) {
        const Type *st = sema_get_type(ctx->mod, ctx->cur_self_type);
        if (st != NULL && st->kind == TY_STRUCT) {
            return &ctx->mod->structs[st->def_id];
        }
        return NULL;
    }
    SemaStruct *s = lookup_struct(ctx, name);
    if (s != NULL) {
        return s;
    }
    SemaTypeAlias *ta = lookup_type_alias(ctx, name);
    if (ta != NULL) {
        TypeId rt_id = resolve_type_alias(ctx, ta);
        const Type *rt = sema_get_type(ctx->mod, rt_id);
        if (rt != NULL && rt->kind == TY_STRUCT) {
            return &ctx->mod->structs[rt->def_id];
        }
    }
    return NULL;
}

static SemaEnum *lookup_enum_or_self(SemaCtx *ctx, SymId name) {
    if (name == ctx->sym_self_type) {
        const Type *st = sema_get_type(ctx->mod, ctx->cur_self_type);
        if (st != NULL && st->kind == TY_ENUM) {
            return &ctx->mod->enums[st->def_id];
        }
        return NULL;
    }
    SemaEnum *e = lookup_enum(ctx, name);
    if (e != NULL) {
        return e;
    }
    SemaTypeAlias *ta = lookup_type_alias(ctx, name);
    if (ta != NULL) {
        TypeId rt_id = resolve_type_alias(ctx, ta);
        const Type *rt = sema_get_type(ctx->mod, rt_id);
        if (rt != NULL && rt->kind == TY_ENUM) {
            return &ctx->mod->enums[rt->def_id];
        }
    }
    return NULL;
}

static SemaFn *lookup_named_method(SemaCtx *ctx, SymId type_name,
                                   SymId method_name) {
    if (type_name == SYM_INVALID) {
        return NULL;
    }
    char mname[256];
    (void)snprintf(mname, sizeof(mname), "%s__%s",
                   interner_cstr(ctx->interner, type_name),
                   interner_cstr(ctx->interner, method_name));
    SymId msym = interner_lookup(ctx->interner, mname, strlen(mname));
    if (msym == SYM_INVALID) {
        return NULL;
    }
    return lookup_fn(ctx, msym);
}

static SemaFn *lookup_method_for_type(SemaCtx *ctx, TypeId target_type,
                                      SymId method_name) {
    if (target_type == TYPE_ERROR || method_name == SYM_INVALID) {
        return NULL;
    }
    SemaFn *trait_match = NULL;
    for (size_t i = 0; i < ctx->mod->fn_count; i++) {
        SemaFn *fn = &ctx->mod->fns[i];
        if (fn->self_type == target_type && fn->method_name == method_name) {
            if (!fn->is_trait_method) {
                return fn;
            }
            if (trait_match == NULL) {
                trait_match = fn;
            }
        }
    }
    return trait_match;
}

static SemaFn *lookup_struct_method(SemaCtx *ctx, const SemaStruct *s,
                                    SymId method_name) {
    if (s == NULL) {
        return NULL;
    }
    return lookup_named_method(ctx, s->name, method_name);
}

static TypeId check_indirect_call(SemaCtx *ctx, const AstExpr *expr,
                                  TypeId callee_ty) {
    const Type *ft = sema_get_type(ctx->mod, callee_ty);
    if (ft == NULL || ft->kind != TY_FN_PTR) {
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    if (ft->fn_is_unsafe && ctx->unsafe_depth == 0) {
        diag_error(ctx->diags, "E0304", expr->span,
                   "call to unsafe function pointer requires unsafe block or "
                   "function");
    }
    if (expr->as.call.arg_count != ft->fn_param_count) {
        diag_error(ctx->diags, "E0306", expr->span,
                   "function pointer expects %zu argument(s), found %zu",
                   ft->fn_param_count, expr->as.call.arg_count);
    }
    size_t n_check = expr->as.call.arg_count < ft->fn_param_count
                         ? expr->as.call.arg_count
                         : ft->fn_param_count;
    for (size_t i = 0; i < n_check; i++) {
        TypeId param_ty = ft->fn_params[i];
        TypeId arg_ty = check_expr(ctx, expr->as.call.args[i], param_ty);
        if (param_ty != TYPE_ERROR && arg_ty != TYPE_ERROR &&
            arg_ty != param_ty &&
            !fn_ptr_safe_coercible(ctx->mod, param_ty, arg_ty)) {
            report_type_mismatch(ctx, expr->as.call.args[i]->span, param_ty,
                                 arg_ty);
        }
    }
    for (size_t i = n_check; i < expr->as.call.arg_count; i++) {
        (void)check_expr(ctx, expr->as.call.args[i], TYPE_ERROR);
    }
    expr_map_put(ctx->mod, expr, ft->fn_ret, 0, 18);
    return ft->fn_ret;
}

static TypeId check_call(SemaCtx *ctx, const AstExpr *expr, TypeId expected) {
    const AstExpr *callee = expr->as.call.callee;
    if (callee->kind == AST_EXPR_PATH) {
        if (callee->as.path.type_name == ctx->sym_option &&
            callee->as.path.member == ctx->sym_some) {
            return check_builtin_some(ctx, expr, expected);
        }
        if (callee->as.path.type_name == ctx->sym_result &&
            callee->as.path.member == ctx->sym_ok) {
            return check_builtin_result_ctor(ctx, expr, true, expected);
        }
        if (callee->as.path.type_name == ctx->sym_result &&
            callee->as.path.member == ctx->sym_err) {
            return check_builtin_result_ctor(ctx, expr, false, expected);
        }
        SemaStruct *st = lookup_struct_or_self(ctx, callee->as.path.type_name);
        if (st != NULL) {
            SemaFn *fn = lookup_struct_method(ctx, st, callee->as.path.member);
            if (fn == NULL) {
                diag_error(ctx->diags, "E0303", callee->as.path.member_span,
                           "struct '%s' has no associated function '%s'",
                           interner_cstr(ctx->interner, st->name),
                           interner_cstr(ctx->interner,
                                         callee->as.path.member));
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put(ctx->mod, callee, fn->ret_type, fn->id, 2);
            if (!fn->is_pub && !fn->is_trait_method &&
                ctx->cur_mod_id != fn->owner_mod_id) {
                diag_error(ctx->diags, "E0311", callee->as.path.member_span,
                           "associated function '%s' of struct '%s' is private",
                           interner_cstr(ctx->interner, callee->as.path.member),
                           interner_cstr(ctx->interner, st->name));
            }
            if (fn->is_unsafe && ctx->unsafe_depth == 0) {
                diag_error(ctx->diags, "E0304", expr->span,
                           "call to unsafe function '%s::%s' requires unsafe "
                           "block or function",
                           interner_cstr(ctx->interner, st->name),
                           interner_cstr(ctx->interner, callee->as.path.member));
            }
            if (expr->as.call.arg_count != fn->param_count) {
                diag_error(ctx->diags, "E0306", expr->span,
                           "function '%s::%s' expects %zu argument(s), found "
                           "%zu",
                           interner_cstr(ctx->interner, st->name),
                           interner_cstr(ctx->interner, callee->as.path.member),
                           fn->param_count, expr->as.call.arg_count);
            }
            size_t n_check = expr->as.call.arg_count < fn->param_count
                                 ? expr->as.call.arg_count
                                 : fn->param_count;
            for (size_t i = 0; i < n_check; i++) {
                TypeId param_ty = fn->param_types[i];
                TypeId arg_ty =
                    check_expr(ctx, expr->as.call.args[i], param_ty);
                if (param_ty != TYPE_ERROR && arg_ty != TYPE_ERROR &&
                    arg_ty != param_ty) {
                    report_type_mismatch(ctx, expr->as.call.args[i]->span,
                                         param_ty, arg_ty);
                }
            }
            for (size_t i = n_check; i < expr->as.call.arg_count; i++) {
                (void)check_expr(ctx, expr->as.call.args[i], TYPE_ERROR);
            }
            expr_map_put(ctx->mod, expr, fn->ret_type, fn->id, 2);
            return fn->ret_type;
        }
        SemaEnum *en = lookup_enum_or_self(ctx, callee->as.path.type_name);
        if (en != NULL && find_variant(en, callee->as.path.member) == NULL) {
            SemaFn *fn =
                lookup_named_method(ctx, en->name, callee->as.path.member);
            if (fn != NULL) {
                expr_map_put(ctx->mod, callee, fn->ret_type, fn->id, 2);
                if (!fn->is_pub && !fn->is_trait_method &&
                    ctx->cur_mod_id != fn->owner_mod_id) {
                    diag_error(
                        ctx->diags, "E0311", callee->as.path.member_span,
                        "associated function '%s' of enum '%s' is private",
                        interner_cstr(ctx->interner, callee->as.path.member),
                        interner_cstr(ctx->interner, en->name));
                }
                if (fn->is_unsafe && ctx->unsafe_depth == 0) {
                    diag_error(
                        ctx->diags, "E0304", expr->span,
                        "call to unsafe function '%s::%s' requires unsafe "
                        "block or function",
                        interner_cstr(ctx->interner, en->name),
                        interner_cstr(ctx->interner, callee->as.path.member));
                }
                if (expr->as.call.arg_count != fn->param_count) {
                    diag_error(
                        ctx->diags, "E0306", expr->span,
                        "function '%s::%s' expects %zu argument(s), found "
                        "%zu",
                        interner_cstr(ctx->interner, en->name),
                        interner_cstr(ctx->interner, callee->as.path.member),
                        fn->param_count, expr->as.call.arg_count);
                }
                size_t n_check = expr->as.call.arg_count < fn->param_count
                                     ? expr->as.call.arg_count
                                     : fn->param_count;
                for (size_t i = 0; i < n_check; i++) {
                    TypeId param_ty = fn->param_types[i];
                    TypeId arg_ty =
                        check_expr(ctx, expr->as.call.args[i], param_ty);
                    if (param_ty != TYPE_ERROR && arg_ty != TYPE_ERROR &&
                        arg_ty != param_ty) {
                        report_type_mismatch(ctx, expr->as.call.args[i]->span,
                                             param_ty, arg_ty);
                    }
                }
                for (size_t i = n_check; i < expr->as.call.arg_count; i++) {
                    (void)check_expr(ctx, expr->as.call.args[i], TYPE_ERROR);
                }
                expr_map_put(ctx->mod, expr, fn->ret_type, fn->id, 2);
                return fn->ret_type;
            }
        }
        return check_enum_variant_call(ctx, expr);
    }
    if (callee->kind == AST_EXPR_FIELD) {
        const AstExpr *base = callee->as.field.base;
        SymId mname = callee->as.field.field;
        TypeId base_ty = check_expr(ctx, base, TYPE_ERROR);
        if (base_ty == TYPE_ERROR) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        const Type *bt = sema_get_type(ctx->mod, base_ty);
        if (bt == NULL) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }

        /* Built-in `Option<T>::take(&mut self) -> Option<T>` */
        if (mname == ctx->sym_take) {
            bool base_is_ref_mut =
                (bt->kind == TY_REF && bt->ref_is_mut &&
                 sema_get_type(ctx->mod, bt->ref_inner) != NULL &&
                 sema_get_type(ctx->mod, bt->ref_inner)->kind == TY_OPTION);
            bool base_is_opt = (bt->kind == TY_OPTION);
            if (base_is_opt || base_is_ref_mut) {
                if (expr->as.call.arg_count != 0) {
                    diag_error(ctx->diags, "E0306", expr->span,
                               "Option::take() expects 0 arguments, found %zu",
                               expr->as.call.arg_count);
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                if (base_is_opt && !expr_is_mutable_place(ctx, base)) {
                    diag_error(ctx->diags, "E0305", base->span,
                               "cannot call take() on immutable Option value");
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                TypeId opt_ty = base_is_ref_mut ? bt->ref_inner : base_ty;
                (void)intern_ref_type(ctx->mod, true, opt_ty);
                expr_map_put_ex(ctx->mod, expr, opt_ty, 0, 0, 8,
                                base_is_ref_mut);
                return opt_ty;
            }
        }

        /* Built-in raw pointer methods:
         *   .add(n), .sub(n), .as_slice(len), .as_mut_slice(len),
         *   .read(), .write(val), .drop_in_place() */
        if (bt->kind == TY_PTR &&
            (mname == ctx->sym_add || mname == ctx->sym_sub ||
             mname == ctx->sym_as_slice || mname == ctx->sym_as_mut_slice ||
             mname == ctx->sym_read || mname == ctx->sym_write ||
             mname == ctx->sym_drop_in_place)) {
            if (ctx->unsafe_depth == 0) {
                diag_error(ctx->diags, "E0304", expr->span,
                           "raw pointer operation '%s' requires unsafe block "
                           "or function",
                           interner_cstr(ctx->interner, mname));
            }
            if (mname == ctx->sym_read || mname == ctx->sym_drop_in_place) {
                if (expr->as.call.arg_count != 0) {
                    diag_error(ctx->diags, "E0306", expr->span,
                               "pointer method '%s' expects 0 arguments, "
                               "found %zu",
                               interner_cstr(ctx->interner, mname),
                               expr->as.call.arg_count);
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                if (mname == ctx->sym_drop_in_place && !bt->ptr_is_mut) {
                    diag_error(ctx->diags, "E0305", base->span,
                               "cannot call drop_in_place() on '*const' "
                               "pointer");
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                uint32_t op_code = (mname == ctx->sym_read) ? 4 : 6;
                TypeId ret_ty =
                    (mname == ctx->sym_read) ? bt->ptr_pointee : TYPE_UNIT;
                expr_map_put_ex(ctx->mod, expr, ret_ty, 0, op_code, 16, false);
                return ret_ty;
            }
            if (mname == ctx->sym_write) {
                if (!bt->ptr_is_mut) {
                    diag_error(ctx->diags, "E0305", base->span,
                               "cannot call write() on '*const' pointer");
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                if (expr->as.call.arg_count != 1) {
                    diag_error(ctx->diags, "E0306", expr->span,
                               "pointer method 'write' expects 1 argument, "
                               "found %zu",
                               expr->as.call.arg_count);
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                TypeId val_ty =
                    check_expr(ctx, expr->as.call.args[0], bt->ptr_pointee);
                if (val_ty != TYPE_ERROR && val_ty != bt->ptr_pointee) {
                    report_type_mismatch(ctx, expr->as.call.args[0]->span,
                                         bt->ptr_pointee, val_ty);
                }
                expr_map_put_ex(ctx->mod, expr, TYPE_UNIT, 0, 5, 16, false);
                return TYPE_UNIT;
            }
            if (expr->as.call.arg_count != 1) {
                diag_error(ctx->diags, "E0306", expr->span,
                           "pointer method '%s' expects 1 argument, found %zu",
                           interner_cstr(ctx->interner, mname),
                           expr->as.call.arg_count);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            TypeId arg_ty =
                check_expr(ctx, expr->as.call.args[0], TYPE_USIZE);
            if (arg_ty != TYPE_ERROR && arg_ty != TYPE_USIZE) {
                report_type_mismatch(ctx, expr->as.call.args[0]->span,
                                     TYPE_USIZE, arg_ty);
            }
            uint32_t op_code = 0;
            TypeId ret_ty = base_ty;
            if (mname == ctx->sym_add) {
                op_code = 0;
                ret_ty = base_ty;
            } else if (mname == ctx->sym_sub) {
                op_code = 1;
                ret_ty = base_ty;
            } else if (mname == ctx->sym_as_slice) {
                op_code = 2;
                TypeId sty = intern_slice_type(ctx->mod, bt->ptr_pointee);
                ret_ty = intern_ref_type(ctx->mod, false, sty);
            } else {
                if (!bt->ptr_is_mut) {
                    diag_error(ctx->diags, "E0305", base->span,
                               "cannot call as_mut_slice() on '*const' pointer");
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                op_code = 3;
                TypeId sty = intern_slice_type(ctx->mod, bt->ptr_pointee);
                ret_ty = intern_ref_type(ctx->mod, true, sty);
            }
            expr_map_put_ex(ctx->mod, expr, ret_ty, 0, op_code, 16, false);
            return ret_ty;
        }

        /* Built-in slice & array methods: .len(), .is_empty(), .as_ptr(), .as_mut_ptr() */
        if (mname == ctx->sym_len || mname == ctx->sym_is_empty ||
            mname == ctx->sym_as_ptr || mname == ctx->sym_as_mut_ptr) {
            bool is_slice = false;
            bool is_arr = false;
            bool is_mut = false;
            TypeId elem_ty = TYPE_ERROR;
            if (bt->kind == TY_ARRAY) {
                is_arr = true;
                elem_ty = bt->array_elem;
                is_mut = expr_is_mutable_place(ctx, base);
            } else if (bt->kind == TY_REF) {
                const Type *rin = sema_get_type(ctx->mod, bt->ref_inner);
                if (rin != NULL && rin->kind == TY_SLICE) {
                    is_slice = true;
                    elem_ty = rin->slice_elem;
                    is_mut = bt->ref_is_mut;
                } else if (rin != NULL && rin->kind == TY_ARRAY) {
                    is_arr = true;
                    elem_ty = rin->array_elem;
                    is_mut = bt->ref_is_mut;
                }
            }
            if (is_slice || is_arr) {
                if (expr->as.call.arg_count != 0) {
                    diag_error(ctx->diags, "E0306", expr->span,
                               "method '%s' expects 0 arguments, found %zu",
                               interner_cstr(ctx->interner, mname),
                               expr->as.call.arg_count);
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                uint32_t op_code = 0;
                TypeId ret_ty = TYPE_USIZE;
                if (mname == ctx->sym_len) {
                    op_code = 0;
                    ret_ty = TYPE_USIZE;
                } else if (mname == ctx->sym_as_ptr) {
                    op_code = 1;
                    ret_ty = intern_ptr_type(ctx->mod, false, elem_ty);
                } else if (mname == ctx->sym_as_mut_ptr) {
                    if (!is_mut) {
                        diag_error(ctx->diags, "E0305", base->span,
                                   "cannot call as_mut_ptr() on immutable "
                                   "slice or array");
                        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                        return TYPE_ERROR;
                    }
                    op_code = 2;
                    ret_ty = intern_ptr_type(ctx->mod, true, elem_ty);
                } else {
                    op_code = 3;
                    ret_ty = TYPE_BOOL;
                }
                expr_map_put_ex(ctx->mod, expr, ret_ty, is_slice ? 1 : 0,
                                op_code, 15, bt->kind == TY_REF);
                return ret_ty;
            }
        }

        /* Dynamic dispatch method call on `&dyn Trait` / `&mut dyn Trait` */
        if (bt->kind == TY_REF) {
            const Type *rin = sema_get_type(ctx->mod, bt->ref_inner);
            if (rin != NULL && rin->kind == TY_DYN) {
                const SemaTrait *tr = sema_get_trait(ctx->mod, rin->def_id);
                if (tr == NULL) {
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                size_t tm_idx = tr->method_count;
                for (size_t i = 0; i < tr->method_count; i++) {
                    if (tr->methods[i].name == mname) {
                        tm_idx = i;
                        break;
                    }
                }
                if (tm_idx == tr->method_count) {
                    diag_error(ctx->diags, "E0308", callee->as.field.field_span,
                               "trait '%s' has no method '%s'",
                               interner_cstr(ctx->interner, tr->name),
                               interner_cstr(ctx->interner, mname));
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                const SemaTraitMethod *tm = &tr->methods[tm_idx];
                if (!tm->has_self_ref || tm->param_count == 0) {
                    diag_error(ctx->diags, "E0304", callee->as.field.field_span,
                               "trait method '%s' is not object-safe (requires "
                               "&Self or &mut Self receiver)",
                               interner_cstr(ctx->interner, mname));
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                if (tm->self_is_mut && !bt->ref_is_mut) {
                    diag_error(ctx->diags, "E0305", expr->span,
                               "cannot call mutable trait method '%s' through "
                               "shared '&dyn %s' reference",
                               interner_cstr(ctx->interner, mname),
                               interner_cstr(ctx->interner, tr->name));
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                size_t expected_args = tm->param_count - 1;
                if (expr->as.call.arg_count != expected_args) {
                    diag_error(ctx->diags, "E0306", expr->span,
                               "trait method '%s' expects %zu argument(s), "
                               "found %zu",
                               interner_cstr(ctx->interner, mname),
                               expected_args, expr->as.call.arg_count);
                }
                size_t n_check = expr->as.call.arg_count < expected_args
                                     ? expr->as.call.arg_count
                                     : expected_args;
                for (size_t i = 0; i < n_check; i++) {
                    TypeId param_ty = tm->param_types[i + 1];
                    TypeId arg_ty =
                        check_expr(ctx, expr->as.call.args[i], param_ty);
                    if (param_ty != TYPE_ERROR && arg_ty != TYPE_ERROR &&
                        arg_ty != param_ty) {
                        report_type_mismatch(ctx, expr->as.call.args[i]->span,
                                             param_ty, arg_ty);
                    }
                }
                for (size_t i = n_check; i < expr->as.call.arg_count; i++) {
                    (void)check_expr(ctx, expr->as.call.args[i], TYPE_ERROR);
                }
                expr_map_put_ex(ctx->mod, expr, tm->ret_type, tr->id,
                                (uint32_t)tm_idx, 11, false);
                return tm->ret_type;
            }
        }

        /* Instance method call on any type with an inherent or trait `impl`:
         * first match exact receiver type `base_ty` (e.g. `s.byte_len()` on
         * `impl Len for &str`, `x.hash()` on `impl Hash for i32`, `o.unwrap()`
         * on `impl Option<i32>`), then fall back to auto-deref `bt->ref_inner`
         * (e.g. `(&x).hash()`, `(&s).byte_len()`, `r.method()`). */
        TypeId owner_ty = base_ty;
        SemaFn *fn = lookup_method_for_type(ctx, base_ty, mname);
        if (fn == NULL && bt->kind == TY_REF) {
            fn = lookup_method_for_type(ctx, bt->ref_inner, mname);
            if (fn != NULL) {
                owner_ty = bt->ref_inner;
            }
        }

        const Type *st_ty = bt;
        if (bt->kind == TY_REF) {
            st_ty = sema_get_type(ctx->mod, bt->ref_inner);
        }
        const SemaStruct *owner_struct = NULL;
        if (st_ty != NULL && st_ty->kind == TY_STRUCT) {
            owner_struct = sema_get_struct(ctx->mod, st_ty->def_id);
        }
        if (fn == NULL && owner_struct != NULL) {
            /* Fall back to calling a function-pointer struct field: `s.cb(args...)` */
            for (size_t fi = 0; fi < owner_struct->field_count; fi++) {
                if (owner_struct->fields[fi].name == mname) {
                    const Type *fty =
                        sema_get_type(ctx->mod, owner_struct->fields[fi].type);
                    if (fty != NULL && fty->kind == TY_FN_PTR) {
                        TypeId cty = check_expr(ctx, callee, TYPE_ERROR);
                        return check_indirect_call(ctx, expr, cty);
                    }
                    break;
                }
            }
        }
        if (fn == NULL || fn->param_count == 0) {
            if (st_ty != NULL &&
                (st_ty->kind == TY_STRUCT || st_ty->kind == TY_ENUM)) {
                SymId owner_type_name = SYM_INVALID;
                const char *owner_kind_str = "struct";
                if (st_ty->kind == TY_STRUCT) {
                    owner_type_name =
                        owner_struct != NULL ? owner_struct->name : SYM_INVALID;
                } else {
                    const SemaEnum *e = sema_get_enum(ctx->mod, st_ty->def_id);
                    owner_type_name = e != NULL ? e->name : SYM_INVALID;
                    owner_kind_str = "enum";
                }
                diag_error(ctx->diags, "E0308", callee->as.field.field_span,
                           "%s '%s' has no method '%s'", owner_kind_str,
                           interner_cstr(ctx->interner, owner_type_name),
                           interner_cstr(ctx->interner, mname));
            } else {
                char tbuf[64];
                sema_type_name(ctx->mod, base_ty, tbuf, sizeof(tbuf));
                diag_error(ctx->diags, "E0308", callee->as.field.field_span,
                           "no method '%s' found for type '%s'",
                           interner_cstr(ctx->interner, mname), tbuf);
            }
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }

        /* Determine receiver adaptation (self_mode: 0=direct, 1=&base,
         * 2=&mut base, 3=&(*base)) */
        if (!fn->is_pub && !fn->is_trait_method &&
            ctx->cur_mod_id != fn->owner_mod_id) {
            char tbuf[64];
            sema_type_name(ctx->mod, owner_ty, tbuf, sizeof(tbuf));
            diag_error(ctx->diags, "E0311", callee->as.field.field_span,
                       "method '%s' of type '%s' is private",
                       interner_cstr(ctx->interner, mname), tbuf);
        }
        if (fn->is_unsafe && ctx->unsafe_depth == 0) {
            diag_error(ctx->diags, "E0304", expr->span,
                       "call to unsafe method '%s' requires unsafe block or "
                       "function",
                       interner_cstr(ctx->interner, mname));
        }
        TypeId self_param_ty = fn->param_types[0];
        const Type *spt = sema_get_type(ctx->mod, self_param_ty);
        uint32_t self_mode = 0;
        if (base_ty == self_param_ty) {
            self_mode = 0;
        } else if (spt != NULL && spt->kind == TY_REF &&
                   spt->ref_inner == base_ty) {
            if (spt->ref_is_mut) {
                if (!expr_is_mutable_place(ctx, base)) {
                    diag_error(ctx->diags, "E0305", base->span,
                               "cannot borrow immutable value as mutable for "
                               "method '%s'",
                               interner_cstr(ctx->interner, mname));
                }
                self_mode = 2;
            } else {
                self_mode = 1;
            }
        } else if (bt->kind == TY_REF && bt->ref_is_mut && spt != NULL &&
                   spt->kind == TY_REF && !spt->ref_is_mut &&
                   bt->ref_inner == spt->ref_inner) {
            self_mode = 3;
        } else {
            report_type_mismatch(ctx, base->span, self_param_ty, base_ty);
        }

        size_t expected_args = fn->param_count - 1;
        if (expr->as.call.arg_count != expected_args) {
            diag_error(ctx->diags, "E0306", expr->span,
                       "method '%s' expects %zu argument(s), found %zu",
                       interner_cstr(ctx->interner, mname), expected_args,
                       expr->as.call.arg_count);
        }
        size_t n_check = expr->as.call.arg_count < expected_args
                             ? expr->as.call.arg_count
                             : expected_args;
        for (size_t i = 0; i < n_check; i++) {
            TypeId param_ty = fn->param_types[i + 1];
            TypeId arg_ty = check_expr(ctx, expr->as.call.args[i], param_ty);
            if (param_ty != TYPE_ERROR && arg_ty != TYPE_ERROR &&
                arg_ty != param_ty) {
                report_type_mismatch(ctx, expr->as.call.args[i]->span, param_ty,
                                     arg_ty);
            }
        }
        for (size_t i = n_check; i < expr->as.call.arg_count; i++) {
            (void)check_expr(ctx, expr->as.call.args[i], TYPE_ERROR);
        }
        expr_map_put_ex(ctx->mod, expr, fn->ret_type, fn->id, self_mode, 9,
                        false);
        return fn->ret_type;
    }
    if (callee->kind != AST_EXPR_IDENT) {
        TypeId callee_ty = check_expr(ctx, callee, TYPE_ERROR);
        const Type *ct = sema_get_type(ctx->mod, callee_ty);
        if (ct != NULL && ct->kind == TY_FN_PTR) {
            return check_indirect_call(ctx, expr, callee_ty);
        }
        if (callee_ty != TYPE_ERROR) {
            diag_error(ctx->diags, "E0306", callee->span,
                       "callee expression is not a function");
        }
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }

    SymId callee_name = callee->as.ident;
    const ScopeBinding *local_b = scope_lookup(ctx->cur_scope, callee_name);
    if (local_b != NULL) {
        const Type *lt = sema_get_type(ctx->mod, local_b->type);
        if (lt != NULL && lt->kind == TY_FN_PTR) {
            TypeId callee_ty = check_expr(ctx, callee, TYPE_ERROR);
            return check_indirect_call(ctx, expr, callee_ty);
        }
        diag_error(ctx->diags, "E0306", callee->span,
                   "cannot call non-function variable '%s'",
                   interner_cstr(ctx->interner, callee_name));
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    const SemaConst *const_b = lookup_const(ctx, callee_name);
    if (const_b != NULL) {
        const Type *ct = sema_get_type(ctx->mod, const_b->type);
        if (ct != NULL && ct->kind == TY_FN_PTR) {
            TypeId callee_ty = check_expr(ctx, callee, TYPE_ERROR);
            return check_indirect_call(ctx, expr, callee_ty);
        }
        diag_error(ctx->diags, "E0306", callee->span,
                   "cannot call non-function variable '%s'",
                   interner_cstr(ctx->interner, callee_name));
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    if (callee_name == ctx->sym_some) {
        return check_builtin_some(ctx, expr, expected);
    }
    if (callee_name == ctx->sym_ok) {
        return check_builtin_result_ctor(ctx, expr, true, expected);
    }
    if (callee_name == ctx->sym_err) {
        return check_builtin_result_ctor(ctx, expr, false, expected);
    }

    SemaFn *fn = lookup_fn(ctx, callee_name);
    if (fn == NULL) {
        diag_error(ctx->diags, "E0303", callee->span, "undefined function '%s'",
                   interner_cstr(ctx->interner, callee_name));
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }

    expr_map_put(ctx->mod, callee, fn->ret_type, fn->id, 2);

    if (fn->is_extern && ctx->unsafe_depth == 0) {
        diag_error(ctx->diags, "E0304", expr->span,
                   "call to extern \"C\" function '%s' requires unsafe block "
                   "or function",
                   interner_cstr(ctx->interner, callee_name));
    } else if (fn->is_unsafe && ctx->unsafe_depth == 0) {
        diag_error(ctx->diags, "E0304", expr->span,
                   "call to unsafe function '%s' requires unsafe block or "
                   "function",
                   interner_cstr(ctx->interner, callee_name));
    }

    if (expr->as.call.arg_count != fn->param_count) {
        diag_error(ctx->diags, "E0306", expr->span,
                   "function '%s' expects %zu argument(s), found %zu",
                   interner_cstr(ctx->interner, callee_name), fn->param_count,
                   expr->as.call.arg_count);
    }

    size_t n_check = expr->as.call.arg_count < fn->param_count
                         ? expr->as.call.arg_count
                         : fn->param_count;
    for (size_t i = 0; i < n_check; i++) {
        TypeId param_ty = fn->param_types[i];
        TypeId arg_ty = check_expr(ctx, expr->as.call.args[i], param_ty);
        if (param_ty != TYPE_ERROR && arg_ty != TYPE_ERROR &&
            arg_ty != param_ty) {
            report_type_mismatch(ctx, expr->as.call.args[i]->span, param_ty,
                                 arg_ty);
        }
    }
    for (size_t i = n_check; i < expr->as.call.arg_count; i++) {
        (void)check_expr(ctx, expr->as.call.args[i], TYPE_ERROR);
    }

    expr_map_put(ctx->mod, expr, fn->ret_type, fn->id, 2);
    return fn->ret_type;
}

static bool enum_is_unit_only(const SemaEnum *e) {
    for (size_t i = 0; i < e->variant_count; i++) {
        if (e->variants[i].payload_count > 0) {
            return false;
        }
    }
    return true;
}

static bool is_none_syntax(const SemaCtx *ctx, const AstExpr *expr) {
    if (expr == NULL) {
        return false;
    }
    if (expr->kind == AST_EXPR_IDENT && expr->as.ident == ctx->sym_none &&
        scope_lookup(ctx->cur_scope, expr->as.ident) == NULL) {
        return true;
    }
    if (expr->kind == AST_EXPR_PATH &&
        expr->as.path.type_name == ctx->sym_option &&
        expr->as.path.member == ctx->sym_none) {
        return true;
    }
    return false;
}

static bool type_supports_eq(const SemaModule *mod, TypeId ty) {
    const Type *t = sema_get_type(mod, ty);
    if (t == NULL) {
        return false;
    }
    switch (t->kind) {
    case TY_UNIT:
    case TY_BOOL:
    case TY_I8:
    case TY_I16:
    case TY_I32:
    case TY_U8:
    case TY_U16:
    case TY_USIZE:
    case TY_ISIZE:
    case TY_U32:
    case TY_U64:
    case TY_I64:
    case TY_F32:
    case TY_F64:
    case TY_PTR:
    case TY_FN_PTR:
    case TY_OPTION:
        return true;
    case TY_ENUM: {
        const SemaEnum *e = sema_get_enum(mod, t->def_id);
        return e != NULL && enum_is_unit_only(e);
    }
    default:
        return false;
    }
}

static TypeId check_expr_inner(SemaCtx *ctx, const AstExpr *expr,
                               TypeId expected) {
    if (expr == NULL) {
        return TYPE_ERROR;
    }

    switch (expr->kind) {
    case AST_EXPR_INT_LIT: {
        TypeId target = is_int_type(expected) ? expected : TYPE_I32;
        TypeId ty = target;
        if (!int_val_fits_type(expr->as.int_val, target)) {
            char tbuf[32];
            sema_type_name(ctx->mod, target, tbuf, sizeof(tbuf));
            diag_error(ctx->diags, "E0304", expr->span,
                       "integer literal out of range for '%s'", tbuf);
            ty = TYPE_ERROR;
        }
        expr_map_put(ctx->mod, expr, ty, 0, 0);
        return ty;
    }
    case AST_EXPR_FLOAT_LIT: {
        TypeId ty = (expected == TYPE_F32) ? TYPE_F32 : TYPE_F64;
        expr_map_put(ctx->mod, expr, ty, 0, 0);
        return ty;
    }
    case AST_EXPR_CHAR_LIT: {
        TypeId target = is_int_type(expected) ? expected : TYPE_U32;
        TypeId ty = target;
        if (!int_val_fits_type(expr->as.int_val, target)) {
            char tbuf[32];
            sema_type_name(ctx->mod, target, tbuf, sizeof(tbuf));
            diag_error(ctx->diags, "E0304", expr->span,
                       "character literal out of range for '%s'", tbuf);
            ty = TYPE_ERROR;
        }
        expr_map_put(ctx->mod, expr, ty, 0, 0);
        return ty;
    }
    case AST_EXPR_BYTE_LIT:
        expr_map_put(ctx->mod, expr, TYPE_U8, 0, 0);
        return TYPE_U8;
    case AST_EXPR_BOOL_LIT:
        expr_map_put(ctx->mod, expr, TYPE_BOOL, 0, 0);
        return TYPE_BOOL;
    case AST_EXPR_STR_LIT: {
        TypeId sty =
            (expected == TYPE_PTR_CONST_U8) ? TYPE_PTR_CONST_U8 : TYPE_STR_REF;
        expr_map_put(ctx->mod, expr, sty, 0, 0);
        return sty;
    }
    case AST_EXPR_UNIT_LIT:
        expr_map_put(ctx->mod, expr, TYPE_UNIT, 0, 0);
        return TYPE_UNIT;
    case AST_EXPR_IDENT: {
        const ScopeBinding *b = scope_lookup(ctx->cur_scope, expr->as.ident);
        if (b == NULL && expr->as.ident == ctx->sym_none) {
            const Type *et = sema_get_type(ctx->mod, expected);
            if (et == NULL || et->kind != TY_OPTION) {
                diag_error(ctx->diags, "E0304", expr->span,
                           "cannot infer Option type for 'None'; add a type "
                           "annotation");
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put_ex(ctx->mod, expr, expected, 0, 0, 6, false);
            return expected;
        }
        if (b == NULL) {
            SemaConst *c = lookup_const(ctx, expr->as.ident);
            if (c != NULL) {
                if (c->is_static && c->is_mut && ctx->unsafe_depth == 0) {
                    diag_error(ctx->diags, "E0304", expr->span,
                               "use of mutable static '%s' requires unsafe "
                               "block or function",
                               interner_cstr(ctx->interner, expr->as.ident));
                }
                expr_map_put(ctx->mod, expr, c->type, c->id,
                             c->is_static ? 13 : 12);
                return c->type;
            }
            SemaFn *fn = lookup_fn(ctx, expr->as.ident);
            if (fn != NULL) {
                if (!fn->is_pub && !fn->is_extern &&
                    ctx->cur_mod_id != fn->owner_mod_id) {
                    diag_error(ctx->diags, "E0311", expr->span,
                               "function '%s' is private",
                               interner_cstr(ctx->interner, expr->as.ident));
                }
                bool fn_unsafe = fn->is_unsafe || fn->is_extern;
                TypeId fty = intern_fn_ptr_type(
                    ctx->mod, fn_unsafe, fn->param_types, fn->param_count,
                    fn->ret_type);
                if (expected != TYPE_ERROR &&
                    fn_ptr_safe_coercible(ctx->mod, expected, fty)) {
                    fty = expected;
                }
                expr_map_put(ctx->mod, expr, fty, fn->id, 17);
                return fty;
            }
            diag_error(ctx->diags, "E0303", expr->span,
                       "undefined variable '%s'",
                       interner_cstr(ctx->interner, expr->as.ident));
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        expr_map_put(ctx->mod, expr, b->type, b->var_id, 1);
        return b->type;
    }
    case AST_EXPR_PATH: {
        if (expr->as.path.type_name == ctx->sym_option &&
            expr->as.path.member == ctx->sym_none) {
            const Type *et = sema_get_type(ctx->mod, expected);
            if (et == NULL || et->kind != TY_OPTION) {
                diag_error(ctx->diags, "E0304", expr->span,
                           "cannot infer Option type for 'Option::None'; add "
                           "a type annotation");
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put_ex(ctx->mod, expr, expected, 0, 0, 6, false);
            return expected;
        }
        SemaStruct *st_path = lookup_struct_or_self(ctx, expr->as.path.type_name);
        if (st_path != NULL) {
            SemaFn *fn =
                lookup_named_method(ctx, st_path->name, expr->as.path.member);
            if (fn != NULL) {
                if (!fn->is_pub && !fn->is_trait_method &&
                    ctx->cur_mod_id != fn->owner_mod_id) {
                    diag_error(
                        ctx->diags, "E0311", expr->as.path.member_span,
                        "associated function '%s' of struct '%s' is private",
                        interner_cstr(ctx->interner, expr->as.path.member),
                        interner_cstr(ctx->interner, st_path->name));
                }
                TypeId fty = intern_fn_ptr_type(
                    ctx->mod, fn->is_unsafe, fn->param_types, fn->param_count,
                    fn->ret_type);
                if (expected != TYPE_ERROR &&
                    fn_ptr_safe_coercible(ctx->mod, expected, fty)) {
                    fty = expected;
                }
                expr_map_put(ctx->mod, expr, fty, fn->id, 17);
                return fty;
            }
        }
        SemaEnum *e = lookup_enum_or_self(ctx, expr->as.path.type_name);
        if (e != NULL && find_variant(e, expr->as.path.member) == NULL) {
            SemaFn *fn =
                lookup_named_method(ctx, e->name, expr->as.path.member);
            if (fn != NULL) {
                if (!fn->is_pub && !fn->is_trait_method &&
                    ctx->cur_mod_id != fn->owner_mod_id) {
                    diag_error(
                        ctx->diags, "E0311", expr->as.path.member_span,
                        "associated function '%s' of enum '%s' is private",
                        interner_cstr(ctx->interner, expr->as.path.member),
                        interner_cstr(ctx->interner, e->name));
                }
                TypeId fty = intern_fn_ptr_type(
                    ctx->mod, fn->is_unsafe, fn->param_types, fn->param_count,
                    fn->ret_type);
                if (expected != TYPE_ERROR &&
                    fn_ptr_safe_coercible(ctx->mod, expected, fty)) {
                    fty = expected;
                }
                expr_map_put(ctx->mod, expr, fty, fn->id, 17);
                return fty;
            }
        }
        if (e == NULL) {
            diag_error(ctx->diags, "E0303", expr->as.path.type_span,
                       "undefined enum '%s'",
                       interner_cstr(ctx->interner, expr->as.path.type_name));
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        const SemaVariant *v = find_variant(e, expr->as.path.member);
        if (v == NULL) {
            diag_error(ctx->diags, "E0308", expr->as.path.member_span,
                       "enum '%s' has no variant '%s'",
                       interner_cstr(ctx->interner, e->name),
                       interner_cstr(ctx->interner, expr->as.path.member));
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        if (v->payload_count != 0) {
            diag_error(ctx->diags, "E0306", expr->span,
                       "enum variant '%s::%s' expects %zu argument(s)",
                       interner_cstr(ctx->interner, e->name),
                       interner_cstr(ctx->interner, v->name), v->payload_count);
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        expr_map_put_ex(ctx->mod, expr, e->type_id, e->id, v->tag, 4, false);
        return e->type_id;
    }
    case AST_EXPR_STRUCT_LIT: {
        if (expr->as.struct_lit.type_call != NULL ||
            expr->as.struct_lit.type_name == SYM_INVALID) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        SemaStruct *s = lookup_struct_or_self(ctx, expr->as.struct_lit.type_name);
        if (s == NULL) {
            diag_error(
                ctx->diags, "E0302", expr->as.struct_lit.type_span,
                "unknown struct '%s'",
                interner_cstr(ctx->interner, expr->as.struct_lit.type_name));
            for (size_t i = 0; i < expr->as.struct_lit.field_count; i++) {
                (void)check_expr(ctx, expr->as.struct_lit.fields[i].value,
                                 TYPE_ERROR);
            }
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }

        bool *seen = NULL;
        if (s->field_count > 0) {
            seen = ARENA_NEW_ARRAY(ctx->arena, bool, s->field_count);
        }

        for (size_t i = 0; i < expr->as.struct_lit.field_count; i++) {
            const AstFieldInit *fi = &expr->as.struct_lit.fields[i];
            const SemaField *sf = NULL;
            for (size_t j = 0; j < s->field_count; j++) {
                if (s->fields[j].name == fi->name) {
                    sf = &s->fields[j];
                    break;
                }
            }
            if (sf == NULL) {
                diag_error(ctx->diags, "E0308", fi->name_span,
                           "struct '%s' has no field '%s'",
                           interner_cstr(ctx->interner, s->name),
                           interner_cstr(ctx->interner, fi->name));
                (void)check_expr(ctx, fi->value, TYPE_ERROR);
                continue;
            }
            if (!sf->is_pub && ctx->cur_mod_id != s->owner_mod_id) {
                diag_error(ctx->diags, "E0311", fi->name_span,
                           "field '%s' of struct '%s' is private",
                           interner_cstr(ctx->interner, fi->name),
                           interner_cstr(ctx->interner, s->name));
            }
            if (seen[sf->index]) {
                diag_error(ctx->diags, "E0301", fi->name_span,
                           "duplicate field '%s' in initializer of '%s'",
                           interner_cstr(ctx->interner, fi->name),
                           interner_cstr(ctx->interner, s->name));
            }
            seen[sf->index] = true;
            TypeId vty = check_expr(ctx, fi->value, sf->type);
            if (sf->type != TYPE_ERROR && vty != TYPE_ERROR &&
                vty != sf->type) {
                report_type_mismatch(ctx, fi->value->span, sf->type, vty);
            }
        }

        for (size_t j = 0; j < s->field_count; j++) {
            if (!seen[j]) {
                if (!s->fields[j].is_pub &&
                    ctx->cur_mod_id != s->owner_mod_id) {
                    diag_error(ctx->diags, "E0311", expr->span,
                               "cannot construct struct '%s' with private "
                               "field '%s'",
                               interner_cstr(ctx->interner, s->name),
                               interner_cstr(ctx->interner, s->fields[j].name));
                } else {
                    diag_error(ctx->diags, "E0308", expr->span,
                               "missing field '%s' in initializer of struct '%s'",
                               interner_cstr(ctx->interner, s->fields[j].name),
                               interner_cstr(ctx->interner, s->name));
                }
            }
        }

        expr_map_put_ex(ctx->mod, expr, s->type_id, s->id, 0, 5, false);
        return s->type_id;
    }
    case AST_EXPR_FIELD: {
        TypeId base_ty = check_expr(ctx, expr->as.field.base, TYPE_ERROR);
        if (base_ty == TYPE_ERROR) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        const Type *bt = sema_get_type(ctx->mod, base_ty);
        bool auto_deref = false;
        if (bt != NULL && bt->kind == TY_REF) {
            bt = sema_get_type(ctx->mod, bt->ref_inner);
            auto_deref = true;
        }
        if (bt == NULL || bt->kind != TY_STRUCT) {
            char tbuf[64];
            sema_type_name(ctx->mod, base_ty, tbuf, sizeof(tbuf));
            diag_error(ctx->diags, "E0308", expr->as.field.field_span,
                       "cannot access field '%s' on non-struct type '%s'",
                       interner_cstr(ctx->interner, expr->as.field.field),
                       tbuf);
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        const SemaStruct *s = sema_get_struct(ctx->mod, bt->def_id);
        for (size_t i = 0; i < s->field_count; i++) {
            if (s->fields[i].name == expr->as.field.field) {
                if (!s->fields[i].is_pub &&
                    ctx->cur_mod_id != s->owner_mod_id) {
                    diag_error(ctx->diags, "E0311", expr->as.field.field_span,
                               "field '%s' of struct '%s' is private",
                               interner_cstr(ctx->interner, s->fields[i].name),
                               interner_cstr(ctx->interner, s->name));
                }
                expr_map_put_ex(ctx->mod, expr, s->fields[i].type, s->id,
                                s->fields[i].index, 3, auto_deref);
                return s->fields[i].type;
            }
        }
        diag_error(ctx->diags, "E0308", expr->as.field.field_span,
                   "struct '%s' has no field '%s'",
                   interner_cstr(ctx->interner, s->name),
                   interner_cstr(ctx->interner, expr->as.field.field));
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    case AST_EXPR_UNARY: {
        switch (expr->as.unary.op) {
        case AST_UN_NEG: {
            TypeId hint =
                (is_signed_int_type(expected) || is_float_type(expected))
                    ? expected
                    : TYPE_ERROR;
            if (expr->as.unary.operand->kind == AST_EXPR_INT_LIT) {
                TypeId ihint =
                    is_signed_int_type(expected) ? expected : TYPE_I32;
                if (ihint == TYPE_I8 &&
                    expr->as.unary.operand->as.int_val == 128ULL) {
                    expr_map_put(ctx->mod, expr->as.unary.operand, TYPE_I8, 0,
                                 0);
                    expr_map_put(ctx->mod, expr, TYPE_I8, 0, 0);
                    return TYPE_I8;
                }
                if (ihint == TYPE_I16 &&
                    expr->as.unary.operand->as.int_val == 32768ULL) {
                    expr_map_put(ctx->mod, expr->as.unary.operand, TYPE_I16, 0,
                                 0);
                    expr_map_put(ctx->mod, expr, TYPE_I16, 0, 0);
                    return TYPE_I16;
                }
                if (ihint == TYPE_I32 &&
                    expr->as.unary.operand->as.int_val == 2147483648ULL) {
                    expr_map_put(ctx->mod, expr->as.unary.operand, TYPE_I32, 0,
                                 0);
                    expr_map_put(ctx->mod, expr, TYPE_I32, 0, 0);
                    return TYPE_I32;
                }
                if ((ihint == TYPE_I64 || ihint == TYPE_ISIZE) &&
                    expr->as.unary.operand->as.int_val ==
                        9223372036854775808ULL) {
                    expr_map_put(ctx->mod, expr->as.unary.operand, ihint, 0, 0);
                    expr_map_put(ctx->mod, expr, ihint, 0, 0);
                    return ihint;
                }
                hint = ihint;
            }
            TypeId op_ty = check_expr(ctx, expr->as.unary.operand, hint);
            if (op_ty != TYPE_ERROR && !is_signed_int_type(op_ty) &&
                !is_float_type(op_ty)) {
                char tbuf[64];
                sema_type_name(ctx->mod, op_ty, tbuf, sizeof(tbuf));
                diag_error(ctx->diags, "E0304", expr->as.unary.operand->span,
                           "cannot apply unary '-' to non-signed type '%s'",
                           tbuf);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put(ctx->mod, expr, op_ty, 0, 0);
            return op_ty;
        }
        case AST_UN_NOT: {
            TypeId op_ty = check_expr(ctx, expr->as.unary.operand, TYPE_BOOL);
            if (op_ty != TYPE_ERROR && op_ty != TYPE_BOOL) {
                report_type_mismatch(ctx, expr->as.unary.operand->span,
                                     TYPE_BOOL, op_ty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            TypeId res = op_ty == TYPE_ERROR ? TYPE_ERROR : TYPE_BOOL;
            expr_map_put(ctx->mod, expr, res, 0, 0);
            return res;
        }
        case AST_UN_BITNOT: {
            TypeId hint = is_int_type(expected) ? expected : TYPE_ERROR;
            TypeId op_ty = check_expr(ctx, expr->as.unary.operand, hint);
            if (op_ty != TYPE_ERROR && !is_int_type(op_ty)) {
                char tbuf[64];
                sema_type_name(ctx->mod, op_ty, tbuf, sizeof(tbuf));
                diag_error(ctx->diags, "E0304", expr->as.unary.operand->span,
                           "cannot apply bitwise '~' to non-integer type '%s'",
                           tbuf);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put(ctx->mod, expr, op_ty, 0, 0);
            return op_ty;
        }
        case AST_UN_REF:
        case AST_UN_REF_MUT: {
            bool is_mut = (expr->as.unary.op == AST_UN_REF_MUT);
            if (expr->as.unary.operand->kind == AST_EXPR_SLICE) {
                const AstExpr *se = expr->as.unary.operand;
                TypeId base_ty = check_expr(ctx, se->as.slice.base, TYPE_ERROR);
                if (se->as.slice.start != NULL) {
                    TypeId sty =
                        check_expr(ctx, se->as.slice.start, TYPE_USIZE);
                    if (sty != TYPE_ERROR && sty != TYPE_USIZE) {
                        report_type_mismatch(ctx, se->as.slice.start->span,
                                             TYPE_USIZE, sty);
                    }
                }
                if (se->as.slice.end != NULL) {
                    TypeId ety = check_expr(ctx, se->as.slice.end, TYPE_USIZE);
                    if (ety != TYPE_ERROR && ety != TYPE_USIZE) {
                        report_type_mismatch(ctx, se->as.slice.end->span,
                                             TYPE_USIZE, ety);
                    }
                }
                if (base_ty == TYPE_ERROR) {
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                const Type *bt = sema_get_type(ctx->mod, base_ty);
                TypeId elem_ty = TYPE_ERROR;
                bool base_is_slice = false;
                bool base_is_mut = false;
                if (bt != NULL && bt->kind == TY_ARRAY) {
                    elem_ty = bt->array_elem;
                    base_is_mut = expr_is_mutable_place(ctx, se->as.slice.base);
                } else if (bt != NULL && bt->kind == TY_REF) {
                    const Type *rin = sema_get_type(ctx->mod, bt->ref_inner);
                    if (rin != NULL && rin->kind == TY_SLICE) {
                        elem_ty = rin->slice_elem;
                        base_is_slice = true;
                        base_is_mut = bt->ref_is_mut;
                    } else if (rin != NULL && rin->kind == TY_ARRAY) {
                        elem_ty = rin->array_elem;
                        base_is_mut = bt->ref_is_mut;
                    }
                }
                if (elem_ty == TYPE_ERROR) {
                    char tbuf[64];
                    sema_type_name(ctx->mod, base_ty, tbuf, sizeof(tbuf));
                    diag_error(ctx->diags, "E0304", se->span,
                               "cannot slice non-array/slice type '%s'", tbuf);
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                if (is_mut && !base_is_mut) {
                    diag_error(ctx->diags, "E0305", expr->span,
                               "cannot take mutable slice of immutable value");
                    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                    return TYPE_ERROR;
                }
                TypeId slice_ty = intern_slice_type(ctx->mod, elem_ty);
                TypeId res = intern_ref_type(ctx->mod, is_mut, slice_ty);
                uint32_t flags =
                    (is_mut ? 1u : 0u) | (base_is_slice ? 2u : 0u);
                expr_map_put_ex(ctx->mod, se, res, 0, flags, 14,
                                bt != NULL && bt->kind == TY_REF);
                expr_map_put_ex(ctx->mod, expr, res, 0, flags, 14,
                                bt != NULL && bt->kind == TY_REF);
                return res;
            }
            TypeId hint = TYPE_ERROR;
            const Type *et = sema_get_type(ctx->mod, expected);
            if (et != NULL && et->kind == TY_REF) {
                const Type *ein = sema_get_type(ctx->mod, et->ref_inner);
                if (ein != NULL && ein->kind != TY_DYN &&
                    ein->kind != TY_SLICE) {
                    hint = et->ref_inner;
                }
            }
            TypeId op_ty = check_expr(ctx, expr->as.unary.operand, hint);
            if (op_ty == TYPE_ERROR) {
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (is_mut && !expr_is_mutable_place(ctx, expr->as.unary.operand)) {
                diag_error(ctx->diags, "E0305", expr->span,
                           "cannot take mutable reference to immutable value");
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            TypeId res = intern_ref_type(ctx->mod, is_mut, op_ty);
            expr_map_put(ctx->mod, expr, res, 0, 0);
            return res;
        }
        case AST_UN_DEREF: {
            TypeId op_ty = check_expr(ctx, expr->as.unary.operand, TYPE_ERROR);
            if (op_ty == TYPE_ERROR) {
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            const Type *ot = sema_get_type(ctx->mod, op_ty);
            if (ot != NULL && ot->kind == TY_REF) {
                expr_map_put(ctx->mod, expr, ot->ref_inner, 0, 0);
                return ot->ref_inner;
            }
            if (ot != NULL && ot->kind == TY_PTR) {
                if (ctx->unsafe_depth == 0) {
                    diag_error(ctx->diags, "E0304", expr->span,
                               "dereference of raw pointer requires unsafe "
                               "block or function");
                }
                expr_map_put(ctx->mod, expr, ot->ptr_pointee, 0, 0);
                return ot->ptr_pointee;
            }
            char tbuf[64];
            sema_type_name(ctx->mod, op_ty, tbuf, sizeof(tbuf));
            diag_error(ctx->diags, "E0304", expr->span,
                       "cannot dereference non-reference type '%s'", tbuf);
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        }
        return TYPE_ERROR;
    }
    case AST_EXPR_BINARY: {
        AstBinOp op = expr->as.binary.op;
        switch (op) {
        case AST_BIN_ADD:
        case AST_BIN_SUB:
        case AST_BIN_MUL:
        case AST_BIN_DIV: {
            TypeId hint = is_numeric_type(expected) ? expected : TYPE_ERROR;
            TypeId lty = check_expr(ctx, expr->as.binary.lhs, hint);
            TypeId rhint = is_numeric_type(lty) ? lty : hint;
            TypeId rty = check_expr(ctx, expr->as.binary.rhs, rhint);
            if (lty == TYPE_ERROR || rty == TYPE_ERROR) {
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (!is_numeric_type(lty)) {
                report_type_mismatch(ctx, expr->as.binary.lhs->span, TYPE_I32,
                                     lty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (lty != rty) {
                report_type_mismatch(ctx, expr->as.binary.rhs->span, lty, rty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put(ctx->mod, expr, lty, 0, 0);
            return lty;
        }
        case AST_BIN_MOD:
        case AST_BIN_BITAND:
        case AST_BIN_BITOR:
        case AST_BIN_BITXOR: {
            TypeId hint = is_int_type(expected) ? expected : TYPE_ERROR;
            TypeId lty = check_expr(ctx, expr->as.binary.lhs, hint);
            TypeId rhint = is_int_type(lty) ? lty : hint;
            TypeId rty = check_expr(ctx, expr->as.binary.rhs, rhint);
            if (lty == TYPE_ERROR || rty == TYPE_ERROR) {
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (!is_int_type(lty)) {
                report_type_mismatch(ctx, expr->as.binary.lhs->span, TYPE_I32,
                                     lty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (lty != rty) {
                report_type_mismatch(ctx, expr->as.binary.rhs->span, lty, rty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put(ctx->mod, expr, lty, 0, 0);
            return lty;
        }
        case AST_BIN_SHL:
        case AST_BIN_SHR: {
            TypeId hint = is_int_type(expected) ? expected : TYPE_ERROR;
            TypeId lty = check_expr(ctx, expr->as.binary.lhs, hint);
            TypeId rhint = is_int_type(lty) ? lty : TYPE_U32;
            TypeId rty = check_expr(ctx, expr->as.binary.rhs, rhint);
            if (lty == TYPE_ERROR || rty == TYPE_ERROR) {
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (!is_int_type(lty)) {
                report_type_mismatch(ctx, expr->as.binary.lhs->span, TYPE_I32,
                                     lty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (!is_int_type(rty)) {
                report_type_mismatch(ctx, expr->as.binary.rhs->span, TYPE_U32,
                                     rty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put(ctx->mod, expr, lty, 0, 0);
            return lty;
        }
        case AST_BIN_LT:
        case AST_BIN_LE:
        case AST_BIN_GT:
        case AST_BIN_GE: {
            TypeId lty = check_expr(ctx, expr->as.binary.lhs, TYPE_ERROR);
            TypeId rhint = is_numeric_type(lty) ? lty : TYPE_ERROR;
            TypeId rty = check_expr(ctx, expr->as.binary.rhs, rhint);
            if (lty == TYPE_ERROR || rty == TYPE_ERROR) {
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (!is_numeric_type(lty)) {
                report_type_mismatch(ctx, expr->as.binary.lhs->span, TYPE_I32,
                                     lty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (lty != rty) {
                report_type_mismatch(ctx, expr->as.binary.rhs->span, lty, rty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put(ctx->mod, expr, TYPE_BOOL, 0, 0);
            return TYPE_BOOL;
        }
        case AST_BIN_EQ:
        case AST_BIN_NE: {
            TypeId lty = TYPE_ERROR;
            TypeId rty = TYPE_ERROR;
            if (is_none_syntax(ctx, expr->as.binary.lhs) &&
                !is_none_syntax(ctx, expr->as.binary.rhs)) {
                rty = check_expr(ctx, expr->as.binary.rhs, TYPE_ERROR);
                lty = check_expr(ctx, expr->as.binary.lhs, rty);
            } else {
                lty = check_expr(ctx, expr->as.binary.lhs, TYPE_ERROR);
                rty = check_expr(ctx, expr->as.binary.rhs, lty);
            }
            if (lty == TYPE_ERROR || rty == TYPE_ERROR) {
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (lty != rty) {
                report_type_mismatch(ctx, expr->as.binary.rhs->span, lty, rty);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            if (!type_supports_eq(ctx->mod, lty)) {
                char tbuf[64];
                sema_type_name(ctx->mod, lty, tbuf, sizeof(tbuf));
                diag_error(ctx->diags, "E0304", expr->span,
                           "type '%s' does not support equality comparison",
                           tbuf);
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            expr_map_put(ctx->mod, expr, TYPE_BOOL, 0, 0);
            return TYPE_BOOL;
        }
        case AST_BIN_AND:
        case AST_BIN_OR: {
            TypeId lty = check_expr(ctx, expr->as.binary.lhs, TYPE_BOOL);
            TypeId rty = check_expr(ctx, expr->as.binary.rhs, TYPE_BOOL);
            if (lty != TYPE_ERROR && lty != TYPE_BOOL) {
                report_type_mismatch(ctx, expr->as.binary.lhs->span, TYPE_BOOL,
                                     lty);
            }
            if (rty != TYPE_ERROR && rty != TYPE_BOOL) {
                report_type_mismatch(ctx, expr->as.binary.rhs->span, TYPE_BOOL,
                                     rty);
            }
            TypeId res =
                (lty == TYPE_BOOL && rty == TYPE_BOOL) ? TYPE_BOOL : TYPE_ERROR;
            expr_map_put(ctx->mod, expr, res, 0, 0);
            return res;
        }
        }
        return TYPE_ERROR;
    }
    case AST_EXPR_CALL:
        return check_call(ctx, expr, expected);
    case AST_EXPR_MATCH:
        return check_match_expr(ctx, expr, expected, NULL);
    case AST_EXPR_TRY:
        return check_try_expr(ctx, expr);
    case AST_EXPR_COMPTIME_BLOCK:
    case AST_EXPR_ANON_STRUCT:
    case AST_EXPR_TYPE_LIT:
        return TYPE_ERROR;
    case AST_EXPR_STATIC_REF: {
        TypeId expected_inner = TYPE_ERROR;
        if (expected != TYPE_ERROR) {
            const Type *et = sema_get_type(ctx->mod, expected);
            if (et != NULL && et->kind == TY_REF) {
                expected_inner = et->ref_inner;
            }
        }
        TypeId inner_ty =
            check_expr(ctx, expr->as.static_ref.value, expected_inner);
        if (inner_ty == TYPE_ERROR) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        TypeId ref_ty = intern_ref_type(ctx->mod, false, inner_ty);
        expr_map_put(ctx->mod, expr, ref_ty, 0, 0);
        return ref_ty;
    }
    case AST_EXPR_ARRAY_REPEAT: {
        if (expr->as.array_repeat.len_expr == NULL ||
            expr->as.array_repeat.len_expr->kind != AST_EXPR_INT_LIT) {
            diag_error(ctx->diags, "E0304", expr->span,
                       "array repeat length must be a compile-time constant "
                       "integer");
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        uint64_t len = expr->as.array_repeat.len_expr->as.int_val;
        TypeId elem_hint = TYPE_ERROR;
        const Type *et = sema_get_type(ctx->mod, expected);
        if (et != NULL && et->kind == TY_ARRAY) {
            elem_hint = et->array_elem;
        }
        TypeId elem_ty = check_expr(ctx, expr->as.array_repeat.elem, elem_hint);
        if (elem_ty == TYPE_ERROR) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        if (len > 1 && !sema_type_is_copy(ctx->mod, elem_ty) &&
            !is_none_syntax(ctx, expr->as.array_repeat.elem)) {
            char tbuf[64];
            sema_type_name(ctx->mod, elem_ty, tbuf, sizeof(tbuf));
            diag_error(ctx->diags, "E0304", expr->as.array_repeat.elem->span,
                       "array repeat expression requires Copy element type "
                       "(or None), found '%s'",
                       tbuf);
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        TypeId arr_ty = intern_array_type(ctx->mod, elem_ty, len);
        expr_map_put(ctx->mod, expr, arr_ty, 0, 0);
        return arr_ty;
    }
    case AST_EXPR_ARRAY_LIT: {
        size_t count = expr->as.array_lit.elem_count;
        TypeId elem_hint = TYPE_ERROR;
        const Type *et = sema_get_type(ctx->mod, expected);
        if (et != NULL && et->kind == TY_ARRAY) {
            elem_hint = et->array_elem;
        }
        if (count == 0) {
            if (elem_hint == TYPE_ERROR) {
                diag_error(ctx->diags, "E0304", expr->span,
                           "cannot infer element type of empty array literal; "
                           "add a type annotation");
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            TypeId arr_ty = intern_array_type(ctx->mod, elem_hint, 0);
            expr_map_put(ctx->mod, expr, arr_ty, 0, 0);
            return arr_ty;
        }
        TypeId elem_ty = elem_hint;
        bool had_err = false;
        for (size_t i = 0; i < count; i++) {
            const AstExpr *el = expr->as.array_lit.elems[i];
            TypeId cur_ty = check_expr(ctx, el, elem_ty);
            if (cur_ty == TYPE_ERROR) {
                had_err = true;
            } else if (elem_ty == TYPE_ERROR) {
                elem_ty = cur_ty;
            } else if (cur_ty != elem_ty) {
                report_type_mismatch(ctx, el->span, elem_ty, cur_ty);
                had_err = true;
            }
        }
        if (had_err || elem_ty == TYPE_ERROR) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        TypeId arr_ty = intern_array_type(ctx->mod, elem_ty, (uint64_t)count);
        expr_map_put(ctx->mod, expr, arr_ty, 0, 0);
        return arr_ty;
    }
    case AST_EXPR_INDEX: {
        TypeId base_ty = check_expr(ctx, expr->as.index.base, TYPE_ERROR);
        TypeId idx_ty = check_expr(ctx, expr->as.index.index, TYPE_USIZE);
        if (idx_ty != TYPE_ERROR && idx_ty != TYPE_USIZE) {
            report_type_mismatch(ctx, expr->as.index.index->span, TYPE_USIZE,
                                 idx_ty);
        }
        if (base_ty == TYPE_ERROR) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        const Type *bt = sema_get_type(ctx->mod, base_ty);
        bool auto_deref = false;
        if (bt != NULL && bt->kind == TY_REF) {
            bt = sema_get_type(ctx->mod, bt->ref_inner);
            auto_deref = true;
        }
        if (bt != NULL && bt->kind == TY_ARRAY) {
            expr_map_put_ex(ctx->mod, expr, bt->array_elem, 0, 0, 10,
                            auto_deref);
            return bt->array_elem;
        }
        if (bt != NULL && bt->kind == TY_SLICE) {
            expr_map_put_ex(ctx->mod, expr, bt->slice_elem, 0, 1, 10,
                            auto_deref);
            return bt->slice_elem;
        }
        char tbuf[64];
        sema_type_name(ctx->mod, base_ty, tbuf, sizeof(tbuf));
        diag_error(ctx->diags, "E0304", expr->span,
                   "cannot index into non-array/slice type '%s'", tbuf);
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }
    case AST_EXPR_SLICE: {
        TypeId base_ty = check_expr(ctx, expr->as.slice.base, TYPE_ERROR);
        if (expr->as.slice.start != NULL) {
            TypeId sty = check_expr(ctx, expr->as.slice.start, TYPE_USIZE);
            if (sty != TYPE_ERROR && sty != TYPE_USIZE) {
                report_type_mismatch(ctx, expr->as.slice.start->span,
                                     TYPE_USIZE, sty);
            }
        }
        if (expr->as.slice.end != NULL) {
            TypeId ety = check_expr(ctx, expr->as.slice.end, TYPE_USIZE);
            if (ety != TYPE_ERROR && ety != TYPE_USIZE) {
                report_type_mismatch(ctx, expr->as.slice.end->span, TYPE_USIZE,
                                     ety);
            }
        }
        if (base_ty == TYPE_ERROR) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        const Type *bt = sema_get_type(ctx->mod, base_ty);
        TypeId elem_ty = TYPE_ERROR;
        bool base_is_slice = false;
        bool dst_is_mut = false;
        if (bt != NULL && bt->kind == TY_ARRAY) {
            elem_ty = bt->array_elem;
            dst_is_mut = false;
        } else if (bt != NULL && bt->kind == TY_REF) {
            const Type *rin = sema_get_type(ctx->mod, bt->ref_inner);
            if (rin != NULL && rin->kind == TY_SLICE) {
                elem_ty = rin->slice_elem;
                base_is_slice = true;
                dst_is_mut = bt->ref_is_mut;
            } else if (rin != NULL && rin->kind == TY_ARRAY) {
                elem_ty = rin->array_elem;
                dst_is_mut = bt->ref_is_mut;
            }
        }
        if (elem_ty == TYPE_ERROR) {
            char tbuf[64];
            sema_type_name(ctx->mod, base_ty, tbuf, sizeof(tbuf));
            diag_error(ctx->diags, "E0304", expr->span,
                       "cannot slice non-array/slice type '%s'", tbuf);
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        TypeId slice_ty = intern_slice_type(ctx->mod, elem_ty);
        TypeId res = intern_ref_type(ctx->mod, dst_is_mut, slice_ty);
        uint32_t flags = (dst_is_mut ? 1u : 0u) | (base_is_slice ? 2u : 0u);
        expr_map_put_ex(ctx->mod, expr, res, 0, flags, 14,
                        bt != NULL && bt->kind == TY_REF);
        return res;
    }
    case AST_EXPR_CAST: {
        TypeId dst_ty = resolve_ast_type(ctx, expr->as.cast.target_type);
        TypeId src_ty = check_expr(ctx, expr->as.cast.expr, TYPE_ERROR);
        if (src_ty == TYPE_ERROR || dst_ty == TYPE_ERROR) {
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        const Type *st = sema_get_type(ctx->mod, src_ty);
        const Type *dt = sema_get_type(ctx->mod, dst_ty);
        bool ok = false;
        if (is_numeric_type(src_ty) && is_numeric_type(dst_ty)) {
            ok = true;
        } else if (src_ty == TYPE_BOOL && is_int_type(dst_ty)) {
            ok = true;
        } else if (st != NULL && dt != NULL && st->kind == TY_PTR &&
                   dt->kind == TY_PTR) {
            ok = true;
        } else if (st != NULL && st->kind == TY_PTR &&
                   (dst_ty == TYPE_USIZE || dst_ty == TYPE_ISIZE ||
                    dst_ty == TYPE_U64)) {
            ok = true;
        } else if (dt != NULL && dt->kind == TY_PTR &&
                   (src_ty == TYPE_USIZE || src_ty == TYPE_ISIZE ||
                    src_ty == TYPE_U64)) {
            ok = true;
        } else if (st != NULL && dt != NULL && st->kind == TY_REF &&
                   dt->kind == TY_PTR &&
                   st->ref_inner == dt->ptr_pointee &&
                   (!dt->ptr_is_mut || st->ref_is_mut)) {
            ok = true;
        } else if (st != NULL && dt != NULL && st->kind == TY_PTR &&
                   dt->kind == TY_REF &&
                   st->ptr_pointee == dt->ref_inner &&
                   (!dt->ref_is_mut || st->ptr_is_mut)) {
            if (ctx->unsafe_depth == 0) {
                diag_error(ctx->diags, "E0304", expr->span,
                           "casting raw pointer to safe reference requires "
                           "unsafe block or function");
                expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
                return TYPE_ERROR;
            }
            ok = true;
        }
        if (!ok) {
            char sbuf[64];
            char dbuf[64];
            sema_type_name(ctx->mod, src_ty, sbuf, sizeof(sbuf));
            sema_type_name(ctx->mod, dst_ty, dbuf, sizeof(dbuf));
            diag_error(ctx->diags, "E0304", expr->span,
                       "invalid cast from '%s' to '%s'", sbuf, dbuf);
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        expr_map_put(ctx->mod, expr, dst_ty, 0, 0);
        return dst_ty;
    }
    case AST_EXPR_UNSAFE_BLOCK: {
        TypeId res_ty = TYPE_UNIT;
        ctx->unsafe_depth++;
        bool diverges = check_block_with_value(ctx, expr->as.unsafe_block,
                                               expected, &res_ty);
        ctx->unsafe_depth--;
        if (diverges && expr->as.unsafe_block != NULL &&
            expr->as.unsafe_block->tail_expr == NULL &&
            expected != TYPE_ERROR) {
            res_ty = expected;
        }
        expr_map_put(ctx->mod, expr, res_ty, 0, 0);
        return res_ty;
    }
    }
    return TYPE_ERROR;
}

#define SEMA_MAX_DEPTH 512u

static TypeId check_expr(SemaCtx *ctx, const AstExpr *expr, TypeId expected) {
    if (expr == NULL) {
        return TYPE_ERROR;
    }
    if (ctx->walk_depth >= SEMA_MAX_DEPTH) {
        diag_error(ctx->diags, "E0304", expr->span,
                   "maximum expression nesting depth exceeded");
        return TYPE_ERROR;
    }
    ctx->walk_depth++;
    TypeId ty = check_expr_inner(ctx, expr, expected);
    ctx->walk_depth--;
    if (ty == TYPE_ERROR || expected == TYPE_ERROR || ty == expected) {
        return ty;
    }
    const Type *et = sema_get_type(ctx->mod, expected);
    const Type *at = sema_get_type(ctx->mod, ty);
    if (et != NULL && et->kind == TY_REF && at != NULL && at->kind == TY_REF) {
        const Type *e_in = sema_get_type(ctx->mod, et->ref_inner);
        const Type *a_in = sema_get_type(ctx->mod, at->ref_inner);
        if (e_in != NULL && e_in->kind == TY_DYN && a_in != NULL &&
            a_in->kind != TY_DYN) {
            if (et->ref_is_mut && !at->ref_is_mut) {
                return ty;
            }
            if (sema_find_trait_impl(ctx->mod, e_in->def_id, at->ref_inner) ==
                NULL) {
                const SemaTrait *tr = sema_get_trait(ctx->mod, e_in->def_id);
                char tbuf[64];
                sema_type_name(ctx->mod, at->ref_inner, tbuf, sizeof(tbuf));
                diag_error(ctx->diags, "E0304", expr->span,
                           "type '%s' does not implement trait '%s'", tbuf,
                           tr != NULL ? interner_cstr(ctx->interner, tr->name)
                                      : "<trait>");
                return TYPE_ERROR;
            }
            expr_map_set_unsize(ctx->mod, expr, expected, e_in->def_id,
                                at->ref_inner);
            return expected;
        }
        if (e_in != NULL && e_in->kind == TY_SLICE && a_in != NULL) {
            if (a_in->kind == TY_ARRAY &&
                a_in->array_elem == e_in->slice_elem) {
                if (et->ref_is_mut && !at->ref_is_mut) {
                    return ty;
                }
                expr_map_set_unsize(ctx->mod, expr, expected, 0, at->ref_inner);
                return expected;
            }
            if (a_in->kind == TY_SLICE &&
                a_in->slice_elem == e_in->slice_elem && !et->ref_is_mut &&
                at->ref_is_mut) {
                expr_map_set_unsize(ctx->mod, expr, expected, 0, at->ref_inner);
                return expected;
            }
        }
    }
    return ty;
}

static bool check_block(SemaCtx *ctx, const AstBlock *block,
                        bool is_fn_body_block);

static void check_pattern(SemaCtx *ctx, const AstPattern *pat,
                          TypeId scrut_ty) {
    if (pat == NULL || scrut_ty == TYPE_ERROR) {
        return;
    }
    const Type *st = sema_get_type(ctx->mod, scrut_ty);
    if (st == NULL) {
        return;
    }
    bool by_ref = false;
    bool ref_mut = false;
    TypeId eff_ty = scrut_ty;
    if (st->kind == TY_REF) {
        by_ref = true;
        ref_mut = st->ref_is_mut;
        eff_ty = st->ref_inner;
        st = sema_get_type(ctx->mod, eff_ty);
        if (st == NULL) {
            return;
        }
    }

    switch (pat->kind) {
    case AST_PAT_WILDCARD:
        pat_map_put(ctx->mod, pat, 0, NULL, 0);
        return;
    case AST_PAT_BOOL:
        if (eff_ty != TYPE_BOOL) {
            report_type_mismatch(ctx, pat->span, eff_ty, TYPE_BOOL);
        }
        pat_map_put(ctx->mod, pat, pat->bool_val ? 1 : 0, NULL, 0);
        return;
    case AST_PAT_INT:
        if (!is_int_type(eff_ty)) {
            report_type_mismatch(ctx, pat->span, eff_ty, TYPE_I32);
        }
        pat_map_put(ctx->mod, pat, (uint32_t)pat->int_val, NULL, 0);
        return;
    case AST_PAT_CHAR:
        if (!is_int_type(eff_ty)) {
            report_type_mismatch(ctx, pat->span, eff_ty, TYPE_U32);
        } else if (!int_val_fits_type((uint64_t)pat->int_val, eff_ty)) {
            char tbuf[32];
            sema_type_name(ctx->mod, eff_ty, tbuf, sizeof(tbuf));
            diag_error(ctx->diags, "E0304", pat->span,
                       "character pattern out of range for '%s'", tbuf);
        }
        pat_map_put(ctx->mod, pat, (uint32_t)pat->int_val, NULL, 0);
        return;
    case AST_PAT_BYTE:
        if (eff_ty != TYPE_U8) {
            report_type_mismatch(ctx, pat->span, eff_ty, TYPE_U8);
        }
        pat_map_put(ctx->mod, pat, (uint32_t)pat->int_val, NULL, 0);
        return;
    case AST_PAT_NONE:
        if (st->kind != TY_OPTION) {
            diag_error(ctx->diags, "E0304", pat->span,
                       "pattern 'None' does not match non-Option type");
        }
        pat_map_put(ctx->mod, pat, 0, NULL, 0);
        return;
    case AST_PAT_SOME: {
        if (st->kind != TY_OPTION) {
            diag_error(ctx->diags, "E0304", pat->span,
                       "pattern 'Some(..)' does not match non-Option type");
            return;
        }
        if (pat->binding_count != 1) {
            diag_error(ctx->diags, "E0306", pat->span,
                       "pattern 'Some' expects 1 binding, found %zu",
                       pat->binding_count);
            return;
        }
        TypeId bind_ty = by_ref ? intern_ref_type(ctx->mod, ref_mut, st->opt_inner)
                                : st->opt_inner;
        uint32_t *vars = ARENA_NEW_ARRAY(ctx->arena, uint32_t, 1);
        if (pat->bindings[0] == SYM_INVALID) {
            vars[0] = UINT32_MAX;
        } else {
            vars[0] = scope_declare(ctx, pat->bindings[0], bind_ty, false,
                                    pat->binding_spans[0]);
        }
        pat_map_put(ctx->mod, pat, 1, vars, 1);
        return;
    }
    case AST_PAT_OK:
    case AST_PAT_ERR: {
        bool is_ok = (pat->kind == AST_PAT_OK);
        if (st->kind != TY_RESULT) {
            diag_error(ctx->diags, "E0304", pat->span,
                       "pattern '%s(..)' does not match non-Result type",
                       is_ok ? "Ok" : "Err");
            return;
        }
        if (pat->binding_count != 1) {
            diag_error(ctx->diags, "E0306", pat->span,
                       "pattern '%s' expects 1 binding, found %zu",
                       is_ok ? "Ok" : "Err", pat->binding_count);
            return;
        }
        TypeId pty = is_ok ? st->res_ok : st->res_err;
        TypeId bind_ty =
            by_ref ? intern_ref_type(ctx->mod, ref_mut, pty) : pty;
        uint32_t *vars = ARENA_NEW_ARRAY(ctx->arena, uint32_t, 1);
        if (pat->bindings[0] == SYM_INVALID) {
            vars[0] = UINT32_MAX;
        } else {
            vars[0] = scope_declare(ctx, pat->bindings[0], bind_ty, false,
                                    pat->binding_spans[0]);
        }
        pat_map_put(ctx->mod, pat, is_ok ? 0 : 1, vars, 1);
        return;
    }
    case AST_PAT_VARIANT: {
        if (st->kind != TY_ENUM) {
            diag_error(ctx->diags, "E0304", pat->span,
                       "enum variant pattern does not match non-enum type");
            return;
        }
        const SemaEnum *e = sema_get_enum(ctx->mod, st->def_id);
        bool pat_matches_enum =
            (e != NULL &&
             (e->name == pat->type_name ||
              (pat->type_name == ctx->sym_self_type &&
               ctx->cur_self_type == e->type_id) ||
              lookup_enum_or_self(ctx, pat->type_name) == e));
        if (!pat_matches_enum) {
            diag_error(ctx->diags, "E0304", pat->type_span,
                       "enum pattern '%s::%s' does not match expected enum '%s'",
                       interner_cstr(ctx->interner, pat->type_name),
                       interner_cstr(ctx->interner, pat->member),
                       e != NULL ? interner_cstr(ctx->interner, e->name)
                                 : "<enum>");
            return;
        }
        const SemaVariant *v = find_variant(e, pat->member);
        if (v == NULL) {
            diag_error(ctx->diags, "E0308", pat->member_span,
                       "enum '%s' has no variant '%s'",
                       interner_cstr(ctx->interner, e->name),
                       interner_cstr(ctx->interner, pat->member));
            return;
        }
        if (pat->binding_count != v->payload_count) {
            diag_error(ctx->diags, "E0306", pat->span,
                       "variant '%s::%s' expects %zu binding(s), found %zu",
                       interner_cstr(ctx->interner, e->name),
                       interner_cstr(ctx->interner, v->name), v->payload_count,
                       pat->binding_count);
            return;
        }
        uint32_t *vars = NULL;
        if (pat->binding_count > 0) {
            vars = ARENA_NEW_ARRAY(ctx->arena, uint32_t, pat->binding_count);
            for (size_t i = 0; i < pat->binding_count; i++) {
                if (pat->bindings[i] == SYM_INVALID) {
                    vars[i] = UINT32_MAX;
                } else {
                    TypeId bind_ty =
                        by_ref ? intern_ref_type(ctx->mod, ref_mut,
                                                 v->payload_types[i])
                               : v->payload_types[i];
                    vars[i] = scope_declare(ctx, pat->bindings[i], bind_ty,
                                            false, pat->binding_spans[i]);
                }
            }
        }
        pat_map_put(ctx->mod, pat, v->tag, vars, pat->binding_count);
        return;
    }
    case AST_PAT_OR: {
        for (size_t i = 0; i < pat->alt_count; i++) {
            const AstPattern *alt = pat->alts[i];
            check_pattern(ctx, alt, scrut_ty);
            const uint32_t *bvars = NULL;
            size_t bcnt = 0;
            if (sema_pat_info(ctx->mod, alt, NULL, &bvars, &bcnt) &&
                bvars != NULL) {
                for (size_t b = 0; b < bcnt; b++) {
                    if (bvars[b] != UINT32_MAX) {
                        diag_error(ctx->diags, "E0304", alt->span,
                                   "bindings are not supported inside "
                                   "'|'-patterns");
                        break;
                    }
                }
            }
        }
        pat_map_put(ctx->mod, pat, 0, NULL, 0);
        return;
    }
    }
}

static void record_pat_coverage(const SemaCtx *ctx, const AstPattern *pat,
                                bool *has_wildcard, bool *has_some,
                                bool *has_none, bool *has_ok, bool *has_err,
                                bool *has_true, bool *has_false,
                                bool *enum_cov, const SemaEnum *enum_def) {
    if (pat == NULL) {
        return;
    }
    switch (pat->kind) {
    case AST_PAT_WILDCARD:
        *has_wildcard = true;
        break;
    case AST_PAT_SOME:
        *has_some = true;
        break;
    case AST_PAT_NONE:
        *has_none = true;
        break;
    case AST_PAT_OK:
        *has_ok = true;
        break;
    case AST_PAT_ERR:
        *has_err = true;
        break;
    case AST_PAT_BOOL:
        if (pat->bool_val) {
            *has_true = true;
        } else {
            *has_false = true;
        }
        break;
    case AST_PAT_VARIANT:
        if (enum_cov != NULL && enum_def != NULL) {
            uint32_t tag = 0;
            if (sema_pat_info(ctx->mod, pat, &tag, NULL, NULL) &&
                tag < enum_def->variant_count) {
                enum_cov[tag] = true;
            }
        }
        break;
    case AST_PAT_INT:
    case AST_PAT_CHAR:
    case AST_PAT_BYTE:
        break;
    case AST_PAT_OR:
        for (size_t i = 0; i < pat->alt_count; i++) {
            record_pat_coverage(ctx, pat->alts[i], has_wildcard, has_some,
                                has_none, has_ok, has_err, has_true, has_false,
                                enum_cov, enum_def);
        }
        break;
    }
}

static bool check_expr_diverges(SemaCtx *ctx, const AstExpr *expr,
                                TypeId expected, TypeId *out_ty);

static bool check_block_with_value(SemaCtx *ctx, const AstBlock *block,
                                   TypeId expected, TypeId *out_ty) {
    *out_ty = TYPE_UNIT;
    if (block == NULL) {
        return false;
    }
    push_scope(ctx);

    bool always_returns = false;
    for (size_t i = 0; i < block->stmt_count; i++) {
        if (check_stmt(ctx, block->stmts[i])) {
            always_returns = true;
        }
    }

    if (block->tail_expr != NULL) {
        if (check_expr_diverges(ctx, block->tail_expr, expected, out_ty)) {
            always_returns = true;
        }
    }

    pop_scope(ctx);
    return always_returns;
}

static TypeId check_match_expr(SemaCtx *ctx, const AstExpr *expr,
                               TypeId expected, bool *out_all_diverge) {
    if (out_all_diverge != NULL) {
        *out_all_diverge = false;
    }

    TypeId scrut_ty =
        check_expr(ctx, expr->as.match_expr.scrutinee, TYPE_ERROR);
    const Type *st = sema_get_type(ctx->mod, scrut_ty);
    if (st != NULL && st->kind == TY_REF) {
        st = sema_get_type(ctx->mod, st->ref_inner);
    }

    bool has_wildcard = false;
    bool has_some = false;
    bool has_none = false;
    bool has_ok = false;
    bool has_err = false;
    bool has_true = false;
    bool has_false = false;
    bool *enum_cov = NULL;
    const SemaEnum *enum_def = NULL;
    if (st != NULL && st->kind == TY_ENUM) {
        enum_def = sema_get_enum(ctx->mod, st->def_id);
        if (enum_def != NULL && enum_def->variant_count > 0) {
            enum_cov = ARENA_NEW_ARRAY(ctx->arena, bool, enum_def->variant_count);
        }
    }

    TypeId result_ty = expected;
    bool have_result_ty = (expected != TYPE_ERROR);
    bool all_diverge = (expr->as.match_expr.arm_count > 0);

    for (size_t i = 0; i < expr->as.match_expr.arm_count; i++) {
        const AstMatchArm *arm = &expr->as.match_expr.arms[i];
        push_scope(ctx);
        check_pattern(ctx, arm->pat, scrut_ty);
        record_pat_coverage(ctx, arm->pat, &has_wildcard, &has_some, &has_none,
                            &has_ok, &has_err, &has_true, &has_false, enum_cov,
                            enum_def);

        bool arm_diverges = false;
        TypeId arm_ty = TYPE_UNIT;
        Span arm_val_span = arm->span;
        if (arm->block_body != NULL) {
            arm_diverges = check_block_with_value(
                ctx, arm->block_body, have_result_ty ? result_ty : TYPE_ERROR,
                &arm_ty);
            if (arm->block_body->tail_expr != NULL) {
                arm_val_span = arm->block_body->tail_expr->span;
            }
        } else if (arm->expr_body != NULL) {
            arm_ty = check_expr(ctx, arm->expr_body,
                                have_result_ty ? result_ty : TYPE_ERROR);
            arm_val_span = arm->expr_body->span;
        }
        pop_scope(ctx);

        if (!arm_diverges) {
            all_diverge = false;
            if (!have_result_ty && arm_ty != TYPE_ERROR) {
                result_ty = arm_ty;
                have_result_ty = true;
            } else if (have_result_ty && arm_ty != TYPE_ERROR &&
                       result_ty != TYPE_ERROR && arm_ty != result_ty) {
                report_type_mismatch(ctx, arm_val_span, result_ty, arm_ty);
            }
        }
    }

    /* Exhaustiveness check */
    if (!has_wildcard && scrut_ty != TYPE_ERROR && st != NULL) {
        switch (st->kind) {
        case TY_OPTION:
            if (!has_some || !has_none) {
                diag_error(ctx->diags, "E0309", expr->span,
                           "non-exhaustive match on Option: missing '%s'",
                           !has_none ? "None" : "Some(..)");
            }
            break;
        case TY_RESULT:
            if (!has_ok || !has_err) {
                diag_error(ctx->diags, "E0309", expr->span,
                           "non-exhaustive match on Result: missing '%s'",
                           !has_err ? "Err(..)" : "Ok(..)");
            }
            break;
        case TY_BOOL:
            if (!has_true || !has_false) {
                diag_error(ctx->diags, "E0309", expr->span,
                           "non-exhaustive match on bool: missing '%s'",
                           !has_true ? "true" : "false");
            }
            break;
        case TY_ENUM:
            if (enum_def != NULL && enum_cov != NULL) {
                for (size_t v = 0; v < enum_def->variant_count; v++) {
                    if (!enum_cov[v]) {
                        diag_error(
                            ctx->diags, "E0309", expr->span,
                            "non-exhaustive match on enum '%s': missing "
                            "variant '%s'",
                            interner_cstr(ctx->interner, enum_def->name),
                            interner_cstr(ctx->interner,
                                          enum_def->variants[v].name));
                        break;
                    }
                }
            }
            break;
        default:
            diag_error(ctx->diags, "E0309", expr->span,
                       "non-exhaustive match: add a '_' wildcard arm");
            break;
        }
    }

    if (out_all_diverge != NULL) {
        *out_all_diverge = all_diverge;
    }
    if (!have_result_ty) {
        result_ty = TYPE_UNIT;
    }
    expr_map_put(ctx->mod, expr, result_ty, 0, 0);
    return result_ty;
}

static TypeId check_try_expr(SemaCtx *ctx, const AstExpr *expr) {
    TypeId op_ty = check_expr(ctx, expr->as.try_expr.operand, TYPE_ERROR);
    if (op_ty == TYPE_ERROR) {
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }

    const Type *ot = sema_get_type(ctx->mod, op_ty);
    const Type *rt = sema_get_type(ctx->mod, ctx->cur_fn->ret_type);
    if (ot == NULL || rt == NULL) {
        expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
        return TYPE_ERROR;
    }

    if (ot->kind == TY_OPTION) {
        if (rt->kind != TY_OPTION) {
            diag_error(ctx->diags, "E0304", expr->span,
                       "'?' on Option can only be used in a function "
                       "returning Option");
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        expr_map_put(ctx->mod, expr, ot->opt_inner, 0, 0);
        return ot->opt_inner;
    }

    if (ot->kind == TY_RESULT) {
        if (rt->kind != TY_RESULT || rt->res_err != ot->res_err) {
            diag_error(ctx->diags, "E0304", expr->span,
                       "'?' on Result requires enclosing function to return "
                       "Result with matching error type");
            expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
            return TYPE_ERROR;
        }
        expr_map_put(ctx->mod, expr, ot->res_ok, 0, 0);
        return ot->res_ok;
    }

    char tbuf[64];
    sema_type_name(ctx->mod, op_ty, tbuf, sizeof(tbuf));
    diag_error(ctx->diags, "E0304", expr->span,
               "'?' operator cannot be applied to type '%s'", tbuf);
    expr_map_put(ctx->mod, expr, TYPE_ERROR, 0, 0);
    return TYPE_ERROR;
}

static bool check_expr_diverges(SemaCtx *ctx, const AstExpr *expr,
                                TypeId expected, TypeId *out_ty) {
    if (expr == NULL) {
        if (out_ty != NULL) {
            *out_ty = TYPE_UNIT;
        }
        return false;
    }
    if (expr->kind == AST_EXPR_MATCH) {
        bool all_diverge = false;
        TypeId ty = check_match_expr(ctx, expr, expected, &all_diverge);
        if (out_ty != NULL) {
            *out_ty = ty;
        }
        return all_diverge;
    }
    if (expr->kind == AST_EXPR_UNSAFE_BLOCK) {
        TypeId res_ty = TYPE_UNIT;
        ctx->unsafe_depth++;
        bool diverges = check_block_with_value(ctx, expr->as.unsafe_block,
                                               expected, &res_ty);
        ctx->unsafe_depth--;
        expr_map_put(ctx->mod, expr, res_ty, 0, 0);
        if (out_ty != NULL) {
            *out_ty = res_ty;
        }
        return diverges;
    }
    TypeId ty = check_expr(ctx, expr, expected);
    if (out_ty != NULL) {
        *out_ty = ty;
    }
    return false;
}

static bool check_stmt(SemaCtx *ctx, const AstStmt *stmt) {
    if (stmt == NULL) {
        return false;
    }
    switch (stmt->kind) {
    case AST_STMT_LET:
    case AST_STMT_VAR: {
        bool is_mut = (stmt->kind == AST_STMT_VAR);
        TypeId ann_ty = TYPE_ERROR;
        bool has_ann = stmt->as.binding.type != NULL;
        if (has_ann) {
            ann_ty = resolve_ast_type(ctx, stmt->as.binding.type);
        }
        TypeId var_ty = ann_ty;
        if (stmt->as.binding.init != NULL) {
            TypeId init_ty = check_expr(ctx, stmt->as.binding.init,
                                        has_ann ? ann_ty : TYPE_ERROR);
            var_ty = has_ann ? ann_ty : init_ty;
            if (has_ann && ann_ty != TYPE_ERROR && init_ty != TYPE_ERROR &&
                ann_ty != init_ty) {
                report_type_mismatch(ctx, stmt->as.binding.init->span, ann_ty,
                                     init_ty);
            }
        }
        uint32_t var_id = scope_declare(ctx, stmt->as.binding.name, var_ty,
                                        is_mut, stmt->as.binding.name_span);
        stmt_map_put(ctx->mod, stmt, var_id);
        return false;
    }
    case AST_STMT_ASSIGN: {
        const AstExpr *target = stmt->as.assign.target;
        if (!expr_is_place(target)) {
            diag_error(ctx->diags, "E0305", target->span,
                       "invalid assignment target");
            (void)check_expr(ctx, stmt->as.assign.value, TYPE_ERROR);
            return false;
        }
        TypeId target_ty = check_expr(ctx, target, TYPE_ERROR);
        if (target_ty != TYPE_ERROR && !expr_is_mutable_place(ctx, target)) {
            diag_error(ctx->diags, "E0305", target->span,
                       "cannot assign to immutable place");
        }
        TypeId val_ty = check_expr(ctx, stmt->as.assign.value, target_ty);
        if (target_ty != TYPE_ERROR && val_ty != TYPE_ERROR &&
            target_ty != val_ty) {
            report_type_mismatch(ctx, stmt->as.assign.value->span, target_ty,
                                 val_ty);
        }
        return false;
    }
    case AST_STMT_IF: {
        TypeId cond_ty = check_expr(ctx, stmt->as.if_stmt.cond, TYPE_BOOL);
        if (cond_ty != TYPE_ERROR && cond_ty != TYPE_BOOL) {
            report_type_mismatch(ctx, stmt->as.if_stmt.cond->span, TYPE_BOOL,
                                 cond_ty);
        }
        bool then_ret = check_block(ctx, stmt->as.if_stmt.then_block, false);
        bool else_ret = false;
        if (stmt->as.if_stmt.else_if != NULL) {
            else_ret = check_stmt(ctx, stmt->as.if_stmt.else_if);
        } else if (stmt->as.if_stmt.else_block != NULL) {
            else_ret = check_block(ctx, stmt->as.if_stmt.else_block, false);
        }
        return then_ret && else_ret;
    }
    case AST_STMT_IF_LET: {
        TypeId scrut_ty =
            check_expr(ctx, stmt->as.if_let_stmt.expr, TYPE_ERROR);
        push_scope(ctx);
        check_pattern(ctx, stmt->as.if_let_stmt.pat, scrut_ty);
        bool then_ret =
            check_block(ctx, stmt->as.if_let_stmt.then_block, false);
        pop_scope(ctx);

        bool else_ret = false;
        if (stmt->as.if_let_stmt.else_if != NULL) {
            else_ret = check_stmt(ctx, stmt->as.if_let_stmt.else_if);
        } else if (stmt->as.if_let_stmt.else_block != NULL) {
            else_ret =
                check_block(ctx, stmt->as.if_let_stmt.else_block, false);
        }
        return then_ret && else_ret;
    }
    case AST_STMT_WHILE: {
        TypeId cond_ty = check_expr(ctx, stmt->as.while_stmt.cond, TYPE_BOOL);
        if (cond_ty != TYPE_ERROR && cond_ty != TYPE_BOOL) {
            report_type_mismatch(ctx, stmt->as.while_stmt.cond->span, TYPE_BOOL,
                                 cond_ty);
        }
        ctx->loop_depth++;
        (void)check_block(ctx, stmt->as.while_stmt.body, false);
        ctx->loop_depth--;
        return false;
    }
    case AST_STMT_FOR: {
        TypeId var_ty = TYPE_ERROR;
        if (stmt->as.for_stmt.is_range) {
            TypeId start_ty = TYPE_ERROR;
            TypeId end_ty = TYPE_ERROR;
            if (stmt->as.for_stmt.start_expr->kind == AST_EXPR_INT_LIT &&
                stmt->as.for_stmt.end_expr->kind != AST_EXPR_INT_LIT) {
                end_ty =
                    check_expr(ctx, stmt->as.for_stmt.end_expr, TYPE_ERROR);
                start_ty = check_expr(
                    ctx, stmt->as.for_stmt.start_expr,
                    is_int_type(end_ty) ? end_ty : TYPE_ERROR);
            } else {
                start_ty =
                    check_expr(ctx, stmt->as.for_stmt.start_expr, TYPE_ERROR);
                end_ty = check_expr(
                    ctx, stmt->as.for_stmt.end_expr,
                    is_int_type(start_ty) ? start_ty : TYPE_ERROR);
            }
            if (start_ty != TYPE_ERROR && !is_int_type(start_ty)) {
                report_type_mismatch(ctx, stmt->as.for_stmt.start_expr->span,
                                     TYPE_I32, start_ty);
            } else if (end_ty != TYPE_ERROR && !is_int_type(end_ty)) {
                report_type_mismatch(ctx, stmt->as.for_stmt.end_expr->span,
                                     TYPE_I32, end_ty);
            } else if (start_ty != TYPE_ERROR && end_ty != TYPE_ERROR &&
                       start_ty != end_ty) {
                report_type_mismatch(ctx, stmt->as.for_stmt.end_expr->span,
                                     start_ty, end_ty);
            } else {
                var_ty = start_ty;
            }
        } else {
            TypeId iter_ty =
                check_expr(ctx, stmt->as.for_stmt.start_expr, TYPE_ERROR);
            if (iter_ty != TYPE_ERROR) {
                const Type *it = sema_get_type(ctx->mod, iter_ty);
                if (it != NULL && it->kind == TY_ARRAY) {
                    if (!sema_type_is_copy(ctx->mod, it->array_elem)) {
                        char tbuf[64];
                        sema_type_name(ctx->mod, it->array_elem, tbuf,
                                       sizeof(tbuf));
                        diag_error(ctx->diags, "E0304",
                                   stmt->as.for_stmt.start_expr->span,
                                   "cannot iterate by value over array of "
                                   "non-Copy type '%s'; borrow with '&' "
                                   "instead",
                                   tbuf);
                    } else {
                        var_ty = it->array_elem;
                    }
                } else if (it != NULL && it->kind == TY_REF) {
                    const Type *inner = sema_get_type(ctx->mod, it->ref_inner);
                    if (inner != NULL && inner->kind == TY_ARRAY) {
                        var_ty = intern_ref_type(ctx->mod, it->ref_is_mut,
                                                 inner->array_elem);
                    } else if (inner != NULL && inner->kind == TY_SLICE) {
                        if (it->ref_is_mut) {
                            var_ty = intern_ref_type(ctx->mod, true,
                                                     inner->slice_elem);
                        } else if (sema_type_is_copy(ctx->mod,
                                                     inner->slice_elem)) {
                            var_ty = inner->slice_elem;
                        } else {
                            var_ty = intern_ref_type(ctx->mod, false,
                                                     inner->slice_elem);
                        }
                    } else {
                        char tbuf[64];
                        sema_type_name(ctx->mod, iter_ty, tbuf, sizeof(tbuf));
                        diag_error(ctx->diags, "E0304",
                                   stmt->as.for_stmt.start_expr->span,
                                   "type '%s' is not iterable in 'for' loop",
                                   tbuf);
                    }
                } else {
                    char tbuf[64];
                    sema_type_name(ctx->mod, iter_ty, tbuf, sizeof(tbuf));
                    diag_error(ctx->diags, "E0304",
                               stmt->as.for_stmt.start_expr->span,
                               "type '%s' is not iterable in 'for' loop", tbuf);
                }
            }
        }

        push_scope(ctx);
        uint32_t var_id = scope_declare(ctx, stmt->as.for_stmt.var_name, var_ty,
                                        false, stmt->as.for_stmt.var_span);
        stmt_map_put(ctx->mod, stmt, var_id);
        ctx->loop_depth++;
        (void)check_block(ctx, stmt->as.for_stmt.body, false);
        ctx->loop_depth--;
        pop_scope(ctx);
        return false;
    }
    case AST_STMT_BREAK:
        if (ctx->loop_depth == 0) {
            diag_error(ctx->diags, "E0304", stmt->span,
                       "'break' outside of a loop");
        }
        return true;
    case AST_STMT_CONTINUE:
        if (ctx->loop_depth == 0) {
            diag_error(ctx->diags, "E0304", stmt->span,
                       "'continue' outside of a loop");
        }
        return true;
    case AST_STMT_RETURN: {
        TypeId ret_ty = ctx->cur_fn->ret_type;
        if (stmt->as.ret_stmt.value == NULL) {
            if (ret_ty != TYPE_ERROR && ret_ty != TYPE_UNIT) {
                report_type_mismatch(ctx, stmt->span, ret_ty, TYPE_UNIT);
            }
        } else {
            TypeId val_ty = check_expr(ctx, stmt->as.ret_stmt.value, ret_ty);
            if (ret_ty != TYPE_ERROR && val_ty != TYPE_ERROR &&
                ret_ty != val_ty) {
                report_type_mismatch(ctx, stmt->as.ret_stmt.value->span, ret_ty,
                                     val_ty);
            }
        }
        return true;
    }
    case AST_STMT_EXPR: {
        TypeId unused_ty = TYPE_UNIT;
        return check_expr_diverges(ctx, stmt->as.expr_stmt.expr, TYPE_ERROR,
                                   &unused_ty);
    }
    case AST_STMT_BLOCK:
        return check_block(ctx, stmt->as.block, false);
    case AST_STMT_COMPTIME_ASSERT:
        return false;
    }
    return false;
}

static bool check_block(SemaCtx *ctx, const AstBlock *block,
                        bool is_fn_body_block) {
    if (block == NULL) {
        return false;
    }
    push_scope(ctx);

    bool always_returns = false;
    for (size_t i = 0; i < block->stmt_count; i++) {
        if (check_stmt(ctx, block->stmts[i])) {
            always_returns = true;
        }
    }

    if (block->tail_expr != NULL) {
        if (is_fn_body_block) {
            TypeId ret_ty = ctx->cur_fn->ret_type;
            TypeId tail_ty = check_expr(ctx, block->tail_expr, ret_ty);
            if (ret_ty != TYPE_ERROR && tail_ty != TYPE_ERROR &&
                ret_ty != tail_ty) {
                report_type_mismatch(ctx, block->tail_expr->span, ret_ty,
                                     tail_ty);
            }
            always_returns = true;
        } else {
            TypeId unused_ty = TYPE_UNIT;
            if (check_expr_diverges(ctx, block->tail_expr, TYPE_ERROR,
                                    &unused_ty)) {
                always_returns = true;
            }
        }
    }

    pop_scope(ctx);
    return always_returns;
}

SemaModule *sema_check_module(const AstModule *mod, Arena *arena,
                              Interner *interner, DiagBag *diags) {
    if (mod == NULL || arena == NULL || interner == NULL || diags == NULL) {
        return NULL;
    }

    SemaModule *sm = ARENA_NEW(arena, SemaModule);
    if (sm == NULL) {
        return NULL;
    }
    sm->arena = arena;
    sm->interner = interner;
    sm->ast = mod;

    init_builtin_types(sm);

    SemaCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mod = sm;
    ctx.arena = arena;
    ctx.interner = interner;
    ctx.diags = diags;
    ctx.sym_i8 = interner_intern_cstr(interner, "i8");
    ctx.sym_i16 = interner_intern_cstr(interner, "i16");
    ctx.sym_i32 = interner_intern_cstr(interner, "i32");
    ctx.sym_u8 = interner_intern_cstr(interner, "u8");
    ctx.sym_u16 = interner_intern_cstr(interner, "u16");
    ctx.sym_usize = interner_intern_cstr(interner, "usize");
    ctx.sym_isize = interner_intern_cstr(interner, "isize");
    ctx.sym_u32 = interner_intern_cstr(interner, "u32");
    ctx.sym_u64 = interner_intern_cstr(interner, "u64");
    ctx.sym_i64 = interner_intern_cstr(interner, "i64");
    ctx.sym_f32 = interner_intern_cstr(interner, "f32");
    ctx.sym_f64 = interner_intern_cstr(interner, "f64");
    ctx.sym_bool = interner_intern_cstr(interner, "bool");
    ctx.sym_str = interner_intern_cstr(interner, "str");
    ctx.sym_option = interner_intern_cstr(interner, "Option");
    ctx.sym_result = interner_intern_cstr(interner, "Result");
    ctx.sym_some = interner_intern_cstr(interner, "Some");
    ctx.sym_none = interner_intern_cstr(interner, "None");
    ctx.sym_ok = interner_intern_cstr(interner, "Ok");
    ctx.sym_err = interner_intern_cstr(interner, "Err");
    ctx.sym_self_type = interner_intern_cstr(interner, "Self");
    ctx.sym_drop = interner_intern_cstr(interner, "drop");
    ctx.sym_take = interner_intern_cstr(interner, "take");
    ctx.sym_len = interner_intern_cstr(interner, "len");
    ctx.sym_is_empty = interner_intern_cstr(interner, "is_empty");
    ctx.sym_as_ptr = interner_intern_cstr(interner, "as_ptr");
    ctx.sym_as_mut_ptr = interner_intern_cstr(interner, "as_mut_ptr");
    ctx.sym_add = interner_intern_cstr(interner, "add");
    ctx.sym_sub = interner_intern_cstr(interner, "sub");
    ctx.sym_as_slice = interner_intern_cstr(interner, "as_slice");
    ctx.sym_as_mut_slice = interner_intern_cstr(interner, "as_mut_slice");
    ctx.sym_read = interner_intern_cstr(interner, "read");
    ctx.sym_write = interner_intern_cstr(interner, "write");
    ctx.sym_drop_in_place = interner_intern_cstr(interner, "drop_in_place");
    ctx.sym_lt_static = interner_intern_cstr(interner, "'static");
    ctx.sym_underscore = interner_intern_cstr(interner, "_");
    ctx.cur_self_type = TYPE_ERROR;

    size_t n_structs = 0;
    size_t n_enums = 0;
    size_t n_traits = 0;
    size_t n_trait_impls = 0;
    size_t n_consts = 0;
    size_t n_type_aliases = 0;
    size_t n_fns = 0;
    for (size_t i = 0; i < mod->item_count; i++) {
        switch (mod->items[i]->kind) {
        case AST_ITEM_STRUCT:
        case AST_ITEM_EXTERN_STRUCT:
            n_structs++;
            break;
        case AST_ITEM_ENUM:
            n_enums++;
            break;
        case AST_ITEM_TRAIT:
            n_traits++;
            break;
        case AST_ITEM_CONST:
        case AST_ITEM_STATIC:
            n_consts++;
            break;
        case AST_ITEM_TYPE_ALIAS:
            n_type_aliases++;
            break;
        case AST_ITEM_FN:
        case AST_ITEM_EXTERN_FN:
            n_fns++;
            break;
        case AST_ITEM_IMPL:
            n_fns += mod->items[i]->method_count;
            if (mod->items[i]->trait_name != SYM_INVALID) {
                n_trait_impls++;
            }
            break;
        case AST_ITEM_MOD:
        case AST_ITEM_USE:
            break;
        }
    }

    if (n_type_aliases > 0) {
        ctx.type_aliases =
            ARENA_NEW_ARRAY(arena, SemaTypeAlias, n_type_aliases);
    }

    if (n_structs > 0) {
        sm->structs = ARENA_NEW_ARRAY(arena, SemaStruct, n_structs);
    }
    if (n_enums > 0) {
        sm->enums = ARENA_NEW_ARRAY(arena, SemaEnum, n_enums);
    }
    if (n_traits > 0) {
        sm->traits = ARENA_NEW_ARRAY(arena, SemaTrait, n_traits);
    }
    if (n_trait_impls > 0) {
        sm->trait_impls = ARENA_NEW_ARRAY(arena, SemaTraitImpl, n_trait_impls);
    }
    if (n_consts > 0) {
        sm->consts = ARENA_NEW_ARRAY(arena, SemaConst, n_consts);
    }
    if (n_fns > 0) {
        sm->fns = ARENA_NEW_ARRAY(arena, SemaFn, n_fns);
    }

    /* Pass 0: register all struct, enum, and trait names. */
    for (size_t i = 0; i < mod->item_count; i++) {
        const AstItem *item = mod->items[i];
        if (item->kind == AST_ITEM_STRUCT ||
            item->kind == AST_ITEM_EXTERN_STRUCT) {
            if (type_name_exists(&ctx, item->name)) {
                diag_error(diags, "E0301", item->name_span,
                           "duplicate type '%s'",
                           interner_cstr(interner, item->name));
                continue;
            }
            uint32_t sid = (uint32_t)sm->struct_count++;
            SemaStruct *s = &sm->structs[sid];
            s->id = sid;
            s->ast = item;
            s->name = item->name;
            s->is_extern_c = (item->kind == AST_ITEM_EXTERN_STRUCT);
            s->owner_mod_id = item->owner_mod_id;
            s->lifetime_params = item->lifetime_params;
            s->lifetime_param_count = item->lifetime_param_count;
            Type t;
            memset(&t, 0, sizeof(t));
            t.kind = TY_STRUCT;
            t.def_id = sid;
            s->type_id = add_type(sm, t);
        } else if (item->kind == AST_ITEM_ENUM) {
            if (type_name_exists(&ctx, item->name)) {
                diag_error(diags, "E0301", item->name_span,
                           "duplicate type '%s'",
                           interner_cstr(interner, item->name));
                continue;
            }
            uint32_t eid = (uint32_t)sm->enum_count++;
            SemaEnum *e = &sm->enums[eid];
            e->id = eid;
            e->ast = item;
            e->name = item->name;
            Type t;
            memset(&t, 0, sizeof(t));
            t.kind = TY_ENUM;
            t.def_id = eid;
            e->type_id = add_type(sm, t);
        } else if (item->kind == AST_ITEM_TRAIT) {
            if (lookup_trait(&ctx, item->name) != NULL ||
                type_name_exists(&ctx, item->name)) {
                diag_error(diags, "E0301", item->name_span,
                           "duplicate trait '%s'",
                           interner_cstr(interner, item->name));
                continue;
            }
            uint32_t tid = (uint32_t)sm->trait_count++;
            SemaTrait *tr = &sm->traits[tid];
            tr->id = tid;
            tr->ast = item;
            tr->name = item->name;
            tr->method_count = item->method_count;
            if (item->method_count > 0) {
                tr->methods =
                    ARENA_NEW_ARRAY(arena, SemaTraitMethod, item->method_count);
                for (size_t m = 0; m < item->method_count; m++) {
                    const AstItem *tm = item->methods[m];
                    for (size_t prev = 0; prev < m; prev++) {
                        if (item->methods[prev]->name == tm->name) {
                            diag_error(diags, "E0301", tm->name_span,
                                       "duplicate method '%s' in trait '%s'",
                                       interner_cstr(interner, tm->name),
                                       interner_cstr(interner, tr->name));
                            break;
                        }
                    }
                    tr->methods[m].name = tm->name;
                    tr->methods[m].ast = tm;
                    tr->methods[m].param_count = tm->param_count;
                }
            }
        } else if (item->kind == AST_ITEM_TYPE_ALIAS) {
            if (lookup_trait(&ctx, item->name) != NULL ||
                type_name_exists(&ctx, item->name)) {
                diag_error(diags, "E0301", item->name_span,
                           "duplicate type '%s'",
                           interner_cstr(interner, item->name));
                continue;
            }
            SemaTypeAlias *ta = &ctx.type_aliases[ctx.type_alias_count++];
            ta->ast = item;
            ta->name = item->name;
            ta->resolved = TYPE_ERROR;
            ta->state = 0;
        }
    }

    /* Pass 0b: resolve all type aliases (detecting cycles and unknown targets) */
    for (size_t i = 0; i < ctx.type_alias_count; i++) {
        (void)resolve_type_alias(&ctx, &ctx.type_aliases[i]);
    }

    /* Pass 1a: resolve struct fields and enum variants. */
    for (size_t i = 0; i < sm->struct_count; i++) {
        SemaStruct *s = &sm->structs[i];
        const AstItem *item = s->ast;
        ctx.cur_lifetimes = s->lifetime_params;
        ctx.cur_lifetime_count = s->lifetime_param_count;
        ctx.cur_outer_lifetimes = NULL;
        ctx.cur_outer_lifetime_count = 0;
        ctx.in_struct_def = true;
        s->field_count = item->field_count;
        if (item->field_count > 0) {
            s->fields = ARENA_NEW_ARRAY(arena, SemaField, item->field_count);
            for (size_t f = 0; f < item->field_count; f++) {
                for (size_t prev = 0; prev < f; prev++) {
                    if (item->fields[prev].name == item->fields[f].name) {
                        diag_error(
                            diags, "E0301", item->fields[f].name_span,
                            "duplicate field '%s' in struct '%s'",
                            interner_cstr(interner, item->fields[f].name),
                            interner_cstr(interner, s->name));
                        break;
                    }
                }
                s->fields[f].name = item->fields[f].name;
                s->fields[f].type =
                    resolve_ast_type(&ctx, item->fields[f].type);
                s->fields[f].index = (uint32_t)f;
                s->fields[f].is_pub = item->fields[f].is_pub;
            }
        }
        ctx.cur_lifetimes = NULL;
        ctx.cur_lifetime_count = 0;
        ctx.in_struct_def = false;
    }

    for (size_t i = 0; i < sm->enum_count; i++) {
        SemaEnum *e = &sm->enums[i];
        const AstItem *item = e->ast;
        e->variant_count = item->variant_count;
        if (item->variant_count > 0) {
            e->variants =
                ARENA_NEW_ARRAY(arena, SemaVariant, item->variant_count);
            for (size_t v = 0; v < item->variant_count; v++) {
                const AstVariantDef *vd = &item->variants[v];
                for (size_t prev = 0; prev < v; prev++) {
                    if (item->variants[prev].name == vd->name) {
                        diag_error(diags, "E0301", vd->name_span,
                                   "duplicate variant '%s' in enum '%s'",
                                   interner_cstr(interner, vd->name),
                                   interner_cstr(interner, e->name));
                        break;
                    }
                }
                e->variants[v].name = vd->name;
                e->variants[v].tag = (uint32_t)v;
                e->variants[v].payload_count = vd->payload_count;
                if (vd->payload_count > 0) {
                    e->variants[v].payload_types =
                        ARENA_NEW_ARRAY(arena, TypeId, vd->payload_count);
                    for (size_t p = 0; p < vd->payload_count; p++) {
                        e->variants[v].payload_types[p] =
                            resolve_ast_type(&ctx, vd->payload_types[p]);
                    }
                }
            }
        }
    }

    /* Pass 1a-traits: resolve trait method receiver/param/return signatures */
    ctx.in_trait_def = true;
    for (size_t i = 0; i < sm->trait_count; i++) {
        SemaTrait *tr = &sm->traits[i];
        tr->is_object_safe = true;
        for (size_t m = 0; m < tr->method_count; m++) {
            SemaTraitMethod *tm = &tr->methods[m];
            const AstItem *mast = tm->ast;
            bool method_obj_safe = false;
            if (mast->param_count > 0) {
                tm->param_types =
                    ARENA_NEW_ARRAY(arena, TypeId, mast->param_count);
                const AstType *p0 = mast->params[0].type;
                if (p0 != NULL && p0->kind == AST_TYPE_REF &&
                    p0->as.ref.inner != NULL &&
                    p0->as.ref.inner->kind == AST_TYPE_NAMED &&
                    p0->as.ref.inner->as.named.name == ctx.sym_self_type) {
                    tm->has_self_ref = true;
                    tm->self_is_mut = p0->as.ref.is_mut;
                    tm->param_types[0] = TYPE_ERROR;
                    method_obj_safe = true;
                } else {
                    tm->has_self_ref = false;
                    tm->param_types[0] = resolve_ast_type(&ctx, p0);
                }
                for (size_t p = 1; p < mast->param_count; p++) {
                    tm->param_types[p] =
                        resolve_ast_type(&ctx, mast->params[p].type);
                    if (type_contains_self_placeholder(sm, tm->param_types[p],
                                                       0)) {
                        method_obj_safe = false;
                    }
                }
            }
            tm->ret_type = resolve_ast_type(&ctx, mast->ret_type);
            if (type_contains_self_placeholder(sm, tm->ret_type, 0)) {
                method_obj_safe = false;
            }
            tm->is_object_safe = method_obj_safe;
            if (!method_obj_safe) {
                tr->is_object_safe = false;
            }
        }
    }
    ctx.in_trait_def = false;

    /* Pass 1a-consts: register and type-check top-level `const` and `static` items. */
    for (size_t i = 0; i < mod->item_count; i++) {
        const AstItem *item = mod->items[i];
        if (item->kind != AST_ITEM_CONST && item->kind != AST_ITEM_STATIC) {
            continue;
        }
        if (lookup_const(&ctx, item->name) != NULL) {
            diag_error(diags, "E0301", item->name_span,
                       "duplicate constant/static '%s'",
                       interner_cstr(interner, item->name));
            continue;
        }
        uint32_t cid = (uint32_t)sm->const_count++;
        SemaConst *c = &sm->consts[cid];
        c->id = cid;
        c->ast = item;
        c->name = item->name;
        c->is_static = (item->kind == AST_ITEM_STATIC);
        c->is_mut = (item->kind == AST_ITEM_STATIC) && item->is_mut;
        c->type = resolve_ast_type(&ctx, item->ret_type);
        if (c->is_static && c->type != TYPE_ERROR) {
            (void)intern_ref_type(sm, false, c->type);
            if (c->is_mut) {
                (void)intern_ref_type(sm, true, c->type);
            }
        }
    }

    /* Pass 1b: register all top-level function, extern "C", and impl method signatures. */
    for (size_t i = 0; i < mod->item_count; i++) {
        const AstItem *item = mod->items[i];
        if (item->kind == AST_ITEM_IMPL) {
            SemaTrait *tr = NULL;
            if (item->trait_name != SYM_INVALID) {
                tr = lookup_trait(&ctx, item->trait_name);
                if (tr == NULL) {
                    diag_error(diags, "E0302", item->trait_name_span,
                               "undefined trait '%s'",
                               interner_cstr(interner, item->trait_name));
                    continue;
                }
            }
            SemaStruct *target_struct = NULL;
            SemaEnum *target_enum = NULL;
            TypeId target_type = TYPE_ERROR;
            if (item->target_type != NULL) {
                ctx.cur_lifetimes = item->lifetime_params;
                ctx.cur_lifetime_count = item->lifetime_param_count;
                target_type = resolve_ast_type(&ctx, item->target_type);
                ctx.cur_lifetimes = NULL;
                ctx.cur_lifetime_count = 0;
                const Type *tt = sema_get_type(sm, target_type);
                if (tt != NULL && tt->kind == TY_STRUCT) {
                    target_struct = &sm->structs[tt->def_id];
                } else if (tt != NULL && tt->kind == TY_ENUM) {
                    target_enum = &sm->enums[tt->def_id];
                }
            } else {
                target_type = lookup_impl_target_type(
                    &ctx, item->name, &target_struct, &target_enum);
            }
            const Type *resolved_tt = sema_get_type(sm, target_type);
            if (target_type == TYPE_ERROR || resolved_tt == NULL ||
                resolved_tt->kind == TY_DYN ||
                (tr == NULL && target_struct == NULL && target_enum == NULL &&
                 resolved_tt->kind != TY_OPTION &&
                 resolved_tt->kind != TY_RESULT &&
                 resolved_tt->kind != TY_REF &&
                 resolved_tt->kind != TY_ARRAY)) {
                if (item->target_type == NULL) {
                    diag_error(
                        diags, "E0302", item->name_span,
                        "impl target '%s' is not a declared struct or enum",
                        interner_cstr(interner, item->name));
                }
                continue;
            }

            SemaTraitImpl *timpl = NULL;
            bool *seen_trait_methods = NULL;
            if (tr != NULL) {
                if (sema_find_trait_impl(sm, tr->id, target_type) != NULL) {
                    char tbuf[64];
                    sema_type_name(sm, target_type, tbuf, sizeof(tbuf));
                    diag_error(diags, "E0301", item->span,
                               "duplicate implementation of trait '%s' for '%s'",
                               interner_cstr(interner, tr->name), tbuf);
                    continue;
                }
                timpl = &sm->trait_impls[sm->trait_impl_count++];
                timpl->trait_id = tr->id;
                timpl->target_type = target_type;
                timpl->method_count = tr->method_count;
                if (tr->method_count > 0) {
                    timpl->method_fn_ids =
                        ARENA_NEW_ARRAY(arena, uint32_t, tr->method_count);
                    seen_trait_methods =
                        ARENA_NEW_ARRAY(arena, bool, tr->method_count);
                }
            }

            ctx.cur_self_type = target_type;
            ctx.cur_outer_lifetimes = item->lifetime_params;
            ctx.cur_outer_lifetime_count = item->lifetime_param_count;
            const char *target_cname = NULL;
            char target_tbuf[128];
            if (target_struct != NULL) {
                target_cname = interner_cstr(interner, target_struct->name);
            } else if (target_enum != NULL) {
                target_cname = interner_cstr(interner, target_enum->name);
            } else {
                target_cname = sema_type_mangle(sm, target_type, target_tbuf,
                                                sizeof(target_tbuf));
            }
            for (size_t m = 0; m < item->method_count; m++) {
                const AstItem *method = item->methods[m];
                char mangled[256];
                (void)snprintf(mangled, sizeof(mangled), "%s__%s",
                               target_cname,
                               interner_cstr(interner, method->name));
                SymId msym = interner_intern_cstr(interner, mangled);
                if (lookup_fn(&ctx, msym) != NULL) {
                    if (tr != NULL) {
                        (void)snprintf(
                            mangled, sizeof(mangled), "%s__%s__%s",
                            target_cname,
                            interner_cstr(interner, tr->name),
                            interner_cstr(interner, method->name));
                        msym = interner_intern_cstr(interner, mangled);
                    }
                    if (lookup_fn(&ctx, msym) != NULL) {
                        char tbuf[64];
                        sema_type_name(sm, target_type, tbuf, sizeof(tbuf));
                        diag_error(diags, "E0301", method->name_span,
                                   "duplicate method '%s' on type '%s'",
                                   interner_cstr(interner, method->name), tbuf);
                        continue;
                    }
                }

                ctx.cur_lifetimes = method->lifetime_params;
                ctx.cur_lifetime_count = method->lifetime_param_count;

                SemaFn *fn = &sm->fns[sm->fn_count];
                fn->id = (uint32_t)sm->fn_count;
                fn->ast = method;
                fn->name = msym;
                fn->method_name = method->name;
                fn->is_extern = false;
                fn->is_unsafe = method->is_unsafe;
                fn->is_pub = method->is_pub;
                fn->is_trait_method = (tr != NULL);
                fn->owner_mod_id = method->owner_mod_id != 0
                                       ? method->owner_mod_id
                                       : item->owner_mod_id;
                fn->self_type = target_type;
                fn->lifetime_params = method->lifetime_params;
                fn->lifetime_param_count = method->lifetime_param_count;
                fn->param_count = method->param_count;
                if (method->param_count > 0) {
                    fn->param_types =
                        ARENA_NEW_ARRAY(arena, TypeId, method->param_count);
                    fn->param_var_ids =
                        ARENA_NEW_ARRAY(arena, uint32_t, method->param_count);
                    for (size_t p = 0; p < method->param_count; p++) {
                        fn->param_types[p] =
                            resolve_ast_type(&ctx, method->params[p].type);
                    }
                }
                fn->ret_type = resolve_ast_type(&ctx, method->ret_type);
                check_fn_lifetime_elision(&ctx, fn);
                sm->fn_count++;

                if (tr != NULL) {
                    size_t tm_idx = tr->method_count;
                    for (size_t ti = 0; ti < tr->method_count; ti++) {
                        if (tr->methods[ti].name == method->name) {
                            tm_idx = ti;
                            break;
                        }
                    }
                    if (tm_idx == tr->method_count) {
                        diag_error(diags, "E0308", method->name_span,
                                   "method '%s' is not a member of trait '%s'",
                                   interner_cstr(interner, method->name),
                                   interner_cstr(interner, tr->name));
                    } else if (seen_trait_methods[tm_idx]) {
                        diag_error(
                            diags, "E0301", method->name_span,
                            "duplicate method '%s' in impl of trait '%s'",
                            interner_cstr(interner, method->name),
                            interner_cstr(interner, tr->name));
                    } else {
                        const AstItem *tm_ast = tr->methods[tm_idx].ast;
                        seen_trait_methods[tm_idx] = true;
                        timpl->method_fn_ids[tm_idx] = fn->id;
                        if (fn->param_count != tm_ast->param_count) {
                            diag_error(
                                diags, "E0306", method->name_span,
                                "method '%s' has %zu parameter(s), but trait "
                                "'%s' requires %zu",
                                interner_cstr(interner, method->name),
                                fn->param_count,
                                interner_cstr(interner, tr->name),
                                tm_ast->param_count);
                        } else {
                            for (size_t p = 0; p < tm_ast->param_count; p++) {
                                TypeId exp_p = resolve_ast_type(
                                    &ctx, tm_ast->params[p].type);
                                if (exp_p != TYPE_ERROR &&
                                    fn->param_types[p] != TYPE_ERROR &&
                                    fn->param_types[p] != exp_p) {
                                    report_type_mismatch(&ctx,
                                                         method->params[p].span,
                                                         exp_p,
                                                         fn->param_types[p]);
                                }
                            }
                        }
                        TypeId exp_ret =
                            resolve_ast_type(&ctx, tm_ast->ret_type);
                        if (exp_ret != TYPE_ERROR &&
                            fn->ret_type != TYPE_ERROR &&
                            fn->ret_type != exp_ret) {
                            report_type_mismatch(&ctx, method->ret_type->span,
                                                 exp_ret, fn->ret_type);
                        }
                    }
                } else if ((target_struct != NULL || target_enum != NULL) &&
                           method->name == ctx.sym_drop) {
                    TypeId expected_self =
                        intern_ref_type(sm, true, target_type);
                    if (fn->param_count != 1) {
                        diag_error(diags, "E0306", method->name_span,
                                   "drop method must take exactly 1 parameter "
                                   "'(self: &mut Self)'");
                    } else if (fn->param_types[0] != expected_self) {
                        report_type_mismatch(&ctx, method->params[0].span,
                                             expected_self, fn->param_types[0]);
                    }
                    if (fn->ret_type != TYPE_UNIT) {
                        report_type_mismatch(&ctx, method->ret_type->span,
                                             TYPE_UNIT, fn->ret_type);
                    }
                    if (target_struct != NULL) {
                        target_struct->has_drop = true;
                        target_struct->drop_fn_id = fn->id;
                    } else if (target_enum != NULL) {
                        target_enum->has_drop = true;
                        target_enum->drop_fn_id = fn->id;
                    }
                }
            }

            if (tr != NULL) {
                for (size_t ti = 0; ti < tr->method_count; ti++) {
                    if (!seen_trait_methods[ti]) {
                        diag_error(
                            diags, "E0308", item->span,
                            "missing method '%s' in implementation of trait "
                            "'%s' for '%s'",
                            interner_cstr(interner, tr->methods[ti].name),
                            interner_cstr(interner, tr->name),
                            interner_cstr(interner, item->name));
                    }
                }
            }

            ctx.cur_lifetimes = NULL;
            ctx.cur_lifetime_count = 0;
            ctx.cur_outer_lifetimes = NULL;
            ctx.cur_outer_lifetime_count = 0;
            ctx.cur_self_type = TYPE_ERROR;
            continue;
        }
        if (item->kind != AST_ITEM_FN && item->kind != AST_ITEM_EXTERN_FN) {
            continue;
        }
        if (lookup_fn(&ctx, item->name) != NULL) {
            diag_error(diags, "E0301", item->name_span,
                       "duplicate function '%s'",
                       interner_cstr(interner, item->name));
            continue;
        }

        ctx.cur_lifetimes = item->lifetime_params;
        ctx.cur_lifetime_count = item->lifetime_param_count;
        ctx.cur_outer_lifetimes = NULL;
        ctx.cur_outer_lifetime_count = 0;

        SemaFn *fn = &sm->fns[sm->fn_count];
        fn->id = (uint32_t)sm->fn_count;
        fn->ast = item;
        fn->name = item->name;
        fn->is_extern = (item->kind == AST_ITEM_EXTERN_FN);
        fn->is_unsafe = item->is_unsafe;
        fn->is_pub = item->is_pub;
        fn->is_trait_method = false;
        fn->owner_mod_id = item->owner_mod_id;
        fn->lifetime_params = item->lifetime_params;
        fn->lifetime_param_count = item->lifetime_param_count;
        fn->param_count = item->param_count;
        if (item->param_count > 0) {
            fn->param_types = ARENA_NEW_ARRAY(arena, TypeId, item->param_count);
            fn->param_var_ids =
                ARENA_NEW_ARRAY(arena, uint32_t, item->param_count);
            for (size_t p = 0; p < item->param_count; p++) {
                if (item->params[p].name != ctx.sym_underscore) {
                    for (size_t prev = 0; prev < p; prev++) {
                        if (item->params[prev].name == item->params[p].name) {
                            diag_error(diags, "E0301", item->params[p].name_span,
                                       "duplicate parameter '%s'",
                                       interner_cstr(interner,
                                                     item->params[p].name));
                            break;
                        }
                    }
                }
                fn->param_types[p] =
                    resolve_ast_type(&ctx, item->params[p].type);
            }
        }
        fn->ret_type = resolve_ast_type(&ctx, item->ret_type);
        check_fn_lifetime_elision(&ctx, fn);

        /* Validate entry point `fn main` signature in the root module. */
        if (!fn->is_extern && fn->self_type == TYPE_ERROR &&
            fn->owner_mod_id == 0) {
            const char *fname = interner_cstr(interner, fn->name);
            if (fname != NULL && strcmp(fname, "main") == 0) {
                if (fn->lifetime_param_count > 0) {
                    diag_error(diags, "E0310", item->name_span,
                               "'main' cannot declare lifetime parameters");
                }
                if (fn->param_count != 0 && fn->param_count != 2) {
                    diag_error(diags, "E0306", item->name_span,
                               "'main' must take either 0 parameters or "
                               "'(argc: i32, argv: *const *const u8)'");
                } else if (fn->param_count == 2) {
                    if (fn->param_types[0] != TYPE_ERROR &&
                        fn->param_types[0] != TYPE_I32) {
                        diag_error(diags, "E0304", item->params[0].span,
                                   "first parameter of 'main' must have type "
                                   "'i32'");
                    }
                    bool argv_ok = (fn->param_types[1] == TYPE_ERROR);
                    if (!argv_ok) {
                        const Type *t1 = sema_get_type(sm, fn->param_types[1]);
                        if (t1 != NULL && t1->kind == TY_PTR &&
                            !t1->ptr_is_mut) {
                            const Type *t2 = sema_get_type(sm, t1->ptr_pointee);
                            if (t2 != NULL && t2->kind == TY_PTR &&
                                !t2->ptr_is_mut && t2->ptr_pointee == TYPE_U8) {
                                argv_ok = true;
                            }
                        }
                    }
                    if (!argv_ok) {
                        diag_error(diags, "E0304", item->params[1].span,
                                   "second parameter of 'main' must have type "
                                   "'*const *const u8'");
                    }
                }
                if (fn->ret_type != TYPE_ERROR && fn->ret_type != TYPE_UNIT &&
                    fn->ret_type != TYPE_I32) {
                    diag_error(diags, "E0304", item->name_span,
                               "'main' must return '()' or 'i32'");
                }
            }
        }

        ctx.cur_lifetimes = NULL;
        ctx.cur_lifetime_count = 0;
        sm->fn_count++;
    }

    /* Pass 1c: type-check top-level `const` / `static` initializers now that
     * all functions and impl methods are registered (for fn-ptr initializers). */
    for (size_t i = 0; i < sm->const_count; i++) {
        SemaConst *c = &sm->consts[i];
        const AstItem *item = c->ast;
        if (c->type != TYPE_ERROR && item != NULL && item->init_expr != NULL) {
            ctx.cur_mod_id = item->owner_mod_id;
            TypeId init_ty = check_expr(&ctx, item->init_expr, c->type);
            ctx.cur_mod_id = 0;
            if (init_ty != TYPE_ERROR && init_ty != c->type &&
                !fn_ptr_safe_coercible(sm, c->type, init_ty)) {
                report_type_mismatch(&ctx, item->init_expr->span, c->type,
                                     init_ty);
            }
        }
    }

    /* Pass 2: type-check each non-extern function body. */
    for (size_t i = 0; i < sm->fn_count; i++) {
        SemaFn *fn = &sm->fns[i];
        if (fn->is_extern || fn->ast->body == NULL) {
            continue;
        }
        ctx.cur_fn = fn;
        ctx.cur_mod_id = fn->owner_mod_id;
        ctx.cur_self_type = fn->self_type;
        ctx.cur_lifetimes = fn->lifetime_params;
        ctx.cur_lifetime_count = fn->lifetime_param_count;
        ctx.cur_outer_lifetimes = NULL;
        ctx.cur_outer_lifetime_count = 0;
        if (fn->self_type != TYPE_ERROR) {
            const Type *st = sema_get_type(sm, fn->self_type);
            if (st != NULL && st->kind == TY_STRUCT) {
                const SemaStruct *s = sema_get_struct(sm, st->def_id);
                if (s != NULL) {
                    ctx.cur_outer_lifetimes = s->lifetime_params;
                    ctx.cur_outer_lifetime_count = s->lifetime_param_count;
                }
            }
        }
        ctx.cur_scope = NULL;
        push_scope(&ctx);

        for (size_t p = 0; p < fn->param_count; p++) {
            const AstParam *param = &fn->ast->params[p];
            if (param->name == ctx.sym_underscore ||
                scope_lookup_local(ctx.cur_scope, param->name) == NULL) {
                fn->param_var_ids[p] =
                    scope_declare(&ctx, param->name, fn->param_types[p], false,
                                  param->name_span);
            }
        }

        ctx.unsafe_depth = fn->is_unsafe ? 1u : 0u;
        bool always_returns = check_block(&ctx, fn->ast->body, true);
        ctx.unsafe_depth = 0u;
        if (fn->ret_type != TYPE_UNIT && fn->ret_type != TYPE_ERROR &&
            !always_returns) {
            diag_error(diags, "E0307", fn->ast->name_span,
                       "function '%s' does not return a value on all paths",
                       interner_cstr(interner, fn->name));
        }

        pop_scope(&ctx);
        ctx.cur_fn = NULL;
        ctx.cur_mod_id = 0;
        ctx.cur_self_type = TYPE_ERROR;
        ctx.cur_lifetimes = NULL;
        ctx.cur_lifetime_count = 0;
        ctx.cur_outer_lifetimes = NULL;
        ctx.cur_outer_lifetime_count = 0;
    }

    return sm;
}

TypeId sema_find_ref_type(const SemaModule *sema, bool is_mut, TypeId inner) {
    if (sema == NULL) {
        return TYPE_ERROR;
    }
    for (size_t i = 0; i < sema->type_count; i++) {
        const Type *t = &sema->types[i];
        if (t->kind == TY_REF && t->ref_is_mut == is_mut &&
            t->ref_inner == inner) {
            return (TypeId)i;
        }
    }
    return TYPE_ERROR;
}

TypeId sema_expr_type(const SemaModule *sema, const AstExpr *expr) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    return e != NULL ? e->type : TYPE_ERROR;
}

bool sema_expr_var(const SemaModule *sema, const AstExpr *expr,
                   uint32_t *out_var_id) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 1) {
        if (out_var_id != NULL) {
            *out_var_id = e->ref_id;
        }
        return true;
    }
    return false;
}

bool sema_expr_fn(const SemaModule *sema, const AstExpr *expr,
                  uint32_t *out_fn_id) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 2) {
        if (out_fn_id != NULL) {
            *out_fn_id = e->ref_id;
        }
        return true;
    }
    return false;
}

bool sema_expr_field(const SemaModule *sema, const AstExpr *expr,
                     uint32_t *out_struct_id, uint32_t *out_field_idx,
                     bool *out_auto_deref) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 3) {
        if (out_struct_id != NULL) {
            *out_struct_id = e->ref_id;
        }
        if (out_field_idx != NULL) {
            *out_field_idx = e->extra_id;
        }
        if (out_auto_deref != NULL) {
            *out_auto_deref = e->auto_deref;
        }
        return true;
    }
    return false;
}

bool sema_expr_variant(const SemaModule *sema, const AstExpr *expr,
                       uint32_t *out_enum_id, uint32_t *out_tag) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 4) {
        if (out_enum_id != NULL) {
            *out_enum_id = e->ref_id;
        }
        if (out_tag != NULL) {
            *out_tag = e->extra_id;
        }
        return true;
    }
    return false;
}

bool sema_type_is_npo_option(const SemaModule *sema, TypeId id) {
    const Type *t = sema_get_type(sema, id);
    if (t == NULL || t->kind != TY_OPTION) {
        return false;
    }
    const Type *inner = sema_get_type(sema, t->opt_inner);
    if (inner == NULL) {
        return false;
    }
    if (inner->kind == TY_FN_PTR) {
        return true;
    }
    if (inner->kind != TY_REF) {
        return false;
    }
    const Type *ref_target = sema_get_type(sema, inner->ref_inner);
    return ref_target == NULL ||
           (ref_target->kind != TY_DYN && ref_target->kind != TY_SLICE);
}

static bool type_needs_drop_rec(const SemaModule *sema, TypeId id, int depth) {
    if (depth > 32) {
        return false;
    }
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        return false;
    }
    switch (t->kind) {
    case TY_ERROR:
    case TY_UNIT:
    case TY_BOOL:
    case TY_I8:
    case TY_I16:
    case TY_I32:
    case TY_U8:
    case TY_U16:
    case TY_USIZE:
    case TY_ISIZE:
    case TY_U32:
    case TY_U64:
    case TY_I64:
    case TY_F32:
    case TY_F64:
    case TY_PTR:
    case TY_FN_PTR:
    case TY_REF:
        return false;
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        if (s == NULL) {
            return false;
        }
        if (s->has_drop) {
            return true;
        }
        for (size_t i = 0; i < s->field_count; i++) {
            if (type_needs_drop_rec(sema, s->fields[i].type, depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case TY_ENUM: {
        const SemaEnum *e = sema_get_enum(sema, t->def_id);
        if (e == NULL) {
            return false;
        }
        if (e->has_drop) {
            return true;
        }
        for (size_t v = 0; v < e->variant_count; v++) {
            for (size_t p = 0; p < e->variants[v].payload_count; p++) {
                if (type_needs_drop_rec(sema, e->variants[v].payload_types[p],
                                        depth + 1)) {
                    return true;
                }
            }
        }
        return false;
    }
    case TY_OPTION:
        if (sema_type_is_npo_option(sema, id)) {
            return false;
        }
        return type_needs_drop_rec(sema, t->opt_inner, depth + 1);
    case TY_RESULT:
        return type_needs_drop_rec(sema, t->res_ok, depth + 1) ||
               type_needs_drop_rec(sema, t->res_err, depth + 1);
    case TY_ARRAY:
        return t->array_len > 0 &&
               type_needs_drop_rec(sema, t->array_elem, depth + 1);
    case TY_SLICE:
    case TY_DYN:
    case TY_SELF_PARAM:
        return false;
    }
    return false;
}

bool sema_type_needs_drop(const SemaModule *sema, TypeId id) {
    return type_needs_drop_rec(sema, id, 0);
}

static bool type_is_copy_rec(const SemaModule *sema, TypeId id, int depth) {
    if (depth > 32) {
        return true;
    }
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        return true;
    }
    switch (t->kind) {
    case TY_ERROR:
    case TY_UNIT:
    case TY_BOOL:
    case TY_I8:
    case TY_I16:
    case TY_I32:
    case TY_U8:
    case TY_U16:
    case TY_USIZE:
    case TY_ISIZE:
    case TY_U32:
    case TY_U64:
    case TY_I64:
    case TY_F32:
    case TY_F64:
    case TY_PTR:
    case TY_FN_PTR:
    case TY_SELF_PARAM:
        return true;
    case TY_REF:
        /* Shared `&T` is Copy; mutable `&mut T` is move-only to prevent aliasing. */
        return !t->ref_is_mut;
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        if (s == NULL) {
            return true;
        }
        if (s->has_drop) {
            return false;
        }
        for (size_t i = 0; i < s->field_count; i++) {
            if (!type_is_copy_rec(sema, s->fields[i].type, depth + 1)) {
                return false;
            }
        }
        return true;
    }
    case TY_ENUM: {
        const SemaEnum *e = sema_get_enum(sema, t->def_id);
        if (e == NULL) {
            return true;
        }
        if (e->has_drop) {
            return false;
        }
        for (size_t v = 0; v < e->variant_count; v++) {
            for (size_t p = 0; p < e->variants[v].payload_count; p++) {
                if (!type_is_copy_rec(sema, e->variants[v].payload_types[p],
                                      depth + 1)) {
                    return false;
                }
            }
        }
        return true;
    }
    case TY_OPTION:
        return type_is_copy_rec(sema, t->opt_inner, depth + 1);
    case TY_RESULT:
        return type_is_copy_rec(sema, t->res_ok, depth + 1) &&
               type_is_copy_rec(sema, t->res_err, depth + 1);
    case TY_ARRAY:
        return type_is_copy_rec(sema, t->array_elem, depth + 1);
    case TY_SLICE:
    case TY_DYN:
        return false;
    }
    return true;
}

bool sema_type_is_copy(const SemaModule *sema, TypeId id) {
    return type_is_copy_rec(sema, id, 0);
}

bool sema_expr_option_ctor(const SemaModule *sema, const AstExpr *expr,
                           bool *out_is_some) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 6) {
        if (out_is_some != NULL) {
            *out_is_some = (e->extra_id != 0);
        }
        return true;
    }
    return false;
}

bool sema_expr_result_ctor(const SemaModule *sema, const AstExpr *expr,
                           bool *out_is_ok) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 7) {
        if (out_is_ok != NULL) {
            *out_is_ok = (e->extra_id == 0);
        }
        return true;
    }
    return false;
}

bool sema_expr_option_take(const SemaModule *sema, const AstExpr *expr,
                           bool *out_auto_deref) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 8) {
        if (out_auto_deref != NULL) {
            *out_auto_deref = e->auto_deref;
        }
        return true;
    }
    return false;
}

bool sema_expr_method_call(const SemaModule *sema, const AstExpr *expr,
                           uint32_t *out_fn_id, uint32_t *out_self_mode) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 9) {
        if (out_fn_id != NULL) {
            *out_fn_id = e->ref_id;
        }
        if (out_self_mode != NULL) {
            *out_self_mode = e->extra_id;
        }
        return true;
    }
    return false;
}

bool sema_expr_index(const SemaModule *sema, const AstExpr *expr,
                     bool *out_auto_deref) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 10) {
        if (out_auto_deref != NULL) {
            *out_auto_deref = e->auto_deref;
        }
        return true;
    }
    return false;
}

bool sema_expr_unsize(const SemaModule *sema, const AstExpr *expr,
                      TypeId *out_dst_ty, uint32_t *out_trait_id,
                      TypeId *out_src_inner) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->unsize_to != TYPE_ERROR) {
        if (out_dst_ty != NULL) {
            *out_dst_ty = e->unsize_to;
        }
        if (out_trait_id != NULL) {
            *out_trait_id = e->unsize_trait_id;
        }
        if (out_src_inner != NULL) {
            *out_src_inner = e->unsize_src_inner;
        }
        return true;
    }
    return false;
}

bool sema_expr_dyn_call(const SemaModule *sema, const AstExpr *expr,
                        uint32_t *out_trait_id, uint32_t *out_method_idx) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 11) {
        if (out_trait_id != NULL) {
            *out_trait_id = e->ref_id;
        }
        if (out_method_idx != NULL) {
            *out_method_idx = e->extra_id;
        }
        return true;
    }
    return false;
}

bool sema_expr_const(const SemaModule *sema, const AstExpr *expr,
                     uint32_t *out_const_id, bool *out_is_static) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && (e->ref_kind == 12 || e->ref_kind == 13)) {
        if (out_const_id != NULL) {
            *out_const_id = e->ref_id;
        }
        if (out_is_static != NULL) {
            *out_is_static = (e->ref_kind == 13);
        }
        return true;
    }
    return false;
}

bool sema_expr_subslice(const SemaModule *sema, const AstExpr *expr,
                        bool *out_dst_is_mut, bool *out_base_is_slice) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 14) {
        if (out_dst_is_mut != NULL) {
            *out_dst_is_mut = (e->extra_id & 1u) != 0;
        }
        if (out_base_is_slice != NULL) {
            *out_base_is_slice = (e->extra_id & 2u) != 0;
        }
        return true;
    }
    return false;
}

bool sema_expr_slice_builtin(const SemaModule *sema, const AstExpr *expr,
                             uint32_t *out_op, bool *out_is_slice) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 15) {
        if (out_op != NULL) {
            *out_op = e->extra_id;
        }
        if (out_is_slice != NULL) {
            *out_is_slice = (e->ref_id != 0);
        }
        return true;
    }
    return false;
}

bool sema_expr_ptr_builtin(const SemaModule *sema, const AstExpr *expr,
                           uint32_t *out_op) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 16) {
        if (out_op != NULL) {
            *out_op = e->extra_id;
        }
        return true;
    }
    return false;
}

bool sema_expr_fn_val(const SemaModule *sema, const AstExpr *expr,
                      uint32_t *out_fn_id) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    if (e != NULL && e->ref_kind == 17) {
        if (out_fn_id != NULL) {
            *out_fn_id = e->ref_id;
        }
        return true;
    }
    return false;
}

bool sema_expr_indirect_call(const SemaModule *sema, const AstExpr *expr) {
    const SemaExprEntry *e = expr_map_get(sema, expr);
    return e != NULL && e->ref_kind == 18;
}

bool sema_pat_info(const SemaModule *sema, const AstPattern *pat,
                   uint32_t *out_tag, const uint32_t **out_var_ids,
                   size_t *out_count) {
    if (sema == NULL || pat == NULL || sema->pat_map_cap == 0) {
        return false;
    }
    size_t mask = sema->pat_map_cap - 1;
    size_t idx = ptr_hash(pat) & mask;
    while (sema->pat_map[idx].key != NULL) {
        if (sema->pat_map[idx].key == pat) {
            if (out_tag != NULL) {
                *out_tag = sema->pat_map[idx].tag;
            }
            if (out_var_ids != NULL) {
                *out_var_ids = sema->pat_map[idx].binding_var_ids;
            }
            if (out_count != NULL) {
                *out_count = sema->pat_map[idx].binding_count;
            }
            return true;
        }
        idx = (idx + 1) & mask;
    }
    return false;
}

bool sema_stmt_var(const SemaModule *sema, const AstStmt *stmt,
                   uint32_t *out_var_id) {
    if (sema == NULL || stmt == NULL || sema->stmt_map_cap == 0) {
        return false;
    }
    size_t mask = sema->stmt_map_cap - 1;
    size_t idx = ptr_hash(stmt) & mask;
    while (sema->stmt_map[idx].key != NULL) {
        if (sema->stmt_map[idx].key == stmt) {
            if (out_var_id != NULL) {
                *out_var_id = sema->stmt_map[idx].var_id;
            }
            return true;
        }
        idx = (idx + 1) & mask;
    }
    return false;
}
