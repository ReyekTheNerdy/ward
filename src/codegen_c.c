#include "ward/codegen_c.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct CWriter {
    char *buf;
    size_t cap;
    size_t len;
    const MirModule *mir;
} CWriter;

static void cw_init(CWriter *w, const MirModule *mir, char *buf, size_t cap) {
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->mir = mir;
    if (buf != NULL && cap > 0) {
        buf[0] = '\0';
    }
}

static void cw_putc(CWriter *w, char c) {
    if (w->buf != NULL && w->cap > 0 && w->len + 1 < w->cap) {
        w->buf[w->len] = c;
    }
    w->len++;
}

static void cw_puts(CWriter *w, const char *s) {
    if (s == NULL) {
        return;
    }
    size_t n = strlen(s);
    if (w->buf != NULL && w->cap > 0 && w->len + 1 < w->cap) {
        size_t avail = w->cap - 1 - w->len;
        size_t to_copy = n < avail ? n : avail;
        if (to_copy > 0) {
            memcpy(w->buf + w->len, s, to_copy);
        }
    }
    w->len += n;
}

static void cw_printf(CWriter *w, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);

    char *dst = NULL;
    size_t avail = 0;
    if (w->buf != NULL && w->cap > 0 && w->len < w->cap) {
        dst = w->buf + w->len;
        avail = w->cap - w->len;
    }
    int n = vsnprintf(dst, avail, fmt, args);
    va_end(args);
    if (n > 0) {
        w->len += (size_t)n;
    }
}

static bool type_is_dyn_ref(const SemaModule *sema, TypeId id,
                            uint32_t *out_trait_id, bool *out_is_mut) {
    const Type *t = sema_get_type(sema, id);
    if (t == NULL || t->kind != TY_REF) {
        return false;
    }
    const Type *in = sema_get_type(sema, t->ref_inner);
    if (in == NULL || in->kind != TY_DYN) {
        return false;
    }
    if (out_trait_id != NULL) {
        *out_trait_id = in->def_id;
    }
    if (out_is_mut != NULL) {
        *out_is_mut = t->ref_is_mut;
    }
    return true;
}

static bool type_is_slice_ref(const SemaModule *sema, TypeId id,
                              TypeId *out_elem_ty, bool *out_is_mut) {
    const Type *t = sema_get_type(sema, id);
    if (t == NULL || t->kind != TY_REF) {
        return false;
    }
    const Type *in = sema_get_type(sema, t->ref_inner);
    if (in == NULL || in->kind != TY_SLICE) {
        return false;
    }
    if (out_elem_ty != NULL) {
        *out_elem_ty = in->slice_elem;
    }
    if (out_is_mut != NULL) {
        *out_is_mut = t->ref_is_mut;
    }
    return true;
}

static bool type_ends_with_star(const SemaModule *sema, TypeId id) {
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        return false;
    }
    if (t->kind == TY_REF && (type_is_dyn_ref(sema, id, NULL, NULL) ||
                              type_is_slice_ref(sema, id, NULL, NULL))) {
        return false;
    }
    if (t->kind == TY_OPTION && sema_type_is_npo_option(sema, id)) {
        return type_ends_with_star(sema, t->opt_inner);
    }
    return t->kind == TY_PTR || t->kind == TY_REF;
}

static void emit_struct_c_name(CWriter *w, const SemaStruct *s) {
    const char *name = interner_cstr(w->mir->interner, s->name);
    if (s->is_extern_c) {
        cw_puts(w, name);
    } else {
        cw_printf(w, "ward_struct_%s", name);
    }
}

static void emit_enum_c_name(CWriter *w, const SemaEnum *e) {
    cw_printf(w, "ward_enum_%s", interner_cstr(w->mir->interner, e->name));
}

static void emit_type_mangled(CWriter *w, TypeId id) {
    const Type *t = sema_get_type(w->mir->sema, id);
    if (t == NULL) {
        cw_puts(w, "err");
        return;
    }
    switch (t->kind) {
    case TY_ERROR:
        cw_puts(w, "err");
        break;
    case TY_UNIT:
        cw_puts(w, "unit");
        break;
    case TY_BOOL:
        cw_puts(w, "bool");
        break;
    case TY_I8:
        cw_puts(w, "i8");
        break;
    case TY_I16:
        cw_puts(w, "i16");
        break;
    case TY_I32:
        cw_puts(w, "i32");
        break;
    case TY_U8:
        cw_puts(w, "u8");
        break;
    case TY_U16:
        cw_puts(w, "u16");
        break;
    case TY_USIZE:
        cw_puts(w, "usize");
        break;
    case TY_ISIZE:
        cw_puts(w, "isize");
        break;
    case TY_U32:
        cw_puts(w, "u32");
        break;
    case TY_U64:
        cw_puts(w, "u64");
        break;
    case TY_I64:
        cw_puts(w, "i64");
        break;
    case TY_F32:
        cw_puts(w, "f32");
        break;
    case TY_F64:
        cw_puts(w, "f64");
        break;
    case TY_PTR:
        cw_puts(w, t->ptr_is_mut ? "pmut_" : "pconst_");
        emit_type_mangled(w, t->ptr_pointee);
        break;
    case TY_REF:
        cw_puts(w, t->ref_is_mut ? "rmut_" : "ref_");
        emit_type_mangled(w, t->ref_inner);
        break;
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(w->mir->sema, t->def_id);
        cw_printf(w, "s_%s",
                  s != NULL ? interner_cstr(w->mir->interner, s->name) : "x");
        break;
    }
    case TY_ENUM: {
        const SemaEnum *e = sema_get_enum(w->mir->sema, t->def_id);
        cw_printf(w, "e_%s",
                  e != NULL ? interner_cstr(w->mir->interner, e->name) : "x");
        break;
    }
    case TY_OPTION:
        cw_puts(w, "opt_");
        emit_type_mangled(w, t->opt_inner);
        break;
    case TY_RESULT:
        cw_puts(w, "res_");
        emit_type_mangled(w, t->res_ok);
        cw_putc(w, '_');
        emit_type_mangled(w, t->res_err);
        break;
    case TY_ARRAY:
        cw_printf(w, "arr_%" PRIu64 "_", t->array_len);
        emit_type_mangled(w, t->array_elem);
        break;
    case TY_SLICE:
        cw_puts(w, "slice_");
        emit_type_mangled(w, t->slice_elem);
        break;
    case TY_DYN: {
        const SemaTrait *tr = sema_get_trait(w->mir->sema, t->def_id);
        cw_printf(w, "dyn_%s",
                  tr != NULL ? interner_cstr(w->mir->interner, tr->name) : "x");
        break;
    }
    case TY_FN_PTR:
        cw_printf(w, "fn_%" PRIu32, id);
        break;
    case TY_SELF_PARAM:
        cw_puts(w, "self");
        break;
    }
}

static void emit_array_c_name(CWriter *w, TypeId arr_tid) {
    const Type *t = sema_get_type(w->mir->sema, arr_tid);
    cw_printf(w, "ward_arr_%" PRIu64 "_", t->array_len);
    emit_type_mangled(w, t->array_elem);
    cw_puts(w, "_t");
}

static void emit_slice_c_name(CWriter *w, TypeId elem_ty, bool is_mut) {
    cw_puts(w, "ward_slice_");
    emit_type_mangled(w, elem_ty);
    cw_puts(w, is_mut ? "_mut_t" : "_ref_t");
}

static void emit_option_c_name(CWriter *w, TypeId opt_tid) {
    const Type *t = sema_get_type(w->mir->sema, opt_tid);
    cw_puts(w, "ward_opt_");
    emit_type_mangled(w, t->opt_inner);
    cw_puts(w, "_t");
}

static void emit_result_c_name(CWriter *w, TypeId res_tid) {
    const Type *t = sema_get_type(w->mir->sema, res_tid);
    cw_puts(w, "ward_res_");
    emit_type_mangled(w, t->res_ok);
    cw_putc(w, '_');
    emit_type_mangled(w, t->res_err);
    cw_puts(w, "_t");
}

static void emit_c_type(CWriter *w, TypeId id, bool is_return) {
    const Type *t = sema_get_type(w->mir->sema, id);
    if (t == NULL) {
        cw_puts(w, "void");
        return;
    }
    switch (t->kind) {
    case TY_ERROR:
    case TY_UNIT:
        cw_puts(w, is_return ? "void" : "ward_unit_t");
        break;
    case TY_BOOL:
        cw_puts(w, "bool");
        break;
    case TY_I8:
        cw_puts(w, "int8_t");
        break;
    case TY_I16:
        cw_puts(w, "int16_t");
        break;
    case TY_I32:
        cw_puts(w, "int32_t");
        break;
    case TY_U8:
        cw_puts(w, "uint8_t");
        break;
    case TY_U16:
        cw_puts(w, "uint16_t");
        break;
    case TY_USIZE:
        cw_puts(w, "size_t");
        break;
    case TY_ISIZE:
        cw_puts(w, "ptrdiff_t");
        break;
    case TY_U32:
        cw_puts(w, "uint32_t");
        break;
    case TY_U64:
        cw_puts(w, "uint64_t");
        break;
    case TY_I64:
        cw_puts(w, "int64_t");
        break;
    case TY_F32:
        cw_puts(w, "float");
        break;
    case TY_F64:
        cw_puts(w, "double");
        break;
    case TY_PTR:
        if (type_ends_with_star(w->mir->sema, t->ptr_pointee)) {
            emit_c_type(w, t->ptr_pointee, false);
            cw_puts(w, t->ptr_is_mut ? "*" : "const *");
        } else {
            if (!t->ptr_is_mut) {
                cw_puts(w, "const ");
            }
            emit_c_type(w, t->ptr_pointee, false);
            cw_puts(w, " *");
        }
        break;
    case TY_REF: {
        uint32_t trait_id = 0;
        TypeId slice_elem = TYPE_ERROR;
        bool is_mut = false;
        if (type_is_dyn_ref(w->mir->sema, id, &trait_id, &is_mut)) {
            const SemaTrait *tr = sema_get_trait(w->mir->sema, trait_id);
            cw_printf(w, "ward_dyn_%s_%s_t",
                      tr != NULL ? interner_cstr(w->mir->interner, tr->name)
                                 : "x",
                      is_mut ? "mut" : "ref");
            break;
        }
        if (type_is_slice_ref(w->mir->sema, id, &slice_elem, &is_mut)) {
            emit_slice_c_name(w, slice_elem, is_mut);
            break;
        }
        if (type_ends_with_star(w->mir->sema, t->ref_inner)) {
            emit_c_type(w, t->ref_inner, false);
            cw_puts(w, t->ref_is_mut ? "*" : "const *");
        } else {
            if (!t->ref_is_mut) {
                cw_puts(w, "const ");
            }
            emit_c_type(w, t->ref_inner, false);
            cw_puts(w, " *");
        }
        break;
    }
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(w->mir->sema, t->def_id);
        if (s != NULL) {
            emit_struct_c_name(w, s);
        } else {
            cw_puts(w, "ward_unit_t");
        }
        break;
    }
    case TY_ENUM: {
        const SemaEnum *e = sema_get_enum(w->mir->sema, t->def_id);
        if (e != NULL) {
            emit_enum_c_name(w, e);
        } else {
            cw_puts(w, "ward_unit_t");
        }
        break;
    }
    case TY_OPTION:
        if (sema_type_is_npo_option(w->mir->sema, id)) {
            emit_c_type(w, t->opt_inner, false);
        } else {
            emit_option_c_name(w, id);
        }
        break;
    case TY_RESULT:
        emit_result_c_name(w, id);
        break;
    case TY_ARRAY:
        emit_array_c_name(w, id);
        break;
    case TY_SLICE:
    case TY_DYN:
    case TY_SELF_PARAM:
        cw_puts(w, "void");
        break;
    case TY_FN_PTR:
        cw_printf(w, "ward_fn_%" PRIu32 "_t", id);
        break;
    }
}

static void emit_c_named_decl(CWriter *w, TypeId id, const char *name) {
    emit_c_type(w, id, false);
    if (!type_ends_with_star(w->mir->sema, id)) {
        cw_putc(w, ' ');
    }
    cw_puts(w, name);
}

static void emit_c_decl(CWriter *w, TypeId id, MirLocalId local_id) {
    char name[32];
    (void)snprintf(name, sizeof(name), "_%" PRIu32, local_id);
    emit_c_named_decl(w, id, name);
}

static void emit_c_zero_init(CWriter *w, TypeId id) {
    const Type *t = sema_get_type(w->mir->sema, id);
    if (t == NULL) {
        cw_puts(w, "0");
        return;
    }
    switch (t->kind) {
    case TY_UNIT:
    case TY_ERROR:
    case TY_STRUCT:
    case TY_ENUM:
    case TY_RESULT:
    case TY_ARRAY:
    case TY_SLICE:
    case TY_DYN:
        cw_puts(w, "{0}");
        break;
    case TY_OPTION:
        cw_puts(w, sema_type_is_npo_option(w->mir->sema, id) ? "NULL" : "{0}");
        break;
    case TY_BOOL:
        cw_puts(w, "false");
        break;
    case TY_F32:
        cw_puts(w, "0.0f");
        break;
    case TY_F64:
        cw_puts(w, "0.0");
        break;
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
    case TY_PTR:
    case TY_REF:
        cw_puts(w, (type_is_dyn_ref(w->mir->sema, id, NULL, NULL) ||
                    type_is_slice_ref(w->mir->sema, id, NULL, NULL))
                       ? "{0}"
                       : "0");
        break;
    case TY_FN_PTR:
        cw_puts(w, "NULL");
        break;
    case TY_SELF_PARAM:
        cw_puts(w, "0");
        break;
    }
}

static bool variant_has_non_zst_payload(const SemaModule *sema,
                                        const SemaVariant *v) {
    for (size_t i = 0; i < v->payload_count; i++) {
        if (!sema_type_is_zst(sema, v->payload_types[i])) {
            return true;
        }
    }
    return false;
}

static bool enum_has_payload(const SemaModule *sema, const SemaEnum *e) {
    for (size_t i = 0; i < e->variant_count; i++) {
        if (variant_has_non_zst_payload(sema, &e->variants[i])) {
            return true;
        }
    }
    return false;
}

static bool type_needs_c_struct_def(const SemaModule *sema, TypeId tid) {
    const Type *t = sema_get_type(sema, tid);
    if (t == NULL) {
        return false;
    }
    if (t->kind == TY_STRUCT || t->kind == TY_ENUM || t->kind == TY_RESULT ||
        t->kind == TY_ARRAY) {
        return true;
    }
    if (t->kind == TY_REF && type_is_slice_ref(sema, tid, NULL, NULL)) {
        return true;
    }
    if (t->kind == TY_OPTION && !sema_type_is_npo_option(sema, tid)) {
        return true;
    }
    return false;
}

static void emit_type_def_dfs(CWriter *w, const SemaModule *sema, TypeId tid,
                              uint8_t *vis) {
    if (tid >= sema->type_count || vis[tid] != 0) {
        return;
    }
    const Type *t = &sema->types[tid];
    if (t->kind == TY_FN_PTR) {
        vis[tid] = 1;
        for (size_t i = 0; i < t->fn_param_count; i++) {
            emit_type_def_dfs(w, sema, t->fn_params[i], vis);
        }
        emit_type_def_dfs(w, sema, t->fn_ret, vis);
        cw_puts(w, "typedef ");
        emit_c_type(w, t->fn_ret, true);
        if (!type_ends_with_star(sema, t->fn_ret)) {
            cw_putc(w, ' ');
        }
        cw_printf(w, "(*ward_fn_%" PRIu32 "_t)(", tid);
        if (t->fn_param_count == 0) {
            cw_puts(w, "void");
        } else {
            for (size_t i = 0; i < t->fn_param_count; i++) {
                if (i > 0) {
                    cw_puts(w, ", ");
                }
                emit_c_type(w, t->fn_params[i], false);
            }
        }
        cw_puts(w, ");\n\n");
        vis[tid] = 2;
        return;
    }
    if (t->kind == TY_OPTION && sema_type_is_npo_option(sema, tid)) {
        vis[tid] = 1;
        emit_type_def_dfs(w, sema, t->opt_inner, vis);
        vis[tid] = 2;
        return;
    }
    if (t->kind == TY_PTR) {
        vis[tid] = 1;
        const Type *pt = sema_get_type(sema, t->ptr_pointee);
        if (pt != NULL && pt->kind == TY_FN_PTR) {
            emit_type_def_dfs(w, sema, t->ptr_pointee, vis);
        }
        vis[tid] = 2;
        return;
    }
    if (t->kind == TY_REF && !type_is_slice_ref(sema, tid, NULL, NULL)) {
        vis[tid] = 1;
        const Type *rt = sema_get_type(sema, t->ref_inner);
        if (rt != NULL && rt->kind == TY_FN_PTR) {
            emit_type_def_dfs(w, sema, t->ref_inner, vis);
        }
        vis[tid] = 2;
        return;
    }
    if (!type_needs_c_struct_def(sema, tid)) {
        vis[tid] = 2;
        return;
    }
    vis[tid] = 1;

    switch (t->kind) {
    case TY_STRUCT: {
        const SemaStruct *s = &sema->structs[t->def_id];
        for (size_t i = 0; i < s->field_count; i++) {
            if (!s->is_extern_c && sema_type_is_zst(sema, s->fields[i].type)) {
                continue;
            }
            emit_type_def_dfs(w, sema, s->fields[i].type, vis);
        }

        cw_puts(w, "typedef struct ");
        emit_struct_c_name(w, s);
        cw_puts(w, " {\n");
        size_t emitted = 0;
        for (size_t i = 0; i < s->field_count; i++) {
            if (!s->is_extern_c && sema_type_is_zst(sema, s->fields[i].type)) {
                continue;
            }
            cw_puts(w, "    ");
            emit_c_named_decl(
                w, s->fields[i].type,
                interner_cstr(w->mir->interner, s->fields[i].name));
            cw_puts(w, ";\n");
            emitted++;
        }
        if (emitted == 0) {
            cw_puts(w, "    uint8_t _zst;\n");
        }
        cw_puts(w, "} ");
        emit_struct_c_name(w, s);
        cw_puts(w, ";\n\n");
        break;
    }
    case TY_ENUM: {
        const SemaEnum *e = &sema->enums[t->def_id];
        for (size_t v = 0; v < e->variant_count; v++) {
            for (size_t p = 0; p < e->variants[v].payload_count; p++) {
                TypeId pty = e->variants[v].payload_types[p];
                if (!sema_type_is_zst(sema, pty)) {
                    emit_type_def_dfs(w, sema, pty, vis);
                }
            }
        }

        cw_puts(w, "typedef struct ");
        emit_enum_c_name(w, e);
        cw_puts(w, " {\n");
        cw_puts(w, "    uint32_t tag;\n");
        if (enum_has_payload(sema, e)) {
            cw_puts(w, "    union {\n");
            for (size_t v = 0; v < e->variant_count; v++) {
                const SemaVariant *var = &e->variants[v];
                if (!variant_has_non_zst_payload(sema, var)) {
                    continue;
                }
                cw_puts(w, "        struct { ");
                for (size_t p = 0; p < var->payload_count; p++) {
                    TypeId pty = var->payload_types[p];
                    if (sema_type_is_zst(sema, pty)) {
                        continue;
                    }
                    char fname[32];
                    (void)snprintf(fname, sizeof(fname), "_%zu", p);
                    emit_c_named_decl(w, pty, fname);
                    cw_puts(w, "; ");
                }
                cw_printf(w, "} v%" PRIu32 ";\n", var->tag);
            }
            cw_puts(w, "    } data;\n");
        }
        cw_puts(w, "} ");
        emit_enum_c_name(w, e);
        cw_puts(w, ";\n\n");
        break;
    }
    case TY_OPTION: {
        bool inner_zst = sema_type_is_zst(sema, t->opt_inner);
        if (!inner_zst) {
            emit_type_def_dfs(w, sema, t->opt_inner, vis);
        }
        cw_puts(w, "typedef struct ");
        emit_option_c_name(w, tid);
        cw_puts(w, " {\n");
        cw_puts(w, "    bool is_some;\n");
        if (!inner_zst) {
            cw_puts(w, "    ");
            emit_c_named_decl(w, t->opt_inner, "value");
            cw_puts(w, ";\n");
        }
        cw_puts(w, "} ");
        emit_option_c_name(w, tid);
        cw_puts(w, ";\n\n");
        break;
    }
    case TY_RESULT: {
        bool ok_zst = sema_type_is_zst(sema, t->res_ok);
        bool err_zst = sema_type_is_zst(sema, t->res_err);
        if (!ok_zst) {
            emit_type_def_dfs(w, sema, t->res_ok, vis);
        }
        if (!err_zst) {
            emit_type_def_dfs(w, sema, t->res_err, vis);
        }
        cw_puts(w, "typedef struct ");
        emit_result_c_name(w, tid);
        cw_puts(w, " {\n");
        cw_puts(w, "    uint8_t tag;\n");
        if (!ok_zst && !err_zst) {
            cw_puts(w, "    union {\n");
            cw_puts(w, "        ");
            emit_c_named_decl(w, t->res_ok, "ok");
            cw_puts(w, ";\n");
            cw_puts(w, "        ");
            emit_c_named_decl(w, t->res_err, "err");
            cw_puts(w, ";\n");
            cw_puts(w, "    } data;\n");
        } else if (!ok_zst) {
            cw_puts(w, "    ");
            emit_c_named_decl(w, t->res_ok, "ok");
            cw_puts(w, ";\n");
        } else if (!err_zst) {
            cw_puts(w, "    ");
            emit_c_named_decl(w, t->res_err, "err");
            cw_puts(w, ";\n");
        }
        cw_puts(w, "} ");
        emit_result_c_name(w, tid);
        cw_puts(w, ";\n\n");
        break;
    }
    case TY_ARRAY: {
        bool elem_zst = sema_type_is_zst(sema, t->array_elem);
        if (!elem_zst) {
            emit_type_def_dfs(w, sema, t->array_elem, vis);
        }
        cw_puts(w, "typedef struct ");
        emit_array_c_name(w, tid);
        cw_puts(w, " {\n");
        if (elem_zst || t->array_len == 0) {
            cw_puts(w, "    uint8_t _zst;\n");
        } else {
            cw_puts(w, "    ");
            emit_c_type(w, t->array_elem, false);
            if (!type_ends_with_star(sema, t->array_elem)) {
                cw_putc(w, ' ');
            }
            cw_printf(w, "data[%" PRIu64 "];\n", t->array_len);
        }
        cw_puts(w, "} ");
        emit_array_c_name(w, tid);
        cw_puts(w, ";\n\n");
        break;
    }
    case TY_REF: {
        TypeId elem_ty = TYPE_ERROR;
        bool is_mut = false;
        if (type_is_slice_ref(sema, tid, &elem_ty, &is_mut)) {
            cw_puts(w, "typedef struct ");
            emit_slice_c_name(w, elem_ty, is_mut);
            cw_puts(w, " {\n    ");
            if (!is_mut) {
                cw_puts(w, "const ");
            }
            emit_c_type(w, elem_ty, false);
            cw_puts(w, type_ends_with_star(sema, elem_ty) ? "*ptr;\n"
                                                          : " *ptr;\n");
            cw_puts(w, "    size_t len;\n} ");
            emit_slice_c_name(w, elem_ty, is_mut);
            cw_puts(w, ";\n\n");
        }
        break;
    }
    default:
        break;
    }

    vis[tid] = 2;
}

static void emit_all_type_defs(CWriter *w) {
    const SemaModule *sema = w->mir->sema;
    bool any_struct = false;
    bool any_fn_ptr = false;

    for (size_t i = 0; i < sema->type_count; i++) {
        TypeId tid = (TypeId)i;
        const Type *t = sema_get_type(sema, tid);
        if (t != NULL && t->kind == TY_FN_PTR) {
            any_fn_ptr = true;
        }
        if (!type_needs_c_struct_def(sema, tid)) {
            continue;
        }
        cw_puts(w, "typedef struct ");
        emit_c_type(w, tid, false);
        cw_putc(w, ' ');
        emit_c_type(w, tid, false);
        cw_puts(w, ";\n");
        any_struct = true;
    }
    if (!any_struct && !any_fn_ptr) {
        return;
    }
    if (any_struct) {
        cw_putc(w, '\n');
    }

    uint8_t *vis = calloc(sema->type_count, 1);
    if (vis == NULL) {
        return;
    }
    for (size_t i = 0; i < sema->type_count; i++) {
        emit_type_def_dfs(w, sema, (TypeId)i, vis);
    }
    free(vis);
}

static void emit_vtable_target_mangle(CWriter *w, TypeId target_ty) {
    const Type *t = sema_get_type(w->mir->sema, target_ty);
    if (t != NULL && t->kind == TY_STRUCT) {
        const SemaStruct *s = sema_get_struct(w->mir->sema, t->def_id);
        if (s != NULL) {
            cw_puts(w, interner_cstr(w->mir->interner, s->name));
            return;
        }
    }
    if (t != NULL && t->kind == TY_ENUM) {
        const SemaEnum *e = sema_get_enum(w->mir->sema, t->def_id);
        if (e != NULL) {
            cw_puts(w, interner_cstr(w->mir->interner, e->name));
            return;
        }
    }
    emit_type_mangled(w, target_ty);
}

static void emit_all_trait_fat_ptr_types(CWriter *w) {
    const SemaModule *sema = w->mir->sema;
    if (sema->trait_count == 0) {
        return;
    }
    for (size_t i = 0; i < sema->trait_count; i++) {
        const SemaTrait *tr = &sema->traits[i];
        if (!tr->is_object_safe) {
            continue;
        }
        const char *tname = interner_cstr(w->mir->interner, tr->name);
        cw_printf(w, "typedef struct ward_VTable_%s ward_VTable_%s;\n", tname,
                  tname);
        cw_printf(w, "typedef struct ward_dyn_%s_ref_t {\n", tname);
        cw_puts(w, "    const void *data;\n");
        cw_printf(w, "    const ward_VTable_%s *vtable;\n", tname);
        cw_printf(w, "} ward_dyn_%s_ref_t;\n\n", tname);

        cw_printf(w, "typedef struct ward_dyn_%s_mut_t {\n", tname);
        cw_puts(w, "    void *data;\n");
        cw_printf(w, "    const ward_VTable_%s *vtable;\n", tname);
        cw_printf(w, "} ward_dyn_%s_mut_t;\n\n", tname);
    }
}

static void emit_all_trait_vtable_types(CWriter *w) {
    const SemaModule *sema = w->mir->sema;
    if (sema->trait_count == 0) {
        return;
    }
    for (size_t i = 0; i < sema->trait_count; i++) {
        const SemaTrait *tr = &sema->traits[i];
        if (!tr->is_object_safe) {
            continue;
        }
        const char *tname = interner_cstr(w->mir->interner, tr->name);
        cw_printf(w, "struct ward_VTable_%s {\n", tname);
        cw_puts(w, "    size_t size;\n");
        cw_puts(w, "    size_t align;\n");
        cw_puts(w, "    void (*drop_in_place)(void *);\n");
        for (size_t m = 0; m < tr->method_count; m++) {
            const SemaTraitMethod *tm = &tr->methods[m];
            if (!tm->has_self_ref) {
                continue;
            }
            const char *mname = interner_cstr(w->mir->interner, tm->name);
            cw_puts(w, "    ");
            emit_c_type(w, tm->ret_type, true);
            if (!type_ends_with_star(sema, tm->ret_type)) {
                cw_putc(w, ' ');
            }
            cw_printf(w, "(*%s)(%svoid *", mname,
                      tm->self_is_mut ? "" : "const ");
            for (size_t p = 1; p < tm->param_count; p++) {
                cw_puts(w, ", ");
                emit_c_type(w, tm->param_types[p], false);
            }
            cw_puts(w, ");\n");
        }
        cw_puts(w, "};\n\n");
    }
}

static bool vtable_impl_is_used(const MirModule *mir, uint32_t trait_id,
                                TypeId target_type) {
    for (size_t f = 0; f < mir->fn_count; f++) {
        const MirFn *fn = &mir->fns[f];
        for (size_t b = 0; b < fn->block_count; b++) {
            const MirBlock *blk = &fn->blocks[b];
            for (size_t s = 0; s < blk->stmt_count; s++) {
                const MirStmt *st = &blk->stmts[s];
                if (st->kind == MIR_STMT_ASSIGN &&
                    st->rhs.kind == MIR_RVAL_UNSIZE &&
                    st->rhs.as.unsize.trait_id == trait_id &&
                    st->rhs.as.unsize.src_inner == target_type) {
                    return true;
                }
            }
        }
    }
    return false;
}

static void emit_used_vtable_instances(CWriter *w) {
    const SemaModule *sema = w->mir->sema;
    for (size_t i = 0; i < sema->trait_impl_count; i++) {
        const SemaTraitImpl *impl = &sema->trait_impls[i];
        if (!vtable_impl_is_used(w->mir, impl->trait_id, impl->target_type)) {
            continue;
        }
        const SemaTrait *tr = sema_get_trait(sema, impl->trait_id);
        if (tr == NULL) {
            continue;
        }
        const char *tname = interner_cstr(w->mir->interner, tr->name);
        const Type *target_t = sema_get_type(sema, impl->target_type);

        /* drop_in_place shim */
        cw_printf(w, "static void ward_vtable_drop_%s__", tname);
        emit_vtable_target_mangle(w, impl->target_type);
        cw_puts(w, "(void *_p) {\n");
        if (target_t != NULL && target_t->kind == TY_STRUCT) {
            const SemaStruct *s = sema_get_struct(sema, target_t->def_id);
            if (s != NULL && s->has_drop) {
                const MirFn *dfn = &w->mir->fns[s->drop_fn_id];
                cw_printf(w, "    ward_%s((",
                          interner_cstr(w->mir->interner, dfn->name));
                emit_c_type(w, impl->target_type, false);
                cw_puts(w, " *)_p);\n");
            } else {
                cw_puts(w, "    (void)_p;\n");
            }
        } else if (target_t != NULL && target_t->kind == TY_ENUM) {
            const SemaEnum *e = sema_get_enum(sema, target_t->def_id);
            if (e != NULL && e->has_drop) {
                const MirFn *dfn = &w->mir->fns[e->drop_fn_id];
                cw_printf(w, "    ward_%s((",
                          interner_cstr(w->mir->interner, dfn->name));
                emit_c_type(w, impl->target_type, false);
                cw_puts(w, " *)_p);\n");
            } else {
                cw_puts(w, "    (void)_p;\n");
            }
        } else {
            cw_puts(w, "    (void)_p;\n");
        }
        cw_puts(w, "}\n");

        /* Method thunks (type-safe void* -> concrete* casts for strict C11/UBSan) */
        for (size_t m = 0; m < tr->method_count; m++) {
            const SemaTraitMethod *tm = &tr->methods[m];
            if (!tm->has_self_ref) {
                continue;
            }
            const MirFn *mfn = &w->mir->fns[impl->method_fn_ids[m]];
            const char *mname = interner_cstr(w->mir->interner, tm->name);
            const char *fn_cname = interner_cstr(w->mir->interner, mfn->name);

            cw_puts(w, "static ");
            emit_c_type(w, tm->ret_type, true);
            if (!type_ends_with_star(sema, tm->ret_type)) {
                cw_putc(w, ' ');
            }
            cw_printf(w, "ward_vtable_thunk_%s__", tname);
            emit_vtable_target_mangle(w, impl->target_type);
            cw_printf(w, "__%s(%svoid *_self", mname,
                      tm->self_is_mut ? "" : "const ");
            for (size_t p = 1; p < tm->param_count; p++) {
                cw_puts(w, ", ");
                char pname[32];
                (void)snprintf(pname, sizeof(pname), "_a%zu", p);
                emit_c_named_decl(w, tm->param_types[p], pname);
            }
            cw_puts(w, ") {\n    ");
            if (tm->ret_type != TYPE_UNIT) {
                cw_puts(w, "return ");
            }
            cw_printf(w, "ward_%s((%s", fn_cname,
                      tm->self_is_mut ? "" : "const ");
            emit_c_type(w, impl->target_type, false);
            cw_puts(w, " *)_self");
            for (size_t p = 1; p < tm->param_count; p++) {
                cw_printf(w, ", _a%zu", p);
            }
            cw_puts(w, ");\n}\n");
        }

        /* Static VTable instance */
        cw_printf(w, "static const ward_VTable_%s ward_vtable_%s__", tname,
                  tname);
        emit_vtable_target_mangle(w, impl->target_type);
        cw_puts(w, " = {\n");
        if (sema_type_is_zst(sema, impl->target_type)) {
            cw_puts(w, "    .size = 0,\n");
            cw_puts(w, "    .align = 1,\n");
        } else {
            cw_puts(w, "    .size = sizeof(");
            emit_c_type(w, impl->target_type, false);
            cw_puts(w, "),\n");
            cw_puts(w, "    .align = _Alignof(");
            emit_c_type(w, impl->target_type, false);
            cw_puts(w, "),\n");
        }
        cw_printf(w, "    .drop_in_place = ward_vtable_drop_%s__", tname);
        emit_vtable_target_mangle(w, impl->target_type);
        cw_puts(w, ",\n");
        for (size_t m = 0; m < tr->method_count; m++) {
            const SemaTraitMethod *tm = &tr->methods[m];
            if (!tm->has_self_ref) {
                continue;
            }
            const char *mname = interner_cstr(w->mir->interner, tm->name);
            cw_printf(w, "    .%s = ward_vtable_thunk_%s__", mname, tname);
            emit_vtable_target_mangle(w, impl->target_type);
            cw_printf(w, "__%s,\n", mname);
        }
        cw_puts(w, "};\n\n");
    }
}

static void emit_c_string(CWriter *w, SymId sym) {
    size_t slen = 0;
    const char *s = interner_get(w->mir->interner, sym, &slen);
    cw_puts(w, "(const uint8_t *)\"");
    if (s != NULL) {
        for (size_t i = 0; i < slen; i++) {
            unsigned char c = (unsigned char)s[i];
            switch (c) {
            case '\n':
                cw_puts(w, "\\n");
                break;
            case '\t':
                cw_puts(w, "\\t");
                break;
            case '\r':
                cw_puts(w, "\\r");
                break;
            case '\\':
                cw_puts(w, "\\\\");
                break;
            case '"':
                cw_puts(w, "\\\"");
                break;
            case '\0':
                if (i + 1 < slen && s[i + 1] >= '0' && s[i + 1] <= '7') {
                    cw_puts(w, "\\0\"\"");
                } else {
                    cw_puts(w, "\\0");
                }
                break;
            default:
                if (c >= 0x20 && c < 0x7f) {
                    cw_putc(w, (char)c);
                } else {
                    cw_printf(w, "\\x%02x", (unsigned int)c);
                }
                break;
            }
        }
    }
    cw_putc(w, '"');
}

static TypeId place_prefix_type(const MirFn *fn, const MirPlace *place,
                                size_t count) {
    if (count > 0) {
        return place->projs[count - 1].field_type;
    }
    if (place->local < fn->local_count) {
        return fn->locals[place->local].type;
    }
    return TYPE_ERROR;
}

static TypeId place_type(const MirFn *fn, const MirPlace *place) {
    return place_prefix_type(fn, place, place->proj_count);
}

static bool place_has_omitted_zst_field(const SemaModule *sema,
                                        const MirPlace *place) {
    for (size_t i = 0; i < place->proj_count; i++) {
        if ((place->projs[i].kind == MIR_PROJ_FIELD ||
             place->projs[i].kind == MIR_PROJ_PAYLOAD ||
             place->projs[i].kind == MIR_PROJ_INDEX) &&
            sema_type_is_zst(sema, place->projs[i].field_type)) {
            return true;
        }
    }
    return false;
}

static bool place_has_deref_proj(const MirPlace *place) {
    for (size_t i = 0; i < place->proj_count; i++) {
        if (place->projs[i].kind == MIR_PROJ_DEREF) {
            return true;
        }
    }
    return false;
}

static bool place_has_index_proj(const MirPlace *place) {
    for (size_t i = 0; i < place->proj_count; i++) {
        if (place->projs[i].kind == MIR_PROJ_INDEX) {
            return true;
        }
    }
    return false;
}

static void emit_place_prefix(CWriter *w, const MirFn *fn,
                              const MirPlace *place, size_t count);

static void emit_place_index_check_at(CWriter *w, const MirFn *fn,
                                      const MirPlace *place, size_t idx) {
    const MirProj *p = &place->projs[idx];
    if (idx >= 1 && place->projs[idx - 1].kind == MIR_PROJ_DEREF &&
        type_is_slice_ref(w->mir->sema, place_prefix_type(fn, place, idx - 1),
                          NULL, NULL)) {
        cw_printf(w, "(void)ward_bounds_check(_%" PRIu32 ", (", p->index_local);
        emit_place_prefix(w, fn, place, idx - 1);
        cw_puts(w, ").len)");
    } else {
        TypeId arr_ty = place_prefix_type(fn, place, idx);
        const Type *at = sema_get_type(w->mir->sema, arr_ty);
        uint64_t alen =
            (at != NULL && at->kind == TY_ARRAY) ? at->array_len : 0;
        cw_printf(w, "(void)ward_bounds_check(_%" PRIu32 ", (size_t)%" PRIu64 "ULL)",
                  p->index_local, alen);
    }
}

static void emit_place_bounds_checks_stmt(CWriter *w, const MirFn *fn,
                                          const MirPlace *place) {
    for (size_t i = 0; i < place->proj_count; i++) {
        if (place->projs[i].kind == MIR_PROJ_INDEX) {
            cw_puts(w, "    ");
            emit_place_index_check_at(w, fn, place, i);
            cw_puts(w, ";\n");
        }
    }
}

static void emit_place_bounds_checks_comma(CWriter *w, const MirFn *fn,
                                           const MirPlace *place) {
    for (size_t i = 0; i < place->proj_count; i++) {
        if (place->projs[i].kind == MIR_PROJ_INDEX) {
            emit_place_index_check_at(w, fn, place, i);
            cw_puts(w, ", ");
        }
    }
}

static void emit_place_prefix(CWriter *w, const MirFn *fn,
                              const MirPlace *place, size_t count) {
    if (count == 0) {
        cw_printf(w, "_%" PRIu32, place->local);
        return;
    }
    const MirProj *p = &place->projs[count - 1];
    if (p->kind == MIR_PROJ_DEREF) {
        cw_puts(w, "(*");
        emit_place_prefix(w, fn, place, count - 1);
        cw_putc(w, ')');
    } else if (p->kind == MIR_PROJ_PAYLOAD) {
        TypeId base_ty = place_prefix_type(fn, place, count - 1);
        const Type *bt = sema_get_type(w->mir->sema, base_ty);
        if (bt != NULL && bt->kind == TY_OPTION) {
            if (sema_type_is_npo_option(w->mir->sema, base_ty)) {
                emit_place_prefix(w, fn, place, count - 1);
            } else {
                emit_place_prefix(w, fn, place, count - 1);
                cw_puts(w, ".value");
            }
        } else if (bt != NULL && bt->kind == TY_RESULT) {
            bool ok_zst = sema_type_is_zst(w->mir->sema, bt->res_ok);
            bool err_zst = sema_type_is_zst(w->mir->sema, bt->res_err);
            emit_place_prefix(w, fn, place, count - 1);
            if (p->variant_tag == 0) {
                cw_puts(w, err_zst ? ".ok" : ".data.ok");
            } else {
                cw_puts(w, ok_zst ? ".err" : ".data.err");
            }
        } else {
            emit_place_prefix(w, fn, place, count - 1);
            cw_printf(w, ".data.v%" PRIu32 "._%" PRIu32, p->variant_tag,
                      p->field_idx);
        }
    } else if (p->kind == MIR_PROJ_INDEX) {
        if (count >= 2 && place->projs[count - 2].kind == MIR_PROJ_DEREF &&
            type_is_slice_ref(w->mir->sema,
                              place_prefix_type(fn, place, count - 2), NULL,
                              NULL)) {
            cw_putc(w, '(');
            emit_place_prefix(w, fn, place, count - 2);
            cw_printf(w, ").ptr[ward_bounds_check(_%" PRIu32 ", (",
                      p->index_local);
            emit_place_prefix(w, fn, place, count - 2);
            cw_puts(w, ").len)]");
        } else {
            TypeId arr_ty = place_prefix_type(fn, place, count - 1);
            const Type *at = sema_get_type(w->mir->sema, arr_ty);
            uint64_t alen =
                (at != NULL && at->kind == TY_ARRAY) ? at->array_len : 0;
            emit_place_prefix(w, fn, place, count - 1);
            cw_printf(w, ".data[ward_bounds_check(_%" PRIu32
                         ", (size_t)%" PRIu64 "ULL)]",
                      p->index_local, alen);
        }
    } else {
        emit_place_prefix(w, fn, place, count - 1);
        cw_putc(w, '.');
        cw_puts(w, interner_cstr(w->mir->interner, p->field_name));
    }
}

static void emit_place(CWriter *w, const MirFn *fn, const MirPlace *place) {
    emit_place_prefix(w, fn, place, place->proj_count);
}

static TypeId operand_type(const MirFn *fn, const MirOperand *op) {
    if (op->kind == MIR_OP_CONST) {
        return op->as.constant.type;
    }
    return place_type(fn, &op->as.place);
}

static void emit_operand(CWriter *w, const MirFn *fn, const MirOperand *op) {
    switch (op->kind) {
    case MIR_OP_COPY:
    case MIR_OP_MOVE: {
        TypeId pty = place_type(fn, &op->as.place);
        if (place_has_omitted_zst_field(w->mir->sema, &op->as.place) ||
            (sema_type_is_zst(w->mir->sema, pty) &&
             place_has_deref_proj(&op->as.place))) {
            bool has_idx = place_has_index_proj(&op->as.place);
            if (has_idx) {
                cw_putc(w, '(');
                emit_place_bounds_checks_comma(w, fn, &op->as.place);
            }
            cw_putc(w, '(');
            emit_c_type(w, pty, false);
            cw_puts(w, "){0}");
            if (has_idx) {
                cw_putc(w, ')');
            }
        } else {
            emit_place(w, fn, &op->as.place);
        }
        break;
    }
    case MIR_OP_CONST:
        switch (op->as.constant.kind) {
        case MIR_CONST_UNIT:
            cw_puts(w, "(ward_unit_t){0}");
            break;
        case MIR_CONST_BOOL:
            cw_puts(w, op->as.constant.as.bool_val ? "true" : "false");
            break;
        case MIR_CONST_INT:
            if (op->as.constant.type == TYPE_I8) {
                if (op->as.constant.as.int_val == -128LL) {
                    cw_puts(w, "((int8_t)(-127 - 1))");
                } else {
                    cw_printf(w, "(int8_t)%" PRId64, op->as.constant.as.int_val);
                }
            } else if (op->as.constant.type == TYPE_I16) {
                if (op->as.constant.as.int_val == -32768LL) {
                    cw_puts(w, "((int16_t)(-32767 - 1))");
                } else {
                    cw_printf(w, "(int16_t)%" PRId64,
                              op->as.constant.as.int_val);
                }
            } else if (op->as.constant.type == TYPE_U16) {
                cw_printf(w, "(uint16_t)%" PRIu64 "u",
                          (uint64_t)op->as.constant.as.int_val);
            } else if (op->as.constant.type == TYPE_I32 &&
                       op->as.constant.as.int_val == -2147483648LL) {
                cw_puts(w, "(-2147483647 - 1)");
            } else if (op->as.constant.type == TYPE_U8) {
                cw_printf(w, "(uint8_t)%" PRIu64 "u",
                          (uint64_t)op->as.constant.as.int_val);
            } else if (op->as.constant.type == TYPE_U32) {
                cw_printf(w, "%" PRIu64 "u",
                          (uint64_t)op->as.constant.as.int_val);
            } else if (op->as.constant.type == TYPE_U64) {
                cw_printf(w, "%" PRIu64 "ULL",
                          (uint64_t)op->as.constant.as.int_val);
            } else if (op->as.constant.type == TYPE_USIZE) {
                cw_printf(w, "(size_t)%" PRIu64 "ULL",
                          (uint64_t)op->as.constant.as.int_val);
            } else if (op->as.constant.type == TYPE_I64) {
                if (op->as.constant.as.int_val == INT64_MIN) {
                    cw_puts(w, "(-9223372036854775807LL - 1LL)");
                } else {
                    cw_printf(w, "%" PRId64 "LL", op->as.constant.as.int_val);
                }
            } else if (op->as.constant.type == TYPE_ISIZE) {
                if (op->as.constant.as.int_val == INT64_MIN) {
                    cw_puts(w, "(ptrdiff_t)(-9223372036854775807LL - 1LL)");
                } else {
                    cw_printf(w, "(ptrdiff_t)%" PRId64 "LL",
                              op->as.constant.as.int_val);
                }
            } else {
                cw_printf(w, "%" PRId64, op->as.constant.as.int_val);
            }
            break;
        case MIR_CONST_FLOAT: {
            char fbuf[64];
            (void)snprintf(fbuf, sizeof(fbuf), "%.17g",
                           op->as.constant.as.float_val);
            bool has_dot_or_exp = false;
            for (size_t fi = 0; fbuf[fi] != '\0'; fi++) {
                if (fbuf[fi] == '.' || fbuf[fi] == 'e' || fbuf[fi] == 'E') {
                    has_dot_or_exp = true;
                    break;
                }
            }
            bool is_neg = (fbuf[0] == '-');
            if (is_neg) {
                cw_putc(w, '(');
            }
            cw_puts(w, fbuf);
            if (!has_dot_or_exp) {
                cw_puts(w, ".0");
            }
            if (op->as.constant.type == TYPE_F32) {
                cw_putc(w, 'f');
            }
            if (is_neg) {
                cw_putc(w, ')');
            }
            break;
        }
        case MIR_CONST_STR:
            if (op->as.constant.type == TYPE_STR_REF) {
                size_t slen = 0;
                (void)interner_get(w->mir->interner,
                                   op->as.constant.as.str_sym, &slen);
                cw_puts(w, "(ward_slice_u8_ref_t){ .ptr = ");
                emit_c_string(w, op->as.constant.as.str_sym);
                cw_printf(w, ", .len = (size_t)%zuULL }", slen);
            } else {
                emit_c_string(w, op->as.constant.as.str_sym);
            }
            break;
        case MIR_CONST_NONE:
            if (sema_type_is_npo_option(w->mir->sema, op->as.constant.type)) {
                cw_puts(w, "NULL");
            } else {
                cw_putc(w, '(');
                emit_option_c_name(w, op->as.constant.type);
                cw_puts(w, "){ .is_some = false }");
            }
            break;
        case MIR_CONST_STATIC_REF:
            cw_printf(w, "(&ward_rodata_%" PRIu32 ")",
                      op->as.constant.as.rodata_id);
            break;
        case MIR_CONST_NAMED_STATIC_VAL:
            cw_printf(w, "ward_static_%s",
                      interner_cstr(w->mir->interner,
                                    op->as.constant.as.str_sym));
            break;
        case MIR_CONST_NAMED_STATIC_REF:
            cw_printf(w, "(&ward_static_%s)",
                      interner_cstr(w->mir->interner,
                                    op->as.constant.as.str_sym));
            break;
        case MIR_CONST_FN_PTR: {
            const MirFn *f = &w->mir->fns[op->as.constant.as.rodata_id];
            const char *fname = interner_cstr(w->mir->interner, f->name);
            if (f->is_extern) {
                cw_puts(w, fname);
            } else {
                cw_printf(w, "ward_%s", fname);
            }
            break;
        }
        }
        break;
    }
}

static const char *c_bin_op(MirBinOp op) {
    switch (op) {
    case MIR_BIN_ADD:
        return "+";
    case MIR_BIN_SUB:
        return "-";
    case MIR_BIN_MUL:
        return "*";
    case MIR_BIN_DIV:
        return "/";
    case MIR_BIN_MOD:
        return "%";
    case MIR_BIN_BITAND:
        return "&";
    case MIR_BIN_BITOR:
        return "|";
    case MIR_BIN_BITXOR:
        return "^";
    case MIR_BIN_SHL:
        return "<<";
    case MIR_BIN_SHR:
        return ">>";
    case MIR_BIN_EQ:
        return "==";
    case MIR_BIN_NE:
        return "!=";
    case MIR_BIN_LT:
        return "<";
    case MIR_BIN_LE:
        return "<=";
    case MIR_BIN_GT:
        return ">";
    case MIR_BIN_GE:
        return ">=";
    }
    return "+";
}

static void emit_fn_sig(CWriter *w, const MirFn *fn) {
    const char *name = interner_cstr(w->mir->interner, fn->name);
    if (fn->is_extern) {
        cw_puts(w, "extern ");
    } else {
        cw_puts(w, "static ");
    }

    emit_c_type(w, fn->ret_type, true);
    if (!type_ends_with_star(w->mir->sema, fn->ret_type)) {
        cw_putc(w, ' ');
    }
    if (!fn->is_extern) {
        cw_puts(w, "ward_");
    }
    cw_puts(w, name);
    cw_putc(w, '(');
    if (fn->param_count == 0) {
        cw_puts(w, "void");
    } else {
        for (size_t i = 0; i < fn->param_count; i++) {
            if (i > 0) {
                cw_puts(w, ", ");
            }
            emit_c_decl(w, fn->param_types[i], (MirLocalId)(i + 1));
        }
    }
    cw_putc(w, ')');
}

static bool operand_is_const_none(const MirOperand *op) {
    return op->kind == MIR_OP_CONST && op->as.constant.kind == MIR_CONST_NONE;
}

static void emit_stmt(CWriter *w, const MirFn *fn, const MirStmt *stmt) {
    if (stmt->kind == MIR_STMT_PTR_WRITE) {
        if (!sema_type_is_zst(w->mir->sema, stmt->ptr_write.elem_type)) {
            cw_puts(w, "    *(");
            emit_operand(w, fn, &stmt->ptr_write.ptr);
            cw_puts(w, ") = ");
            emit_operand(w, fn, &stmt->ptr_write.val);
            cw_puts(w, ";\n");
        }
        return;
    }
    if (stmt->kind != MIR_STMT_ASSIGN) {
        return;
    }
    if (stmt->lhs.proj_count == 0 && stmt->lhs.local == 0 &&
        fn->ret_type == TYPE_UNIT) {
        return;
    }
    TypeId lhs_ty = place_type(fn, &stmt->lhs);
    if (place_has_omitted_zst_field(w->mir->sema, &stmt->lhs) ||
        (sema_type_is_zst(w->mir->sema, lhs_ty) &&
         place_has_deref_proj(&stmt->lhs))) {
        emit_place_bounds_checks_stmt(w, fn, &stmt->lhs);
        if (stmt->rhs.kind == MIR_RVAL_USE &&
            (stmt->rhs.as.use_op.kind == MIR_OP_COPY ||
             stmt->rhs.as.use_op.kind == MIR_OP_MOVE)) {
            emit_place_bounds_checks_stmt(w, fn, &stmt->rhs.as.use_op.as.place);
        }
        return;
    }

    if (stmt->rhs.kind == MIR_RVAL_ARRAY_REPEAT) {
        if (sema_type_is_zst(w->mir->sema, lhs_ty)) {
            return;
        }
        cw_printf(w, "    for (size_t _wi = 0; _wi < %" PRIu64 "u; _wi++) { ",
                  stmt->rhs.as.array_repeat.len);
        emit_place(w, fn, &stmt->lhs);
        cw_puts(w, ".data[_wi] = ");
        emit_operand(w, fn, &stmt->rhs.as.array_repeat.elem);
        cw_puts(w, "; }\n");
        return;
    }

    if (stmt->rhs.kind == MIR_RVAL_OPTION_TAKE) {
        TypeId opt_ty = stmt->rhs.as.opt_take.opt_type;
        cw_puts(w, "    ");
        emit_place(w, fn, &stmt->lhs);
        cw_printf(w, " = (*_%" PRIu32 ");\n", stmt->rhs.as.opt_take.ref_local);
        cw_printf(w, "    (*_%" PRIu32 ") = ", stmt->rhs.as.opt_take.ref_local);
        if (sema_type_is_npo_option(w->mir->sema, opt_ty)) {
            cw_puts(w, "NULL;\n");
        } else {
            cw_putc(w, '(');
            emit_option_c_name(w, opt_ty);
            cw_puts(w, "){ .is_some = false };\n");
        }
        return;
    }

    if (stmt->rhs.kind == MIR_RVAL_SUBSLICE) {
        bool is_mut = stmt->rhs.as.subslice.dst_is_mut;
        TypeId elem_ty = stmt->rhs.as.subslice.elem_type;
        bool elem_zst = sema_type_is_zst(w->mir->sema, elem_ty);
        cw_puts(w, "    { size_t _ws = ");
        emit_operand(w, fn, &stmt->rhs.as.subslice.start);
        cw_puts(w, "; size_t _wlen = ");
        if (stmt->rhs.as.subslice.base_is_slice) {
            cw_putc(w, '(');
            emit_place(w, fn, &stmt->rhs.as.subslice.base);
            cw_puts(w, ").len");
        } else {
            cw_printf(w, "(size_t)%" PRIu64 "ULL",
                      stmt->rhs.as.subslice.array_len);
        }
        cw_puts(w, "; size_t _we = ");
        if (stmt->rhs.as.subslice.has_end) {
            emit_operand(w, fn, &stmt->rhs.as.subslice.end);
        } else {
            cw_puts(w, "_wlen");
        }
        cw_puts(w, "; ward_slice_check(_ws, _we, _wlen); ");
        emit_place(w, fn, &stmt->lhs);
        cw_puts(w, " = (");
        emit_slice_c_name(w, elem_ty, is_mut);
        cw_puts(w, "){ .ptr = ");
        if (stmt->rhs.as.subslice.base_is_slice) {
            if (elem_zst) {
                cw_putc(w, '(');
                emit_place(w, fn, &stmt->rhs.as.subslice.base);
                cw_puts(w, ").ptr");
            } else {
                cw_putc(w, '(');
                emit_place(w, fn, &stmt->rhs.as.subslice.base);
                cw_puts(w, ").ptr + _ws");
            }
        } else if (elem_zst || stmt->rhs.as.subslice.array_len == 0) {
            cw_puts(w, "(");
            if (!is_mut) {
                cw_puts(w, "const ");
            }
            emit_c_type(w, elem_ty, false);
            cw_puts(w, type_ends_with_star(w->mir->sema, elem_ty) ? "*)&("
                                                                  : " *)&(");
            emit_place(w, fn, &stmt->rhs.as.subslice.base);
            cw_putc(w, ')');
        } else {
            cw_putc(w, '(');
            emit_place(w, fn, &stmt->rhs.as.subslice.base);
            cw_puts(w, ").data + _ws");
        }
        cw_puts(w, ", .len = _we - _ws }; }\n");
        return;
    }

    cw_puts(w, "    ");
    emit_place(w, fn, &stmt->lhs);
    cw_puts(w, " = ");
    switch (stmt->rhs.kind) {
    case MIR_RVAL_USE:
        emit_operand(w, fn, &stmt->rhs.as.use_op);
        break;
    case MIR_RVAL_UNARY:
        if (stmt->rhs.as.unary.op == MIR_UN_NEG) {
            if (lhs_ty == TYPE_I8) {
                cw_puts(w, "((int8_t)(-");
                emit_operand(w, fn, &stmt->rhs.as.unary.operand);
                cw_puts(w, "))");
            } else if (lhs_ty == TYPE_I16) {
                cw_puts(w, "((int16_t)(-");
                emit_operand(w, fn, &stmt->rhs.as.unary.operand);
                cw_puts(w, "))");
            } else {
                cw_puts(w, "(-");
                emit_operand(w, fn, &stmt->rhs.as.unary.operand);
                cw_putc(w, ')');
            }
        } else if (stmt->rhs.as.unary.op == MIR_UN_BITNOT) {
            cw_puts(w, "((");
            emit_c_type(w, lhs_ty, false);
            cw_puts(w, ")(~");
            emit_operand(w, fn, &stmt->rhs.as.unary.operand);
            cw_puts(w, "))");
        } else {
            cw_puts(w, "(!");
            emit_operand(w, fn, &stmt->rhs.as.unary.operand);
            cw_putc(w, ')');
        }
        break;
    case MIR_RVAL_BINARY: {
        MirBinOp op = stmt->rhs.as.binary.op;
        const MirOperand *lop = &stmt->rhs.as.binary.lhs;
        const MirOperand *rop = &stmt->rhs.as.binary.rhs;
        TypeId op_ty = operand_type(fn, lop);
        const Type *ot = sema_get_type(w->mir->sema, op_ty);

        if (op_ty == TYPE_UNIT && (op == MIR_BIN_EQ || op == MIR_BIN_NE)) {
            cw_puts(w, op == MIR_BIN_EQ ? "true" : "false");
        } else if (ot != NULL && ot->kind == TY_ENUM &&
                   (op == MIR_BIN_EQ || op == MIR_BIN_NE)) {
            cw_putc(w, '(');
            emit_operand(w, fn, lop);
            cw_printf(w, ".tag %s ", c_bin_op(op));
            emit_operand(w, fn, rop);
            cw_puts(w, ".tag)");
        } else if (ot != NULL && ot->kind == TY_OPTION &&
                   !sema_type_is_npo_option(w->mir->sema, op_ty) &&
                   (op == MIR_BIN_EQ || op == MIR_BIN_NE)) {
            if (operand_is_const_none(rop)) {
                cw_puts(w, op == MIR_BIN_EQ ? "(!" : "(");
                emit_operand(w, fn, lop);
                cw_puts(w, ".is_some)");
            } else if (operand_is_const_none(lop)) {
                cw_puts(w, op == MIR_BIN_EQ ? "(!" : "(");
                emit_operand(w, fn, rop);
                cw_puts(w, ".is_some)");
            } else if (sema_type_is_zst(w->mir->sema, ot->opt_inner)) {
                cw_putc(w, '(');
                emit_operand(w, fn, lop);
                cw_printf(w, ".is_some %s ", c_bin_op(op));
                emit_operand(w, fn, rop);
                cw_puts(w, ".is_some)");
            } else {
                cw_puts(w, op == MIR_BIN_EQ ? "((" : "(!(");
                emit_operand(w, fn, lop);
                cw_puts(w, ".is_some == ");
                emit_operand(w, fn, rop);
                cw_puts(w, ".is_some) && (!");
                emit_operand(w, fn, lop);
                cw_puts(w, ".is_some || (");
                emit_operand(w, fn, lop);
                cw_puts(w, ".value == ");
                emit_operand(w, fn, rop);
                cw_puts(w, ".value)))");
            }
        } else if (op == MIR_BIN_SHL) {
            /* Perform left shift in unsigned width to avoid C11 signed shift UB */
            const char *unsigned_c = "uint32_t";
            if (lhs_ty == TYPE_U64 || lhs_ty == TYPE_I64) {
                unsigned_c = "uint64_t";
            } else if (lhs_ty == TYPE_USIZE || lhs_ty == TYPE_ISIZE) {
                unsigned_c = "size_t";
            }
            cw_puts(w, "((");
            emit_c_type(w, lhs_ty, false);
            cw_printf(w, ")(((%s)(", unsigned_c);
            emit_operand(w, fn, lop);
            cw_puts(w, ")) << (");
            emit_operand(w, fn, rop);
            cw_puts(w, ")))");
        } else {
            if (lhs_ty == TYPE_U8) {
                cw_puts(w, "(uint8_t)");
            } else if (lhs_ty == TYPE_I8) {
                cw_puts(w, "(int8_t)");
            } else if (lhs_ty == TYPE_I16) {
                cw_puts(w, "(int16_t)");
            } else if (lhs_ty == TYPE_U16) {
                cw_puts(w, "(uint16_t)");
            }
            cw_putc(w, '(');
            emit_operand(w, fn, lop);
            cw_printf(w, " %s ", c_bin_op(op));
            emit_operand(w, fn, rop);
            cw_putc(w, ')');
        }
        break;
    }
    case MIR_RVAL_REF: {
        const MirPlace *rplace = &stmt->rhs.as.ref.place;
        TypeId pty = place_type(fn, rplace);
        if (sema_type_is_zst(w->mir->sema, pty) && rplace->proj_count == 1 &&
            rplace->projs[0].kind == MIR_PROJ_DEREF) {
            cw_puts(w, "(");
            emit_c_type(w, lhs_ty, false);
            cw_puts(w, ")(");
            emit_place_prefix(w, fn, rplace, 0);
            cw_putc(w, ')');
        } else if (sema_type_is_zst(w->mir->sema, pty) &&
                   rplace->proj_count == 2 &&
                   rplace->projs[0].kind == MIR_PROJ_DEREF &&
                   rplace->projs[1].kind == MIR_PROJ_INDEX &&
                   type_is_slice_ref(w->mir->sema,
                                     place_prefix_type(fn, rplace, 0), NULL,
                                     NULL)) {
            cw_putc(w, '(');
            emit_place_index_check_at(w, fn, rplace, 1);
            cw_puts(w, ", (");
            emit_c_type(w, lhs_ty, false);
            cw_puts(w, ")(");
            emit_place_prefix(w, fn, rplace, 0);
            cw_puts(w, ").ptr)");
        } else if (place_has_omitted_zst_field(w->mir->sema, rplace)) {
            bool has_idx = place_has_index_proj(rplace);
            if (has_idx) {
                cw_putc(w, '(');
                emit_place_bounds_checks_comma(w, fn, rplace);
            }
            cw_puts(w, "(&(");
            emit_c_type(w, pty, false);
            cw_puts(w, "){0})");
            if (has_idx) {
                cw_putc(w, ')');
            }
        } else {
            cw_puts(w, "(&");
            emit_place(w, fn, rplace);
            cw_putc(w, ')');
        }
        break;
    }
    case MIR_RVAL_AGGREGATE:
        if (stmt->rhs.as.aggregate.kind == MIR_AGGR_STRUCT) {
            const SemaStruct *s =
                sema_get_struct(w->mir->sema, stmt->rhs.as.aggregate.def_id);
            cw_putc(w, '(');
            emit_struct_c_name(w, s);
            cw_puts(w, "){");
            size_t emitted = 0;
            for (size_t i = 0; i < stmt->rhs.as.aggregate.field_count; i++) {
                if (!s->is_extern_c &&
                    sema_type_is_zst(w->mir->sema, s->fields[i].type)) {
                    continue;
                }
                if (emitted > 0) {
                    cw_puts(w, ", ");
                }
                cw_printf(w, ".%s = ",
                          interner_cstr(w->mir->interner, s->fields[i].name));
                emit_operand(w, fn, &stmt->rhs.as.aggregate.fields[i]);
                emitted++;
            }
            if (emitted == 0) {
                cw_puts(w, "0");
            }
            cw_putc(w, '}');
        } else if (stmt->rhs.as.aggregate.kind == MIR_AGGR_OPTION) {
            TypeId opt_ty = stmt->rhs.as.aggregate.type;
            const Type *t = sema_get_type(w->mir->sema, opt_ty);
            if (sema_type_is_npo_option(w->mir->sema, opt_ty)) {
                if (stmt->rhs.as.aggregate.tag == 0) {
                    cw_puts(w, "NULL");
                } else {
                    emit_operand(w, fn, &stmt->rhs.as.aggregate.fields[0]);
                }
            } else if (stmt->rhs.as.aggregate.tag == 0) {
                cw_putc(w, '(');
                emit_option_c_name(w, opt_ty);
                cw_puts(w, "){ .is_some = false }");
            } else if (sema_type_is_zst(w->mir->sema, t->opt_inner)) {
                cw_putc(w, '(');
                emit_option_c_name(w, opt_ty);
                cw_puts(w, "){ .is_some = true }");
            } else {
                cw_putc(w, '(');
                emit_option_c_name(w, opt_ty);
                cw_puts(w, "){ .is_some = true, .value = ");
                emit_operand(w, fn, &stmt->rhs.as.aggregate.fields[0]);
                cw_puts(w, " }");
            }
        } else if (stmt->rhs.as.aggregate.kind == MIR_AGGR_RESULT) {
            TypeId res_ty = stmt->rhs.as.aggregate.type;
            const Type *t = sema_get_type(w->mir->sema, res_ty);
            bool ok_zst = sema_type_is_zst(w->mir->sema, t->res_ok);
            bool err_zst = sema_type_is_zst(w->mir->sema, t->res_err);
            uint32_t tag = stmt->rhs.as.aggregate.tag;

            cw_putc(w, '(');
            emit_result_c_name(w, res_ty);
            cw_printf(w, "){ .tag = %" PRIu32 "u", tag);
            if (tag == 0 && !ok_zst) {
                if (!err_zst) {
                    cw_puts(w, ", .data = { .ok = ");
                    emit_operand(w, fn, &stmt->rhs.as.aggregate.fields[0]);
                    cw_puts(w, " }");
                } else {
                    cw_puts(w, ", .ok = ");
                    emit_operand(w, fn, &stmt->rhs.as.aggregate.fields[0]);
                }
            } else if (tag == 1 && !err_zst) {
                if (!ok_zst) {
                    cw_puts(w, ", .data = { .err = ");
                    emit_operand(w, fn, &stmt->rhs.as.aggregate.fields[0]);
                    cw_puts(w, " }");
                } else {
                    cw_puts(w, ", .err = ");
                    emit_operand(w, fn, &stmt->rhs.as.aggregate.fields[0]);
                }
            }
            cw_puts(w, " }");
        } else if (stmt->rhs.as.aggregate.kind == MIR_AGGR_ARRAY) {
            TypeId arr_ty = stmt->rhs.as.aggregate.type;
            const Type *at = sema_get_type(w->mir->sema, arr_ty);
            cw_putc(w, '(');
            emit_array_c_name(w, arr_ty);
            if (stmt->rhs.as.aggregate.field_count == 0 || at == NULL ||
                sema_type_is_zst(w->mir->sema, at->array_elem)) {
                cw_puts(w, "){0}");
            } else {
                cw_puts(w, "){ .data = { ");
                for (size_t i = 0; i < stmt->rhs.as.aggregate.field_count; i++) {
                    if (i > 0) {
                        cw_puts(w, ", ");
                    }
                    emit_operand(w, fn, &stmt->rhs.as.aggregate.fields[i]);
                }
                cw_puts(w, " } }");
            }
        } else {
            const SemaEnum *e =
                sema_get_enum(w->mir->sema, stmt->rhs.as.aggregate.def_id);
            uint32_t tag = stmt->rhs.as.aggregate.tag;
            const SemaVariant *var = &e->variants[tag];
            cw_putc(w, '(');
            emit_enum_c_name(w, e);
            cw_printf(w, "){ .tag = %" PRIu32 "u", tag);
            if (variant_has_non_zst_payload(w->mir->sema, var)) {
                cw_printf(w, ", .data = { .v%" PRIu32 " = { ", tag);
                size_t emitted = 0;
                for (size_t i = 0; i < stmt->rhs.as.aggregate.field_count;
                     i++) {
                    if (sema_type_is_zst(w->mir->sema, var->payload_types[i])) {
                        continue;
                    }
                    if (emitted > 0) {
                        cw_puts(w, ", ");
                    }
                    cw_printf(w, "._%zu = ", i);
                    emit_operand(w, fn, &stmt->rhs.as.aggregate.fields[i]);
                    emitted++;
                }
                cw_puts(w, " } }");
            }
            cw_puts(w, " }");
        }
        break;
    case MIR_RVAL_DISCRIMINANT: {
        TypeId op_ty = operand_type(fn, &stmt->rhs.as.discr.operand);
        const Type *ot = sema_get_type(w->mir->sema, op_ty);
        if (ot != NULL && ot->kind == TY_OPTION) {
            if (sema_type_is_npo_option(w->mir->sema, op_ty)) {
                cw_putc(w, '(');
                emit_operand(w, fn, &stmt->rhs.as.discr.operand);
                cw_puts(w, " != NULL ? 1 : 0)");
            } else {
                cw_putc(w, '(');
                emit_operand(w, fn, &stmt->rhs.as.discr.operand);
                cw_puts(w, ".is_some ? 1 : 0)");
            }
        } else {
            cw_puts(w, "((int32_t)(");
            emit_operand(w, fn, &stmt->rhs.as.discr.operand);
            cw_puts(w, ".tag))");
        }
        break;
    }
    case MIR_RVAL_UNSIZE: {
        const SemaTrait *tr =
            sema_get_trait(w->mir->sema, stmt->rhs.as.unsize.trait_id);
        const char *tname =
            tr != NULL ? interner_cstr(w->mir->interner, tr->name) : "x";
        bool is_mut = stmt->rhs.as.unsize.dst_is_mut;
        cw_printf(w, "(ward_dyn_%s_%s_t){ .data = (%svoid *)", tname,
                  is_mut ? "mut" : "ref", is_mut ? "" : "const ");
        emit_operand(w, fn, &stmt->rhs.as.unsize.src);
        cw_printf(w, ", .vtable = &ward_vtable_%s__", tname);
        emit_vtable_target_mangle(w, stmt->rhs.as.unsize.src_inner);
        cw_puts(w, " }");
        break;
    }
    case MIR_RVAL_CAST: {
        const Type *st =
            sema_get_type(w->mir->sema, stmt->rhs.as.cast.src_type);
        const Type *dt =
            sema_get_type(w->mir->sema, stmt->rhs.as.cast.dst_type);
        bool ptr_int =
            (st != NULL && dt != NULL &&
             ((st->kind == TY_PTR && dt->kind != TY_PTR && dt->kind != TY_REF) ||
              (st->kind != TY_PTR && dt->kind == TY_PTR &&
               st->kind != TY_REF)));
        cw_puts(w, "((");
        emit_c_type(w, stmt->rhs.as.cast.dst_type, false);
        cw_puts(w, ")");
        if (ptr_int) {
            cw_puts(w, "(uintptr_t)");
        }
        cw_putc(w, '(');
        emit_operand(w, fn, &stmt->rhs.as.cast.operand);
        cw_puts(w, "))");
        break;
    }
    case MIR_RVAL_SLICE_FROM_ARRAY: {
        bool is_mut = stmt->rhs.as.slice_unsize.dst_is_mut;
        TypeId elem_ty = stmt->rhs.as.slice_unsize.elem_type;
        bool elem_zst = sema_type_is_zst(w->mir->sema, elem_ty);
        cw_putc(w, '(');
        emit_slice_c_name(w, elem_ty, is_mut);
        cw_puts(w, "){ .ptr = ");
        if (stmt->rhs.as.slice_unsize.from_slice) {
            cw_putc(w, '(');
            emit_operand(w, fn, &stmt->rhs.as.slice_unsize.src);
            cw_puts(w, ").ptr, .len = (");
            emit_operand(w, fn, &stmt->rhs.as.slice_unsize.src);
            cw_puts(w, ").len }");
        } else if (elem_zst || stmt->rhs.as.slice_unsize.array_len == 0) {
            cw_putc(w, '(');
            if (!is_mut) {
                cw_puts(w, "const ");
            }
            emit_c_type(w, elem_ty, false);
            cw_puts(w, type_ends_with_star(w->mir->sema, elem_ty) ? "*)("
                                                                  : " *)(");
            emit_operand(w, fn, &stmt->rhs.as.slice_unsize.src);
            cw_printf(w, "), .len = (size_t)%" PRIu64 "ULL }",
                      stmt->rhs.as.slice_unsize.array_len);
        } else {
            cw_putc(w, '(');
            emit_operand(w, fn, &stmt->rhs.as.slice_unsize.src);
            cw_printf(w, ")->data, .len = (size_t)%" PRIu64 "ULL }",
                      stmt->rhs.as.slice_unsize.array_len);
        }
        break;
    }
    case MIR_RVAL_SLICE_LEN:
        cw_putc(w, '(');
        emit_operand(w, fn, &stmt->rhs.as.slice_len.operand);
        cw_puts(w, ").len");
        break;
    case MIR_RVAL_SLICE_PTR:
        if (stmt->rhs.as.slice_ptr.is_slice) {
            cw_putc(w, '(');
            emit_place(w, fn, &stmt->rhs.as.slice_ptr.place);
            cw_puts(w, ").ptr");
        } else if (sema_type_is_zst(w->mir->sema,
                                    stmt->rhs.as.slice_ptr.elem_type)) {
            cw_putc(w, '(');
            if (!stmt->rhs.as.slice_ptr.is_mut) {
                cw_puts(w, "const ");
            }
            emit_c_type(w, stmt->rhs.as.slice_ptr.elem_type, false);
            cw_puts(w, type_ends_with_star(w->mir->sema,
                                           stmt->rhs.as.slice_ptr.elem_type)
                           ? "*)&("
                           : " *)&(");
            emit_place(w, fn, &stmt->rhs.as.slice_ptr.place);
            cw_putc(w, ')');
        } else {
            cw_putc(w, '(');
            emit_place(w, fn, &stmt->rhs.as.slice_ptr.place);
            cw_puts(w, ").data");
        }
        break;
    case MIR_RVAL_PTR_OFFSET:
        if (sema_type_is_zst(w->mir->sema, stmt->rhs.as.ptr_offset.elem_type)) {
            emit_operand(w, fn, &stmt->rhs.as.ptr_offset.ptr);
        } else {
            cw_puts(w, "((");
            emit_operand(w, fn, &stmt->rhs.as.ptr_offset.ptr);
            cw_puts(w, stmt->rhs.as.ptr_offset.is_sub ? ") - (" : ") + (");
            emit_operand(w, fn, &stmt->rhs.as.ptr_offset.offset);
            cw_puts(w, "))");
        }
        break;
    case MIR_RVAL_SLICE_FROM_RAW: {
        bool is_mut = stmt->rhs.as.slice_from_raw.dst_is_mut;
        TypeId elem_ty = stmt->rhs.as.slice_from_raw.elem_type;
        cw_putc(w, '(');
        emit_slice_c_name(w, elem_ty, is_mut);
        cw_puts(w, "){ .ptr = (");
        if (!is_mut) {
            cw_puts(w, "const ");
        }
        emit_c_type(w, elem_ty, false);
        cw_puts(w, type_ends_with_star(w->mir->sema, elem_ty) ? "*)(" : " *)(");
        emit_operand(w, fn, &stmt->rhs.as.slice_from_raw.ptr);
        cw_puts(w, "), .len = ");
        emit_operand(w, fn, &stmt->rhs.as.slice_from_raw.len);
        cw_puts(w, " }");
        break;
    }
    case MIR_RVAL_PTR_READ:
        if (sema_type_is_zst(w->mir->sema, stmt->rhs.as.ptr_read.elem_type)) {
            if (stmt->rhs.as.ptr_read.elem_type == TYPE_UNIT) {
                cw_puts(w, "(ward_unit_t){0}");
            } else {
                cw_putc(w, '(');
                emit_c_type(w, stmt->rhs.as.ptr_read.elem_type, false);
                cw_puts(w, "){0}");
            }
        } else {
            cw_puts(w, "(*(");
            emit_operand(w, fn, &stmt->rhs.as.ptr_read.ptr);
            cw_puts(w, "))");
        }
        break;
    case MIR_RVAL_ARRAY_REPEAT:
    case MIR_RVAL_OPTION_TAKE:
    case MIR_RVAL_SUBSLICE:
        break;
    }
    cw_puts(w, ";\n");
}

static void emit_terminator(CWriter *w, const MirFn *fn,
                            const MirTerminator *term) {
    switch (term->kind) {
    case MIR_TERM_UNSET:
        cw_puts(w, "    ;\n");
        break;
    case MIR_TERM_GOTO:
        cw_printf(w, "    goto bb%" PRIu32 ";\n", term->as.goto_t.target);
        break;
    case MIR_TERM_SWITCH_INT:
        cw_puts(w, "    if (");
        emit_operand(w, fn, &term->as.switch_int.discr);
        cw_printf(w, " == %" PRId64 ") goto bb%" PRIu32 "; else goto bb%" PRIu32
                     ";\n",
                  term->as.switch_int.match_val, term->as.switch_int.true_bb,
                  term->as.switch_int.false_bb);
        break;
    case MIR_TERM_CALL: {
        const MirFn *callee = &w->mir->fns[term->as.call.callee_fn_id];
        const char *cname = interner_cstr(w->mir->interner, callee->name);
        cw_puts(w, "    ");
        if (callee->ret_type != TYPE_UNIT) {
            emit_place(w, fn, &term->as.call.dest);
            cw_puts(w, " = ");
        }
        if (!callee->is_extern) {
            cw_puts(w, "ward_");
        }
        cw_printf(w, "%s(", cname);
        for (size_t i = 0; i < term->as.call.arg_count; i++) {
            if (i > 0) {
                cw_puts(w, ", ");
            }
            emit_operand(w, fn, &term->as.call.args[i]);
        }
        cw_puts(w, ");\n");
        cw_printf(w, "    goto bb%" PRIu32 ";\n", term->as.call.target);
        break;
    }
    case MIR_TERM_CALL_DYN: {
        const SemaTrait *tr =
            sema_get_trait(w->mir->sema, term->as.call_dyn.trait_id);
        const SemaTraitMethod *tm =
            (tr != NULL && term->as.call_dyn.method_idx < tr->method_count)
                ? &tr->methods[term->as.call_dyn.method_idx]
                : NULL;
        TypeId ret_ty = tm != NULL ? tm->ret_type : TYPE_UNIT;
        const char *mname =
            interner_cstr(w->mir->interner, term->as.call_dyn.method_name);
        cw_puts(w, "    ");
        if (ret_ty != TYPE_UNIT) {
            emit_place(w, fn, &term->as.call_dyn.dest);
            cw_puts(w, " = ");
        }
        emit_operand(w, fn, &term->as.call_dyn.receiver);
        cw_printf(w, ".vtable->%s(", mname);
        emit_operand(w, fn, &term->as.call_dyn.receiver);
        cw_puts(w, ".data");
        for (size_t i = 0; i < term->as.call_dyn.arg_count; i++) {
            cw_puts(w, ", ");
            emit_operand(w, fn, &term->as.call_dyn.args[i]);
        }
        cw_puts(w, ");\n");
        cw_printf(w, "    goto bb%" PRIu32 ";\n", term->as.call_dyn.target);
        break;
    }
    case MIR_TERM_CALL_INDIRECT: {
        cw_puts(w, "    ");
        if (term->as.call_indirect.ret_type != TYPE_UNIT) {
            emit_place(w, fn, &term->as.call_indirect.dest);
            cw_puts(w, " = ");
        }
        cw_putc(w, '(');
        emit_operand(w, fn, &term->as.call_indirect.callee);
        cw_puts(w, ")(");
        for (size_t i = 0; i < term->as.call_indirect.arg_count; i++) {
            if (i > 0) {
                cw_puts(w, ", ");
            }
            emit_operand(w, fn, &term->as.call_indirect.args[i]);
        }
        cw_puts(w, ");\n");
        cw_printf(w, "    goto bb%" PRIu32 ";\n", term->as.call_indirect.target);
        break;
    }
    case MIR_TERM_DROP: {
        const MirFn *drop_fn = &w->mir->fns[term->as.drop.drop_fn_id];
        const char *dname = interner_cstr(w->mir->interner, drop_fn->name);
        cw_printf(w, "    ward_%s(&", dname);
        emit_place(w, fn, &term->as.drop.place);
        cw_puts(w, ");\n");
        cw_printf(w, "    goto bb%" PRIu32 ";\n", term->as.drop.target);
        break;
    }
    case MIR_TERM_RETURN:
        if (fn->ret_type == TYPE_UNIT) {
            cw_puts(w, "    return;\n");
        } else {
            cw_puts(w, "    return _0;\n");
        }
        break;
    }
}

static void emit_fn_body(CWriter *w, const MirFn *fn) {
    emit_fn_sig(w, fn);
    cw_puts(w, " {\n");

    for (size_t i = 0; i < fn->local_count; i++) {
        const MirLocal *loc = &fn->locals[i];
        if (loc->is_param) {
            cw_printf(w, "    (void)_%" PRIu32 ";\n", loc->id);
            continue;
        }
        if (loc->id == 0 && fn->ret_type == TYPE_UNIT) {
            continue;
        }
        cw_puts(w, "    ");
        emit_c_decl(w, loc->type, loc->id);
        cw_puts(w, " = ");
        emit_c_zero_init(w, loc->type);
        cw_puts(w, ";\n");
        cw_printf(w, "    (void)_%" PRIu32 ";\n", loc->id);
    }

    if (fn->block_count == 0) {
        cw_puts(w, "}\n");
        return;
    }

    bool *reachable = calloc(fn->block_count, sizeof(bool));
    bool *targeted = calloc(fn->block_count, sizeof(bool));
    if (reachable != NULL && targeted != NULL) {
        reachable[0] = true;
        targeted[0] = true;
        bool changed = true;
        while (changed) {
            changed = false;
            for (size_t i = 0; i < fn->block_count; i++) {
                if (!reachable[i]) {
                    continue;
                }
                const MirTerminator *t = &fn->blocks[i].term;
                MirBlockId succs[2];
                size_t sc = 0;
                if (t->kind == MIR_TERM_GOTO) {
                    succs[sc++] = t->as.goto_t.target;
                } else if (t->kind == MIR_TERM_SWITCH_INT) {
                    succs[sc++] = t->as.switch_int.true_bb;
                    succs[sc++] = t->as.switch_int.false_bb;
                } else if (t->kind == MIR_TERM_CALL) {
                    succs[sc++] = t->as.call.target;
                } else if (t->kind == MIR_TERM_CALL_DYN) {
                    succs[sc++] = t->as.call_dyn.target;
                } else if (t->kind == MIR_TERM_CALL_INDIRECT) {
                    succs[sc++] = t->as.call_indirect.target;
                } else if (t->kind == MIR_TERM_DROP) {
                    succs[sc++] = t->as.drop.target;
                }
                for (size_t k = 0; k < sc; k++) {
                    if (succs[k] < fn->block_count) {
                        targeted[succs[k]] = true;
                        if (!reachable[succs[k]]) {
                            reachable[succs[k]] = true;
                            changed = true;
                        }
                    }
                }
            }
        }
    }

    cw_puts(w, "    goto bb0;\n");
    for (size_t i = 0; i < fn->block_count; i++) {
        if (reachable != NULL && !reachable[i]) {
            continue;
        }
        const MirBlock *blk = &fn->blocks[i];
        if (targeted == NULL || targeted[i]) {
            cw_printf(w, "bb%" PRIu32 ":\n", blk->id);
        }
        for (size_t s = 0; s < blk->stmt_count; s++) {
            emit_stmt(w, fn, &blk->stmts[s]);
        }
        emit_terminator(w, fn, &blk->term);
    }

    free(reachable);
    free(targeted);
    cw_puts(w, "}\n");
}

static bool static_expr_is_zero(const SemaModule *sema, const AstExpr *ie,
                                TypeId expected_ty) {
    if (ie == NULL) {
        return true;
    }
    switch (ie->kind) {
    case AST_EXPR_INT_LIT:
    case AST_EXPR_CHAR_LIT:
    case AST_EXPR_BYTE_LIT:
        return ie->as.int_val == 0ULL;
    case AST_EXPR_FLOAT_LIT: {
        double zero = 0.0;
        return memcmp(&ie->as.float_val, &zero, sizeof(double)) == 0;
    }
    case AST_EXPR_BOOL_LIT:
        return !ie->as.bool_val;
    case AST_EXPR_UNIT_LIT:
        return true;
    case AST_EXPR_IDENT: {
        bool is_some = false;
        if (sema_expr_option_ctor(sema, ie, &is_some) && !is_some) {
            return true;
        }
        return false;
    }
    case AST_EXPR_PATH: {
        bool is_some = false;
        if (sema_expr_option_ctor(sema, ie, &is_some) && !is_some) {
            return true;
        }
        return false;
    }
    case AST_EXPR_CAST:
        return static_expr_is_zero(sema, ie->as.cast.expr, expected_ty);
    case AST_EXPR_ARRAY_REPEAT: {
        const Type *at = sema_get_type(sema, expected_ty);
        TypeId elem_ty =
            (at != NULL && at->kind == TY_ARRAY) ? at->array_elem : TYPE_ERROR;
        return static_expr_is_zero(sema, ie->as.array_repeat.elem, elem_ty);
    }
    case AST_EXPR_ARRAY_LIT: {
        const Type *at = sema_get_type(sema, expected_ty);
        TypeId elem_ty =
            (at != NULL && at->kind == TY_ARRAY) ? at->array_elem : TYPE_ERROR;
        for (size_t i = 0; i < ie->as.array_lit.elem_count; i++) {
            if (!static_expr_is_zero(sema, ie->as.array_lit.elems[i],
                                     elem_ty)) {
                return false;
            }
        }
        return true;
    }
    default:
        return false;
    }
}

static void emit_static_init_expr(CWriter *w, const AstExpr *ie,
                                  TypeId expected_ty) {
    const SemaModule *sema = w->mir->sema;
    if (ie == NULL || sema_type_is_zst(sema, expected_ty)) {
        cw_puts(w, "{0}");
        return;
    }
    switch (ie->kind) {
    case AST_EXPR_INT_LIT:
    case AST_EXPR_CHAR_LIT:
    case AST_EXPR_BYTE_LIT: {
        MirOperand op;
        memset(&op, 0, sizeof(op));
        op.kind = MIR_OP_CONST;
        op.as.constant.kind = MIR_CONST_INT;
        op.as.constant.type = expected_ty;
        op.as.constant.as.int_val = (int64_t)ie->as.int_val;
        emit_operand(w, NULL, &op);
        return;
    }
    case AST_EXPR_FLOAT_LIT: {
        MirOperand op;
        memset(&op, 0, sizeof(op));
        op.kind = MIR_OP_CONST;
        op.as.constant.kind = MIR_CONST_FLOAT;
        op.as.constant.type = expected_ty;
        op.as.constant.as.float_val = ie->as.float_val;
        emit_operand(w, NULL, &op);
        return;
    }
    case AST_EXPR_UNARY:
        if (ie->as.unary.op == AST_UN_NEG && ie->as.unary.operand != NULL &&
            ie->as.unary.operand->kind == AST_EXPR_INT_LIT) {
            MirOperand op;
            memset(&op, 0, sizeof(op));
            op.kind = MIR_OP_CONST;
            op.as.constant.kind = MIR_CONST_INT;
            op.as.constant.type = expected_ty;
            op.as.constant.as.int_val =
                (int64_t)(0ULL - ie->as.unary.operand->as.int_val);
            emit_operand(w, NULL, &op);
            return;
        }
        if (ie->as.unary.op == AST_UN_NEG && ie->as.unary.operand != NULL &&
            ie->as.unary.operand->kind == AST_EXPR_FLOAT_LIT) {
            MirOperand op;
            memset(&op, 0, sizeof(op));
            op.kind = MIR_OP_CONST;
            op.as.constant.kind = MIR_CONST_FLOAT;
            op.as.constant.type = expected_ty;
            op.as.constant.as.float_val = -ie->as.unary.operand->as.float_val;
            emit_operand(w, NULL, &op);
            return;
        }
        break;
    case AST_EXPR_BOOL_LIT:
        cw_puts(w, ie->as.bool_val ? "true" : "false");
        return;
    case AST_EXPR_STR_LIT:
        if (expected_ty == TYPE_STR_REF) {
            size_t slen = 0;
            (void)interner_get(w->mir->interner, ie->as.str_sym, &slen);
            cw_puts(w, "{ .ptr = ");
            emit_c_string(w, ie->as.str_sym);
            cw_printf(w, ", .len = (size_t)%zuULL }", slen);
        } else {
            emit_c_string(w, ie->as.str_sym);
        }
        return;
    case AST_EXPR_UNIT_LIT:
        cw_puts(w, "{0}");
        return;
    case AST_EXPR_IDENT:
    case AST_EXPR_PATH: {
        uint32_t fn_val_id = 0;
        if (sema_expr_fn_val(sema, ie, &fn_val_id)) {
            const MirFn *f = &w->mir->fns[fn_val_id];
            const char *fname = interner_cstr(w->mir->interner, f->name);
            if (f->is_extern) {
                cw_puts(w, fname);
            } else {
                cw_printf(w, "ward_%s", fname);
            }
            return;
        }
        bool is_some = false;
        if (sema_expr_option_ctor(sema, ie, &is_some) && !is_some) {
            if (sema_type_is_npo_option(sema, expected_ty)) {
                cw_puts(w, "NULL");
            } else {
                cw_puts(w, "{ .is_some = false }");
            }
            return;
        }
        uint32_t enum_id = 0;
        uint32_t tag = 0;
        if (sema_expr_variant(sema, ie, &enum_id, &tag)) {
            cw_printf(w, "{ .tag = %" PRIu32 "u }", tag);
            return;
        }
        break;
    }
    case AST_EXPR_CAST: {
        const Type *dt = sema_get_type(sema, expected_ty);
        if (dt != NULL && dt->kind == TY_PTR) {
            if (static_expr_is_zero(sema, ie->as.cast.expr, TYPE_USIZE)) {
                cw_puts(w, "NULL");
                return;
            }
            cw_puts(w, "((");
            emit_c_type(w, expected_ty, false);
            cw_puts(w, ")(uintptr_t)(");
            emit_static_init_expr(w, ie->as.cast.expr, TYPE_USIZE);
            cw_puts(w, "))");
            return;
        }
        cw_puts(w, "((");
        emit_c_type(w, expected_ty, false);
        cw_puts(w, ")(");
        emit_static_init_expr(w, ie->as.cast.expr,
                              sema_expr_type(sema, ie->as.cast.expr));
        cw_puts(w, "))");
        return;
    }
    case AST_EXPR_ARRAY_REPEAT: {
        const Type *at = sema_get_type(sema, expected_ty);
        if (at == NULL || at->kind != TY_ARRAY) {
            cw_puts(w, "{0}");
            return;
        }
        if (at->array_len == 0 || sema_type_is_zst(sema, at->array_elem) ||
            static_expr_is_zero(sema, ie->as.array_repeat.elem,
                                at->array_elem)) {
            cw_puts(w, "{0}");
            return;
        }
        cw_puts(w, "{ .data = { ");
        for (uint64_t k = 0; k < at->array_len; k++) {
            if (k > 0) {
                cw_puts(w, ", ");
            }
            emit_static_init_expr(w, ie->as.array_repeat.elem, at->array_elem);
        }
        cw_puts(w, " } }");
        return;
    }
    case AST_EXPR_ARRAY_LIT: {
        const Type *at = sema_get_type(sema, expected_ty);
        if (at == NULL || at->kind != TY_ARRAY) {
            cw_puts(w, "{0}");
            return;
        }
        if (ie->as.array_lit.elem_count == 0 ||
            sema_type_is_zst(sema, at->array_elem) ||
            static_expr_is_zero(sema, ie, expected_ty)) {
            cw_puts(w, "{0}");
            return;
        }
        cw_puts(w, "{ .data = { ");
        for (size_t k = 0; k < ie->as.array_lit.elem_count; k++) {
            if (k > 0) {
                cw_puts(w, ", ");
            }
            emit_static_init_expr(w, ie->as.array_lit.elems[k], at->array_elem);
        }
        cw_puts(w, " } }");
        return;
    }
    case AST_EXPR_STRUCT_LIT: {
        const Type *st = sema_get_type(sema, expected_ty);
        if (st == NULL || st->kind != TY_STRUCT) {
            cw_puts(w, "{0}");
            return;
        }
        const SemaStruct *s = sema_get_struct(sema, st->def_id);
        if (s == NULL) {
            cw_puts(w, "{0}");
            return;
        }
        bool any_field = false;
        cw_puts(w, "{ ");
        for (size_t i = 0; i < ie->as.struct_lit.field_count; i++) {
            const AstFieldInit *fi = &ie->as.struct_lit.fields[i];
            TypeId fty = TYPE_ERROR;
            for (size_t j = 0; j < s->field_count; j++) {
                if (s->fields[j].name == fi->name) {
                    fty = s->fields[j].type;
                    break;
                }
            }
            if (fty == TYPE_ERROR || sema_type_is_zst(sema, fty)) {
                continue;
            }
            if (any_field) {
                cw_puts(w, ", ");
            }
            cw_printf(w, ".%s = ", interner_cstr(w->mir->interner, fi->name));
            emit_static_init_expr(w, fi->value, fty);
            any_field = true;
        }
        if (!any_field) {
            cw_puts(w, "0");
        }
        cw_puts(w, " }");
        return;
    }
    case AST_EXPR_CALL: {
        bool is_some = false;
        if (sema_expr_option_ctor(sema, ie, &is_some) && is_some &&
            ie->as.call.arg_count == 1) {
            const Type *ot = sema_get_type(sema, expected_ty);
            TypeId inner_ty =
                (ot != NULL && ot->kind == TY_OPTION) ? ot->opt_inner
                                                      : TYPE_ERROR;
            if (sema_type_is_npo_option(sema, expected_ty)) {
                emit_static_init_expr(w, ie->as.call.args[0], inner_ty);
            } else if (sema_type_is_zst(sema, inner_ty)) {
                cw_puts(w, "{ .is_some = true }");
            } else {
                cw_puts(w, "{ .is_some = true, .value = ");
                emit_static_init_expr(w, ie->as.call.args[0], inner_ty);
                cw_puts(w, " }");
            }
            return;
        }
        uint32_t enum_id = 0;
        uint32_t tag = 0;
        if (sema_expr_variant(sema, ie, &enum_id, &tag)) {
            const SemaEnum *e = sema_get_enum(sema, enum_id);
            cw_printf(w, "{ .tag = %" PRIu32 "u", tag);
            if (e != NULL && tag < e->variant_count) {
                const SemaVariant *v = &e->variants[tag];
                bool any_p = false;
                for (size_t p = 0;
                     p < v->payload_count && p < ie->as.call.arg_count; p++) {
                    if (sema_type_is_zst(sema, v->payload_types[p])) {
                        continue;
                    }
                    if (!any_p) {
                        cw_printf(w, ", .data = { .v%" PRIu32 " = { ", tag);
                    } else {
                        cw_puts(w, ", ");
                    }
                    cw_printf(w, "._%zu = ", p);
                    emit_static_init_expr(w, ie->as.call.args[p],
                                          v->payload_types[p]);
                    any_p = true;
                }
                if (any_p) {
                    cw_puts(w, " } }");
                }
            }
            cw_puts(w, " }");
            return;
        }
        break;
    }
    default:
        break;
    }
    cw_puts(w, "{0}");
}

size_t codegen_c_module(const MirModule *mir, char *buf, size_t buf_size) {
    CWriter w;
    cw_init(&w, mir, buf, buf_size);

    if (mir == NULL) {
        return 0;
    }

    cw_puts(&w, "/* Generated by ward (C11 backend) */\n");
    cw_puts(&w, "#include <stdbool.h>\n");
    cw_puts(&w, "#include <stddef.h>\n");
    cw_puts(&w, "#include <stdint.h>\n\n");
    cw_puts(&w, "typedef struct { uint8_t _zst; } ward_unit_t;\n\n");
    cw_puts(&w, "extern void abort(void);\n");
    cw_puts(&w, "static inline size_t ward_bounds_check(size_t idx, size_t len) {\n");
    cw_puts(&w, "    if (idx >= len) { abort(); }\n");
    cw_puts(&w, "    return idx;\n");
    cw_puts(&w, "}\n");
    cw_puts(&w, "static inline void ward_slice_check(size_t start, size_t end, size_t len) {\n");
    cw_puts(&w, "    if (start > end || end > len) { abort(); }\n");
    cw_puts(&w, "}\n\n");

    /* 0. Trait fat pointer typedefs (before structs/arrays that embed &dyn) */
    emit_all_trait_fat_ptr_types(&w);

    /* 0a. Composite & generic type definitions (topologically ordered) */
    emit_all_type_defs(&w);

    /* 0b. Trait VTable struct definitions */
    emit_all_trait_vtable_types(&w);

    /* 1. Extern "C" prototypes (unmangled) */
    bool any_extern = false;
    for (size_t i = 0; i < mir->fn_count; i++) {
        if (mir->fns[i].is_extern) {
            if (!any_extern) {
                cw_puts(&w, "#if defined(__clang__)\n");
                cw_puts(&w, "#pragma clang diagnostic push\n");
                cw_puts(&w,
                        "#pragma clang diagnostic ignored "
                        "\"-Wincompatible-library-redeclaration\"\n");
                cw_puts(&w, "#elif defined(__GNUC__)\n");
                cw_puts(&w, "#pragma GCC diagnostic push\n");
                cw_puts(&w,
                        "#pragma GCC diagnostic ignored "
                        "\"-Wbuiltin-declaration-mismatch\"\n");
                cw_puts(&w, "#endif\n");
                any_extern = true;
            }
            emit_fn_sig(&w, &mir->fns[i]);
            cw_puts(&w, ";\n");
        }
    }
    if (any_extern) {
        cw_puts(&w, "#if defined(__clang__)\n");
        cw_puts(&w, "#pragma clang diagnostic pop\n");
        cw_puts(&w, "#elif defined(__GNUC__)\n");
        cw_puts(&w, "#pragma GCC diagnostic pop\n");
        cw_puts(&w, "#endif\n\n");
    }

    /* 2. Forward declarations for native Ward functions (mangled ward_*) */
    bool any_native = false;
    for (size_t i = 0; i < mir->fn_count; i++) {
        if (!mir->fns[i].is_extern) {
            emit_fn_sig(&w, &mir->fns[i]);
            cw_puts(&w, ";\n");
            any_native = true;
        }
    }
    if (any_native) {
        cw_putc(&w, '\n');
    }

    /* 2a. Comptime-promoted .rodata and named `static` / `static mut` storage */
    if (mir->static_count > 0) {
        for (size_t i = 0; i < mir->static_count; i++) {
            const MirStatic *st = &mir->statics[i];
            if (sema_type_is_zst(mir->sema, st->type)) {
                continue;
            }
            char sname[128];
            if (st->name != SYM_INVALID) {
                (void)snprintf(sname, sizeof(sname), "ward_static_%s",
                               interner_cstr(mir->interner, st->name));
            } else {
                (void)snprintf(sname, sizeof(sname), "ward_rodata_%" PRIu32,
                               st->id);
            }
            if (st->is_mut) {
                cw_puts(&w, "static ");
                emit_c_named_decl(&w, st->type, sname);
            } else if (type_ends_with_star(mir->sema, st->type)) {
                cw_puts(&w, "static ");
                emit_c_type(&w, st->type, false);
                cw_printf(&w, "const %s", sname);
            } else {
                cw_puts(&w, "static const ");
                emit_c_named_decl(&w, st->type, sname);
            }
            cw_puts(&w, " = ");
            if (st->init_expr != NULL) {
                emit_static_init_expr(&w, st->init_expr, st->type);
            } else {
                MirOperand init_op;
                memset(&init_op, 0, sizeof(init_op));
                init_op.kind = MIR_OP_CONST;
                init_op.as.constant = st->init;
                emit_operand(&w, NULL, &init_op);
            }
            cw_puts(&w, ";\n");
        }
        cw_putc(&w, '\n');
    }

    /* 2b. Static VTable instances and thunks for used dyn coercions */
    emit_used_vtable_instances(&w);

    /* 3. Definitions for native Ward functions */
    const MirFn *entry_main = NULL;
    for (size_t i = 0; i < mir->fn_count; i++) {
        const MirFn *fn = &mir->fns[i];
        if (fn->is_extern) {
            continue;
        }
        const char *name = interner_cstr(mir->interner, fn->name);
        if (name != NULL && strcmp(name, "main") == 0 &&
            (fn->param_count == 0 || fn->param_count == 2)) {
            entry_main = fn;
        }
        emit_fn_body(&w, fn);
        cw_putc(&w, '\n');
    }

    /* 3b. Suppress unused-function / unused-const warnings for library items */
    if (entry_main != NULL && any_native) {
        cw_puts(&w, "static inline void ward_suppress_unused_(void) {\n");
        for (size_t i = 0; i < mir->fn_count; i++) {
            const MirFn *fn = &mir->fns[i];
            if (fn->is_extern) {
                continue;
            }
            const char *name = interner_cstr(mir->interner, fn->name);
            cw_printf(&w, "    (void)ward_%s;\n", name != NULL ? name : "");
        }
        for (size_t i = 0; i < mir->sema->const_count; i++) {
            const SemaConst *c = &mir->sema->consts[i];
            if (!c->is_static || sema_type_is_zst(mir->sema, c->type)) {
                continue;
            }
            const char *name = interner_cstr(mir->interner, c->name);
            cw_printf(&w, "    (void)ward_static_%s;\n",
                      name != NULL ? name : "");
        }
        cw_puts(&w, "}\n\n");
    }

    /* 4. C entry point wrapper calling ward_main() and runtime argc/argv */
    if (entry_main != NULL) {
        cw_puts(&w, "static int32_t ward_rt_argc_ = 0;\n");
        cw_puts(&w, "static const uint8_t *const *ward_rt_argv_ = NULL;\n");
        cw_puts(&w, "int32_t ward_argc(void);\n");
        cw_puts(&w, "const uint8_t *const *ward_argv(void);\n");
        cw_puts(&w, "int32_t ward_argc(void) { return ward_rt_argc_; }\n");
        cw_puts(&w,
                "const uint8_t *const *ward_argv(void) { return "
                "ward_rt_argv_; }\n\n");
        cw_puts(&w, "int main(int argc, char **argv) {\n");
        cw_puts(&w, "    ward_rt_argc_ = (int32_t)argc;\n");
        cw_puts(&w, "    ward_rt_argv_ = (const uint8_t *const *)argv;\n");
        if (any_native) {
            cw_puts(&w, "    ward_suppress_unused_();\n");
        }
        const char *call_args =
            entry_main->param_count == 2
                ? "(int32_t)argc, (const uint8_t *const *)argv"
                : "";
        if (entry_main->ret_type == TYPE_UNIT) {
            cw_printf(&w, "    ward_main(%s);\n", call_args);
            cw_puts(&w, "    return 0;\n");
        } else {
            cw_printf(&w, "    return (int)ward_main(%s);\n", call_args);
        }
        cw_puts(&w, "}\n");
    }

    if (w.buf != NULL && w.cap > 0) {
        size_t end = w.len < w.cap - 1 ? w.len : w.cap - 1;
        w.buf[end] = '\0';
    }
    return w.len;
}
