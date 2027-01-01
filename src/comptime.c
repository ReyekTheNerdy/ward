#include "ward/comptime.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define CT_MAX_STEPS 100000u
#define CT_MAX_CALL_DEPTH 64u

typedef enum CtTypeKind {
    CT_TY_ERROR = 0,
    CT_TY_UNIT,
    CT_TY_BOOL,
    CT_TY_I8,
    CT_TY_I16,
    CT_TY_I32,
    CT_TY_I64,
    CT_TY_ISIZE,
    CT_TY_U8,
    CT_TY_U16,
    CT_TY_U32,
    CT_TY_U64,
    CT_TY_USIZE,
    CT_TY_F32,
    CT_TY_F64,
    CT_TY_PTR,
    CT_TY_REF,
    CT_TY_OPTION,
    CT_TY_RESULT,
    CT_TY_ARRAY,
    CT_TY_SLICE,
    CT_TY_STRUCT,
    CT_TY_ENUM,
    CT_TY_FN_PTR
} CtTypeKind;

enum {
    CT_TYID_ERROR = 0,
    CT_TYID_UNIT = 1,
    CT_TYID_BOOL = 2,
    CT_TYID_I32 = 3,
    CT_TYID_U8 = 4,
    CT_TYID_USIZE = 5,
    CT_TYID_ISIZE = 6,
    CT_TYID_U32 = 7,
    CT_TYID_U64 = 8,
    CT_TYID_I64 = 9,
    CT_TYID_I8 = 10,
    CT_TYID_I16 = 11,
    CT_TYID_U16 = 12,
    CT_TYID_F32 = 13,
    CT_TYID_F64 = 14
};

typedef struct CtType {
    CtTypeKind kind;
    bool is_mut;
    bool is_extern_c;
    bool fn_is_unsafe;
    uint32_t inner;
    uint32_t err_ty;
    uint64_t array_len;
    uint32_t *fn_params;
    size_t fn_param_count;
    uint32_t fn_ret;
    SymId name;
    const AstItem *decl; /* For CT_TY_STRUCT / CT_TY_ENUM */
} CtType;

typedef enum CtValKind {
    CT_ERR = 0,
    CT_UNIT,
    CT_BOOL,
    CT_INT,
    CT_FLOAT,
    CT_STR,
    CT_REF,
    CT_TYPE
} CtValKind;

typedef struct CtSlot CtSlot;

typedef struct CtVal {
    CtValKind kind;
    union {
        bool bool_val;
        int64_t int_val;
        double float_val;
        SymId str_sym;
        struct {
            bool is_mut;
            CtSlot *slot;
        } ref;
        uint32_t type_id;
    } as;
} CtVal;

struct CtSlot {
    CtVal val;
    bool is_mut;
    bool initialized;
    uint32_t runtime_type_id;
};

typedef struct CtCapturedBinding {
    SymId name;
    CtVal val;
} CtCapturedBinding;

typedef struct CtMethodTemplate {
    SymId target_struct;
    const AstItem *impl_item;
    const AstItem *method;
    CtCapturedBinding *captures;
    size_t capture_count;
} CtMethodTemplate;

typedef struct CtImplSpec {
    const AstItem *impl_template;
    uint32_t target_tid;
    SymId method_name; /* SYM_INVALID for whole trait impl */
    CtVal *method_ct_args;
    size_t method_ct_arg_count;
    SymId mangled_method_name; /* SYM_INVALID for whole trait impl */
} CtImplSpec;

typedef struct CtBinding {
    SymId name;
    CtSlot *slot;
} CtBinding;

typedef struct CtScope {
    struct CtScope *parent;
    CtBinding *items;
    size_t count;
    size_t cap;
} CtScope;

typedef struct CtTypeMemo {
    SymId fn_name;
    CtVal *args;
    size_t arg_count;
    uint32_t result_type_id;
} CtTypeMemo;

typedef struct CtConstEntry {
    SymId name;
    CtVal val;
} CtConstEntry;

typedef struct CtCtx {
    Arena *arena;
    Interner *interner;
    DiagBag *diags;
    const AstModule *mod;
    const ComptimeConfig *config;
    ComptimeSpecializeFn mono_cb;
    ComptimeSpecializeMethodFn mono_method_cb;
    void *mono_user;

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
    SymId sym_config;
    SymId sym_feature;
    SymId sym_target_os;
    SymId sym_target_arch;
    SymId sym_target_ptr_width;
    SymId sym_drop;
    SymId sym_self;
    SymId sym_self_type;
    SymId sym_some;
    SymId sym_none;
    SymId sym_ok;
    SymId sym_err;
    SymId sym_take;

    CtConstEntry *consts;
    size_t const_count;
    size_t const_cap;

    CtType *types;
    size_t type_count;
    size_t type_cap;

    CtTypeMemo *memos;
    size_t memo_count;
    size_t memo_cap;

    AstItem **gen_items;
    size_t gen_item_count;
    size_t gen_item_cap;

    CtMethodTemplate *method_templates;
    size_t method_template_count;
    size_t method_template_cap;

    const AstItem **impl_templates;
    size_t impl_template_count;
    size_t impl_template_cap;

    CtImplSpec *impl_specs;
    size_t impl_spec_count;
    size_t impl_spec_cap;

    CtScope *scope;
    uint32_t steps;
    uint32_t call_depth;
    uint32_t eval_depth;
    uint32_t trait_check_depth;
    uint32_t next_rodata_id;
    uint32_t next_anon_struct_id;
    uint32_t cur_mod_id;
    SymId pending_struct_name;
    SymId cur_self_sym;
    uint32_t cur_self_type_id;

    bool returned;
    bool broke;
    bool continued;
    uint32_t loop_depth;
    CtVal ret_val;
    SymId alias_visiting[32];
    size_t alias_visiting_count;
} CtCtx;

static CtVal ct_err(void) {
    CtVal v;
    memset(&v, 0, sizeof(v));
    v.kind = CT_ERR;
    return v;
}

static CtVal ct_unit(void) {
    CtVal v;
    memset(&v, 0, sizeof(v));
    v.kind = CT_UNIT;
    return v;
}

static CtVal ct_bool(bool b) {
    CtVal v;
    memset(&v, 0, sizeof(v));
    v.kind = CT_BOOL;
    v.as.bool_val = b;
    return v;
}

static CtVal ct_int(int64_t n) {
    CtVal v;
    memset(&v, 0, sizeof(v));
    v.kind = CT_INT;
    v.as.int_val = n;
    return v;
}

static CtVal ct_float(double f) {
    CtVal v;
    memset(&v, 0, sizeof(v));
    v.kind = CT_FLOAT;
    v.as.float_val = f;
    return v;
}

static CtVal ct_str(SymId s) {
    CtVal v;
    memset(&v, 0, sizeof(v));
    v.kind = CT_STR;
    v.as.str_sym = s;
    return v;
}

static CtVal ct_type_val(uint32_t tid) {
    CtVal v;
    memset(&v, 0, sizeof(v));
    v.kind = CT_TYPE;
    v.as.type_id = tid;
    return v;
}

static bool ct_val_equal(CtVal a, CtVal b) {
    if (a.kind != b.kind) {
        return false;
    }
    switch (a.kind) {
    case CT_UNIT:
        return true;
    case CT_BOOL:
        return a.as.bool_val == b.as.bool_val;
    case CT_INT:
        return a.as.int_val == b.as.int_val;
    case CT_FLOAT:
        return a.as.float_val == b.as.float_val;
    case CT_STR:
        return a.as.str_sym == b.as.str_sym;
    case CT_TYPE:
        return a.as.type_id == b.as.type_id;
    default:
        return false;
    }
}

bool ct_val_arrays_equal(const CtVal *a, const CtVal *b, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (!ct_val_equal(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

CtVal *ct_val_clone_array(Arena *arena, const CtVal *vals, size_t count) {
    if (count == 0 || vals == NULL) {
        return NULL;
    }
    CtVal *copy = ARENA_NEW_ARRAY(arena, CtVal, count);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, vals, count * sizeof(CtVal));
    return copy;
}

static uint32_t ct_add_type(CtCtx *ctx, CtType t) {
    if (ctx->type_count == ctx->type_cap) {
        size_t ncap = ctx->type_cap == 0 ? 32 : ctx->type_cap * 2;
        CtType *next = ARENA_NEW_ARRAY(ctx->arena, CtType, ncap);
        if (next == NULL) {
            return CT_TYID_ERROR;
        }
        if (ctx->type_count > 0) {
            memcpy(next, ctx->types, ctx->type_count * sizeof(CtType));
        }
        ctx->types = next;
        ctx->type_cap = ncap;
    }
    uint32_t id = (uint32_t)ctx->type_count++;
    ctx->types[id] = t;
    return id;
}

static const CtType *ct_get_type(const CtCtx *ctx, uint32_t id) {
    if (id >= ctx->type_count) {
        return NULL;
    }
    return &ctx->types[id];
}

static uint32_t ct_intern_ptr(CtCtx *ctx, bool is_mut, uint32_t inner) {
    for (size_t i = 0; i < ctx->type_count; i++) {
        if (ctx->types[i].kind == CT_TY_PTR &&
            ctx->types[i].is_mut == is_mut && ctx->types[i].inner == inner) {
            return (uint32_t)i;
        }
    }
    CtType t;
    memset(&t, 0, sizeof(t));
    t.kind = CT_TY_PTR;
    t.is_mut = is_mut;
    t.inner = inner;
    return ct_add_type(ctx, t);
}

static uint32_t ct_intern_ref(CtCtx *ctx, bool is_mut, uint32_t inner) {
    for (size_t i = 0; i < ctx->type_count; i++) {
        if (ctx->types[i].kind == CT_TY_REF &&
            ctx->types[i].is_mut == is_mut && ctx->types[i].inner == inner) {
            return (uint32_t)i;
        }
    }
    CtType t;
    memset(&t, 0, sizeof(t));
    t.kind = CT_TY_REF;
    t.is_mut = is_mut;
    t.inner = inner;
    return ct_add_type(ctx, t);
}

static uint32_t ct_intern_option(CtCtx *ctx, uint32_t inner) {
    for (size_t i = 0; i < ctx->type_count; i++) {
        if (ctx->types[i].kind == CT_TY_OPTION &&
            ctx->types[i].inner == inner) {
            return (uint32_t)i;
        }
    }
    CtType t;
    memset(&t, 0, sizeof(t));
    t.kind = CT_TY_OPTION;
    t.inner = inner;
    return ct_add_type(ctx, t);
}

static uint32_t ct_intern_result(CtCtx *ctx, uint32_t ok, uint32_t err) {
    for (size_t i = 0; i < ctx->type_count; i++) {
        if (ctx->types[i].kind == CT_TY_RESULT && ctx->types[i].inner == ok &&
            ctx->types[i].err_ty == err) {
            return (uint32_t)i;
        }
    }
    CtType t;
    memset(&t, 0, sizeof(t));
    t.kind = CT_TY_RESULT;
    t.inner = ok;
    t.err_ty = err;
    return ct_add_type(ctx, t);
}

static uint32_t ct_intern_array(CtCtx *ctx, uint32_t elem, uint64_t len) {
    for (size_t i = 0; i < ctx->type_count; i++) {
        if (ctx->types[i].kind == CT_TY_ARRAY && ctx->types[i].inner == elem &&
            ctx->types[i].array_len == len) {
            return (uint32_t)i;
        }
    }
    CtType t;
    memset(&t, 0, sizeof(t));
    t.kind = CT_TY_ARRAY;
    t.inner = elem;
    t.array_len = len;
    return ct_add_type(ctx, t);
}

static uint32_t ct_intern_slice(CtCtx *ctx, uint32_t elem) {
    for (size_t i = 0; i < ctx->type_count; i++) {
        if (ctx->types[i].kind == CT_TY_SLICE && ctx->types[i].inner == elem) {
            return (uint32_t)i;
        }
    }
    CtType t;
    memset(&t, 0, sizeof(t));
    t.kind = CT_TY_SLICE;
    t.inner = elem;
    return ct_add_type(ctx, t);
}

static uint32_t ct_resolve_ast_type(CtCtx *ctx, const AstType *ty);
static uint32_t ct_resolve_type_for_infer(CtCtx *ctx, const AstType *ty);

static uint32_t ct_find_named_type(CtCtx *ctx, SymId name) {
    if (name == ctx->sym_i8) {
        return CT_TYID_I8;
    }
    if (name == ctx->sym_i16) {
        return CT_TYID_I16;
    }
    if (name == ctx->sym_i32) {
        return CT_TYID_I32;
    }
    if (name == ctx->sym_u8) {
        return CT_TYID_U8;
    }
    if (name == ctx->sym_u16) {
        return CT_TYID_U16;
    }
    if (name == ctx->sym_usize) {
        return CT_TYID_USIZE;
    }
    if (name == ctx->sym_isize) {
        return CT_TYID_ISIZE;
    }
    if (name == ctx->sym_u32) {
        return CT_TYID_U32;
    }
    if (name == ctx->sym_u64) {
        return CT_TYID_U64;
    }
    if (name == ctx->sym_i64) {
        return CT_TYID_I64;
    }
    if (name == ctx->sym_f32) {
        return CT_TYID_F32;
    }
    if (name == ctx->sym_f64) {
        return CT_TYID_F64;
    }
    if (name == ctx->sym_bool) {
        return CT_TYID_BOOL;
    }
    if (name == ctx->sym_str) {
        return ct_intern_slice(ctx, CT_TYID_U8);
    }
    for (size_t i = 0; i < ctx->type_count; i++) {
        if ((ctx->types[i].kind == CT_TY_STRUCT ||
             ctx->types[i].kind == CT_TY_ENUM) &&
            ctx->types[i].name == name) {
            return (uint32_t)i;
        }
    }
    if (ctx->mod != NULL) {
        for (size_t i = 0; i < ctx->mod->item_count; i++) {
            const AstItem *it = ctx->mod->items[i];
            if (it->kind == AST_ITEM_TYPE_ALIAS && it->name == name) {
                for (size_t v = 0; v < ctx->alias_visiting_count; v++) {
                    if (ctx->alias_visiting[v] == name) {
                        return CT_TYID_ERROR;
                    }
                }
                if (ctx->alias_visiting_count >= 32) {
                    return CT_TYID_ERROR;
                }
                ctx->alias_visiting[ctx->alias_visiting_count++] = name;
                uint32_t res = ct_resolve_ast_type(ctx, it->ret_type);
                ctx->alias_visiting_count--;
                return res;
            }
        }
    }
    return CT_TYID_ERROR;
}

static void ct_init_builtin_types(CtCtx *ctx) {
    CtType t;
    memset(&t, 0, sizeof(t));
    t.kind = CT_TY_ERROR;
    (void)ct_add_type(ctx, t); /* 0 */
    t.kind = CT_TY_UNIT;
    (void)ct_add_type(ctx, t); /* 1 */
    t.kind = CT_TY_BOOL;
    (void)ct_add_type(ctx, t); /* 2 */
    t.kind = CT_TY_I32;
    (void)ct_add_type(ctx, t); /* 3 */
    t.kind = CT_TY_U8;
    (void)ct_add_type(ctx, t); /* 4 */
    t.kind = CT_TY_USIZE;
    (void)ct_add_type(ctx, t); /* 5 */
    t.kind = CT_TY_ISIZE;
    (void)ct_add_type(ctx, t); /* 6 */
    t.kind = CT_TY_U32;
    (void)ct_add_type(ctx, t); /* 7 */
    t.kind = CT_TY_U64;
    (void)ct_add_type(ctx, t); /* 8 */
    t.kind = CT_TY_I64;
    (void)ct_add_type(ctx, t); /* 9 */
    t.kind = CT_TY_I8;
    (void)ct_add_type(ctx, t); /* 10 */
    t.kind = CT_TY_I16;
    (void)ct_add_type(ctx, t); /* 11 */
    t.kind = CT_TY_U16;
    (void)ct_add_type(ctx, t); /* 12 */
    t.kind = CT_TY_F32;
    (void)ct_add_type(ctx, t); /* 13 */
    t.kind = CT_TY_F64;
    (void)ct_add_type(ctx, t); /* 14 */

    for (size_t i = 0; i < ctx->mod->item_count; i++) {
        const AstItem *it = ctx->mod->items[i];
        if (it->kind == AST_ITEM_STRUCT || it->kind == AST_ITEM_EXTERN_STRUCT) {
            memset(&t, 0, sizeof(t));
            t.kind = CT_TY_STRUCT;
            t.name = it->name;
            t.is_extern_c = (it->kind == AST_ITEM_EXTERN_STRUCT);
            t.decl = it;
            (void)ct_add_type(ctx, t);
        } else if (it->kind == AST_ITEM_ENUM) {
            memset(&t, 0, sizeof(t));
            t.kind = CT_TY_ENUM;
            t.name = it->name;
            t.decl = it;
            (void)ct_add_type(ctx, t);
        }
    }
}

static void ct_add_gen_item(CtCtx *ctx, AstItem *item) {
    if (ctx->gen_item_count == ctx->gen_item_cap) {
        size_t ncap = ctx->gen_item_cap == 0 ? 8 : ctx->gen_item_cap * 2;
        AstItem **next = ARENA_NEW_ARRAY(ctx->arena, AstItem *, ncap);
        if (next == NULL) {
            return;
        }
        if (ctx->gen_item_count > 0) {
            memcpy(next, ctx->gen_items,
                   ctx->gen_item_count * sizeof(AstItem *));
        }
        ctx->gen_items = next;
        ctx->gen_item_cap = ncap;
    }
    ctx->gen_items[ctx->gen_item_count++] = item;
}

static bool ct_tick(CtCtx *ctx, Span span) {
    ctx->steps++;
    if (ctx->steps > CT_MAX_STEPS) {
        diag_error(ctx->diags, "E0504", span,
                   "comptime evaluation exceeded maximum step limit");
        return false;
    }
    return true;
}

static void ct_push_scope(CtCtx *ctx) {
    CtScope *s = ARENA_NEW(ctx->arena, CtScope);
    if (s == NULL) {
        return;
    }
    s->parent = ctx->scope;
    ctx->scope = s;
}

static void ct_pop_scope(CtCtx *ctx) {
    if (ctx->scope != NULL) {
        ctx->scope = ctx->scope->parent;
    }
}

static CtSlot *ct_lookup(const CtCtx *ctx, SymId name) {
    for (const CtScope *s = ctx->scope; s != NULL; s = s->parent) {
        for (size_t i = s->count; i > 0; i--) {
            if (s->items[i - 1].name == name) {
                return s->items[i - 1].slot;
            }
        }
    }
    return NULL;
}

static CtSlot *ct_define(CtCtx *ctx, SymId name, bool is_mut, bool initialized,
                         CtVal val) {
    if (ctx->scope == NULL) {
        return NULL;
    }
    if (name != SYM_INVALID &&
        strcmp(interner_cstr(ctx->interner, name), "_") == 0) {
        return NULL;
    }
    CtSlot *slot = ARENA_NEW(ctx->arena, CtSlot);
    if (slot == NULL) {
        return NULL;
    }
    slot->val = val;
    slot->is_mut = is_mut;
    slot->initialized = initialized;

    CtScope *s = ctx->scope;
    if (s->count == s->cap) {
        size_t ncap = s->cap == 0 ? 8 : s->cap * 2;
        CtBinding *next = ARENA_NEW_ARRAY(ctx->arena, CtBinding, ncap);
        if (next == NULL) {
            return NULL;
        }
        if (s->count > 0) {
            memcpy(next, s->items, s->count * sizeof(CtBinding));
        }
        s->items = next;
        s->cap = ncap;
    }
    s->items[s->count].name = name;
    s->items[s->count].slot = slot;
    s->count++;
    return slot;
}

static CtSlot *ct_define_runtime(CtCtx *ctx, SymId name, uint32_t rt_tid) {
    CtSlot *slot = ct_define(ctx, name, false, false, ct_unit());
    if (slot != NULL) {
        slot->runtime_type_id = rt_tid;
    }
    return slot;
}

static void ct_register_method_template(CtCtx *ctx, SymId target_struct,
                                        const AstItem *impl_item,
                                        const AstItem *method,
                                        bool capture_scope) {
    if (ctx->method_template_count == ctx->method_template_cap) {
        size_t ncap =
            ctx->method_template_cap == 0 ? 8 : ctx->method_template_cap * 2;
        CtMethodTemplate *next =
            ARENA_NEW_ARRAY(ctx->arena, CtMethodTemplate, ncap);
        if (next == NULL) {
            return;
        }
        if (ctx->method_template_count > 0) {
            memcpy(next, ctx->method_templates,
                   ctx->method_template_count * sizeof(CtMethodTemplate));
        }
        ctx->method_templates = next;
        ctx->method_template_cap = ncap;
    }

    CtCapturedBinding *caps = NULL;
    size_t cap_count = 0;
    if (capture_scope) {
        size_t cap_cap = 0;
        for (const CtScope *s = ctx->scope; s != NULL; s = s->parent) {
            for (size_t i = s->count; i > 0; i--) {
                const CtBinding *b = &s->items[i - 1];
                if (b->slot == NULL || !b->slot->initialized ||
                    b->slot->val.kind == CT_ERR ||
                    b->slot->val.kind == CT_REF) {
                    continue;
                }
                bool seen = false;
                for (size_t k = 0; k < cap_count; k++) {
                    if (caps[k].name == b->name) {
                        seen = true;
                        break;
                    }
                }
                if (seen) {
                    continue;
                }
                if (cap_count == cap_cap) {
                    size_t ncap = cap_cap == 0 ? 8 : cap_cap * 2;
                    CtCapturedBinding *next =
                        ARENA_NEW_ARRAY(ctx->arena, CtCapturedBinding, ncap);
                    if (next == NULL) {
                        break;
                    }
                    if (cap_count > 0) {
                        memcpy(next, caps,
                               cap_count * sizeof(CtCapturedBinding));
                    }
                    caps = next;
                    cap_cap = ncap;
                }
                caps[cap_count].name = b->name;
                caps[cap_count].val = b->slot->val;
                cap_count++;
            }
        }
    }

    CtMethodTemplate *mt = &ctx->method_templates[ctx->method_template_count++];
    mt->target_struct = target_struct;
    mt->impl_item = impl_item;
    mt->method = method;
    mt->captures = caps;
    mt->capture_count = cap_count;
}

static const CtMethodTemplate *ct_find_method_template(const CtCtx *ctx,
                                                       SymId target_struct,
                                                       SymId method_name) {
    if (target_struct == SYM_INVALID || method_name == SYM_INVALID) {
        return NULL;
    }
    for (size_t i = 0; i < ctx->method_template_count; i++) {
        if (ctx->method_templates[i].target_struct == target_struct &&
            ctx->method_templates[i].method->name == method_name) {
            return &ctx->method_templates[i];
        }
    }
    return NULL;
}

static const AstItem *ct_find_fn_any(const CtCtx *ctx, SymId name) {
    for (size_t i = 0; i < ctx->mod->item_count; i++) {
        const AstItem *it = ctx->mod->items[i];
        if ((it->kind == AST_ITEM_FN || it->kind == AST_ITEM_EXTERN_FN) &&
            it->name == name) {
            return it;
        }
    }
    for (size_t i = 0; i < ctx->gen_item_count; i++) {
        const AstItem *it = ctx->gen_items[i];
        if ((it->kind == AST_ITEM_FN || it->kind == AST_ITEM_EXTERN_FN) &&
            it->name == name) {
            return it;
        }
    }
    return NULL;
}

static const AstItem *ct_find_method_on_struct(const CtCtx *ctx,
                                               SymId struct_sym,
                                               SymId method_name) {
    for (size_t i = 0; i < ctx->mod->item_count; i++) {
        const AstItem *it = ctx->mod->items[i];
        if (it->kind == AST_ITEM_IMPL && it->param_count == 0 &&
            it->name == struct_sym) {
            for (size_t m = 0; m < it->method_count; m++) {
                if (it->methods[m]->name == method_name) {
                    return it->methods[m];
                }
            }
        }
    }
    for (size_t i = 0; i < ctx->gen_item_count; i++) {
        const AstItem *it = ctx->gen_items[i];
        if (it->kind == AST_ITEM_IMPL && it->param_count == 0 &&
            it->name == struct_sym) {
            for (size_t m = 0; m < it->method_count; m++) {
                if (it->methods[m]->name == method_name) {
                    return it->methods[m];
                }
            }
        }
    }
    return NULL;
}

static const AstItem *ct_find_trait(const CtCtx *ctx, SymId name) {
    for (size_t i = 0; i < ctx->mod->item_count; i++) {
        const AstItem *it = ctx->mod->items[i];
        if (it->kind == AST_ITEM_TRAIT && it->name == name) {
            return it;
        }
    }
    return NULL;
}

static uint32_t ct_resolve_ast_type(CtCtx *ctx, const AstType *ty);
static bool ct_unify_impl_target(CtCtx *ctx, const AstItem *tmpl,
                                 uint32_t concrete_tid, CtVal *out_bound);
static void ct_instantiate_trait_impl(CtCtx *ctx, const AstItem *tmpl,
                                      uint32_t target_tid,
                                      const CtVal *bound);

static SymId ct_type_sym_name(const CtCtx *ctx, const CtType *t) {
    if (t == NULL) {
        return SYM_INVALID;
    }
    if (t->kind == CT_TY_STRUCT || t->kind == CT_TY_ENUM) {
        return t->name;
    }
    if (t->kind == CT_TY_I8) {
        return ctx->sym_i8;
    }
    if (t->kind == CT_TY_I16) {
        return ctx->sym_i16;
    }
    if (t->kind == CT_TY_I32) {
        return ctx->sym_i32;
    }
    if (t->kind == CT_TY_U8) {
        return ctx->sym_u8;
    }
    if (t->kind == CT_TY_U16) {
        return ctx->sym_u16;
    }
    if (t->kind == CT_TY_USIZE) {
        return ctx->sym_usize;
    }
    if (t->kind == CT_TY_ISIZE) {
        return ctx->sym_isize;
    }
    if (t->kind == CT_TY_U32) {
        return ctx->sym_u32;
    }
    if (t->kind == CT_TY_U64) {
        return ctx->sym_u64;
    }
    if (t->kind == CT_TY_I64) {
        return ctx->sym_i64;
    }
    if (t->kind == CT_TY_F32) {
        return ctx->sym_f32;
    }
    if (t->kind == CT_TY_F64) {
        return ctx->sym_f64;
    }
    if (t->kind == CT_TY_BOOL) {
        return ctx->sym_bool;
    }
    return SYM_INVALID;
}

static bool ct_impl_matches_type(CtCtx *ctx, const AstItem *it, uint32_t tid,
                                 SymId tname) {
    if (it->param_count > 0) {
        return false;
    }
    if (it->target_type != NULL) {
        return ct_resolve_ast_type(ctx, it->target_type) == tid;
    }
    return tname != SYM_INVALID && it->name == tname;
}

static bool ct_has_concrete_trait_impl(CtCtx *ctx, uint32_t tid,
                                       SymId trait_name) {
    const CtType *t = ct_get_type(ctx, tid);
    if (t == NULL) {
        return false;
    }
    SymId tname = ct_type_sym_name(ctx, t);
    for (size_t i = 0; i < ctx->mod->item_count; i++) {
        const AstItem *it = ctx->mod->items[i];
        if (it->kind == AST_ITEM_IMPL && it->param_count == 0 &&
            it->trait_name == trait_name &&
            ct_impl_matches_type(ctx, it, tid, tname)) {
            return true;
        }
    }
    for (size_t i = 0; i < ctx->gen_item_count; i++) {
        const AstItem *it = ctx->gen_items[i];
        if (it->kind == AST_ITEM_IMPL && it->param_count == 0 &&
            it->trait_name == trait_name &&
            ct_impl_matches_type(ctx, it, tid, tname)) {
            return true;
        }
    }
    return false;
}

static bool ct_type_implements_trait(CtCtx *ctx, uint32_t tid,
                                     SymId trait_name) {
    if (ct_has_concrete_trait_impl(ctx, tid, trait_name)) {
        return true;
    }
    if (ctx->trait_check_depth >= 32 || ctx->impl_template_count == 0) {
        return false;
    }
    ctx->trait_check_depth++;
    for (size_t i = 0; i < ctx->impl_template_count; i++) {
        const AstItem *tmpl = ctx->impl_templates[i];
        if (tmpl->trait_name != trait_name) {
            continue;
        }
        CtVal *bound =
            ARENA_NEW_ARRAY(ctx->arena, CtVal, tmpl->param_count);
        if (bound == NULL) {
            continue;
        }
        if (ct_unify_impl_target(ctx, tmpl, tid, bound)) {
            ctx->trait_check_depth--;
            ct_instantiate_trait_impl(ctx, tmpl, tid, bound);
            return true;
        }
    }
    ctx->trait_check_depth--;
    return false;
}

static const AstItem *ct_find_fn(const CtCtx *ctx, SymId name) {
    for (size_t i = 0; i < ctx->mod->item_count; i++) {
        const AstItem *it = ctx->mod->items[i];
        if ((it->kind == AST_ITEM_FN || it->kind == AST_ITEM_EXTERN_FN) &&
            it->name == name) {
            return it;
        }
    }
    return NULL;
}

static CtVal ct_eval_expr(CtCtx *ctx, const AstExpr *expr);
static bool ct_eval_stmt(CtCtx *ctx, const AstStmt *stmt);
static CtVal ct_eval_block(CtCtx *ctx, const AstBlock *block);
static uint32_t ct_resolve_ast_type(CtCtx *ctx, const AstType *ty);
static AstType *ct_type_to_ast(CtCtx *ctx, uint32_t tid, Span span);
static AstType *expand_type(CtCtx *ctx, AstType *ty);
static AstBlock *expand_block(CtCtx *ctx, AstBlock *block);
static bool ct_validate_comptime_arg(CtCtx *ctx, const AstParam *param,
                                     CtVal val, Span span);
static bool expr_is_type_call(const CtCtx *ctx, const AstExpr *expr);
static bool expr_is_comptime_type_expr(CtCtx *ctx, const AstExpr *expr);

static void ct_type_format(const CtCtx *ctx, uint32_t tid, char *buf,
                           size_t buf_size, bool mangled) {
    const CtType *t = ct_get_type(ctx, tid);
    if (t == NULL) {
        (void)snprintf(buf, buf_size, "err");
        return;
    }
    switch (t->kind) {
    case CT_TY_ERROR:
        (void)snprintf(buf, buf_size, "err");
        break;
    case CT_TY_UNIT:
        (void)snprintf(buf, buf_size, "%s", mangled ? "unit" : "()");
        break;
    case CT_TY_BOOL:
        (void)snprintf(buf, buf_size, "bool");
        break;
    case CT_TY_I8:
        (void)snprintf(buf, buf_size, "i8");
        break;
    case CT_TY_I16:
        (void)snprintf(buf, buf_size, "i16");
        break;
    case CT_TY_I32:
        (void)snprintf(buf, buf_size, "i32");
        break;
    case CT_TY_U8:
        (void)snprintf(buf, buf_size, "u8");
        break;
    case CT_TY_U16:
        (void)snprintf(buf, buf_size, "u16");
        break;
    case CT_TY_USIZE:
        (void)snprintf(buf, buf_size, "usize");
        break;
    case CT_TY_ISIZE:
        (void)snprintf(buf, buf_size, "isize");
        break;
    case CT_TY_U32:
        (void)snprintf(buf, buf_size, "u32");
        break;
    case CT_TY_U64:
        (void)snprintf(buf, buf_size, "u64");
        break;
    case CT_TY_I64:
        (void)snprintf(buf, buf_size, "i64");
        break;
    case CT_TY_F32:
        (void)snprintf(buf, buf_size, "f32");
        break;
    case CT_TY_F64:
        (void)snprintf(buf, buf_size, "f64");
        break;
    case CT_TY_PTR: {
        char sub[128];
        ct_type_format(ctx, t->inner, sub, sizeof(sub), mangled);
        if (mangled) {
            (void)snprintf(buf, buf_size, "%s_%s", t->is_mut ? "pmut" : "pconst",
                           sub);
        } else {
            (void)snprintf(buf, buf_size, "%s%s",
                           t->is_mut ? "*mut " : "*const ", sub);
        }
        break;
    }
    case CT_TY_REF: {
        char sub[128];
        ct_type_format(ctx, t->inner, sub, sizeof(sub), mangled);
        if (mangled) {
            (void)snprintf(buf, buf_size, "%s_%s", t->is_mut ? "rmut" : "ref",
                           sub);
        } else {
            (void)snprintf(buf, buf_size, "%s%s", t->is_mut ? "&mut " : "&",
                           sub);
        }
        break;
    }
    case CT_TY_OPTION: {
        char sub[128];
        ct_type_format(ctx, t->inner, sub, sizeof(sub), mangled);
        if (mangled) {
            (void)snprintf(buf, buf_size, "opt_%s", sub);
        } else {
            (void)snprintf(buf, buf_size, "Option<%s>", sub);
        }
        break;
    }
    case CT_TY_RESULT: {
        char okb[96];
        char errb[96];
        ct_type_format(ctx, t->inner, okb, sizeof(okb), mangled);
        ct_type_format(ctx, t->err_ty, errb, sizeof(errb), mangled);
        if (mangled) {
            (void)snprintf(buf, buf_size, "res_%s_%s", okb, errb);
        } else {
            (void)snprintf(buf, buf_size, "Result<%s, %s>", okb, errb);
        }
        break;
    }
    case CT_TY_ARRAY: {
        char sub[128];
        ct_type_format(ctx, t->inner, sub, sizeof(sub), mangled);
        if (mangled) {
            (void)snprintf(buf, buf_size, "arr_%" PRIu64 "_%s", t->array_len,
                           sub);
        } else {
            (void)snprintf(buf, buf_size, "[%s; %" PRIu64 "]", sub,
                           t->array_len);
        }
        break;
    }
    case CT_TY_SLICE: {
        char sub[128];
        ct_type_format(ctx, t->inner, sub, sizeof(sub), mangled);
        if (mangled) {
            (void)snprintf(buf, buf_size, "slice_%s", sub);
        } else {
            (void)snprintf(buf, buf_size, "[%s]", sub);
        }
        break;
    }
    case CT_TY_STRUCT:
    case CT_TY_ENUM:
        (void)snprintf(buf, buf_size, "%s",
                       interner_cstr(ctx->interner, t->name));
        break;
    case CT_TY_FN_PTR:
        if (mangled) {
            (void)snprintf(buf, buf_size, "fnptr_%" PRIu32, tid);
        } else {
            size_t pos = 0;
            pos += (size_t)snprintf(buf + pos,
                                    pos < buf_size ? buf_size - pos : 0, "%sfn(",
                                    t->fn_is_unsafe ? "unsafe " : "");
            for (size_t i = 0; i < t->fn_param_count; i++) {
                if (i > 0 && pos < buf_size) {
                    pos += (size_t)snprintf(buf + pos, buf_size - pos, ", ");
                }
                char pb[64];
                ct_type_format(ctx, t->fn_params[i], pb, sizeof(pb), false);
                if (pos < buf_size) {
                    pos += (size_t)snprintf(buf + pos, buf_size - pos, "%s", pb);
                }
            }
            char rb[64];
            ct_type_format(ctx, t->fn_ret, rb, sizeof(rb), false);
            if (pos < buf_size) {
                (void)snprintf(buf + pos, buf_size - pos, ") -> %s", rb);
            }
        }
        break;
    }
}

static uint32_t ct_intern_fn_ptr(CtCtx *ctx, bool is_unsafe,
                                 const uint32_t *params, size_t param_count,
                                 uint32_t ret) {
    for (size_t i = 0; i < ctx->type_count; i++) {
        const CtType *t = &ctx->types[i];
        if (t->kind == CT_TY_FN_PTR && t->fn_is_unsafe == is_unsafe &&
            t->fn_ret == ret && t->fn_param_count == param_count) {
            bool same = true;
            for (size_t p = 0; p < param_count; p++) {
                if (t->fn_params[p] != params[p]) {
                    same = false;
                    break;
                }
            }
            if (same) {
                return (uint32_t)i;
            }
        }
    }
    CtType t;
    memset(&t, 0, sizeof(t));
    t.kind = CT_TY_FN_PTR;
    t.fn_is_unsafe = is_unsafe;
    t.fn_param_count = param_count;
    if (param_count > 0) {
        t.fn_params = ARENA_NEW_ARRAY(ctx->arena, uint32_t, param_count);
        memcpy(t.fn_params, params, param_count * sizeof(uint32_t));
    }
    t.fn_ret = ret;
    return ct_add_type(ctx, t);
}

static bool ct_type_is_npo(const CtCtx *ctx, uint32_t tid) {
    const CtType *t = ct_get_type(ctx, tid);
    if (t == NULL || t->kind != CT_TY_OPTION) {
        return false;
    }
    const CtType *in = ct_get_type(ctx, t->inner);
    if (in == NULL) {
        return false;
    }
    if (in->kind == CT_TY_FN_PTR) {
        return true;
    }
    if (in->kind != CT_TY_REF) {
        return false;
    }
    const CtType *ref_in = ct_get_type(ctx, in->inner);
    return ref_in == NULL || ref_in->kind != CT_TY_SLICE;
}

static void ct_type_layout(CtCtx *ctx, uint32_t tid, int depth,
                           size_t *out_size, size_t *out_align) {
    if (depth > 32) {
        *out_size = 0;
        *out_align = 1;
        return;
    }
    const CtType *t = ct_get_type(ctx, tid);
    if (t == NULL) {
        *out_size = 0;
        *out_align = 1;
        return;
    }
    switch (t->kind) {
    case CT_TY_ERROR:
    case CT_TY_UNIT:
        *out_size = 0;
        *out_align = 1;
        return;
    case CT_TY_BOOL:
    case CT_TY_I8:
    case CT_TY_U8:
        *out_size = 1;
        *out_align = 1;
        return;
    case CT_TY_I16:
    case CT_TY_U16:
        *out_size = 2;
        *out_align = 2;
        return;
    case CT_TY_I32:
    case CT_TY_U32:
    case CT_TY_F32:
        *out_size = 4;
        *out_align = 4;
        return;
    case CT_TY_U64:
    case CT_TY_I64:
    case CT_TY_F64:
        *out_size = 8;
        *out_align = 8;
        return;
    case CT_TY_USIZE:
    case CT_TY_ISIZE:
        *out_size = sizeof(size_t);
        *out_align = sizeof(size_t);
        return;
    case CT_TY_PTR:
        *out_size = sizeof(void *);
        *out_align = sizeof(void *);
        return;
    case CT_TY_FN_PTR:
        *out_size = sizeof(void (*)(void));
        *out_align = _Alignof(void (*)(void));
        return;
    case CT_TY_REF: {
        const CtType *in = ct_get_type(ctx, t->inner);
        if (in != NULL && in->kind == CT_TY_SLICE) {
            *out_size = sizeof(void *) + sizeof(size_t);
            *out_align = sizeof(void *);
            return;
        }
        *out_size = sizeof(void *);
        *out_align = sizeof(void *);
        return;
    }
    case CT_TY_SLICE:
        *out_size = 0;
        *out_align = 1;
        return;
    case CT_TY_OPTION: {
        if (ct_type_is_npo(ctx, tid)) {
            *out_size = sizeof(void *);
            *out_align = sizeof(void *);
            return;
        }
        size_t isz = 0;
        size_t ial = 1;
        ct_type_layout(ctx, t->inner, depth + 1, &isz, &ial);
        if (isz == 0) {
            *out_size = 1;
            *out_align = 1;
            return;
        }
        size_t off = (1 + ial - 1) & ~(ial - 1);
        size_t total = off + isz;
        total = (total + ial - 1) & ~(ial - 1);
        *out_size = total;
        *out_align = ial;
        return;
    }
    case CT_TY_RESULT: {
        size_t osz = 0, oal = 1, esz = 0, eal = 1;
        ct_type_layout(ctx, t->inner, depth + 1, &osz, &oal);
        ct_type_layout(ctx, t->err_ty, depth + 1, &esz, &eal);
        size_t psz = osz > esz ? osz : esz;
        size_t pal = oal > eal ? oal : eal;
        if (psz == 0) {
            *out_size = 1;
            *out_align = 1;
            return;
        }
        size_t off = (1 + pal - 1) & ~(pal - 1);
        size_t total = (off + psz + pal - 1) & ~(pal - 1);
        *out_size = total;
        *out_align = pal;
        return;
    }
    case CT_TY_ARRAY: {
        size_t esz = 0, eal = 1;
        ct_type_layout(ctx, t->inner, depth + 1, &esz, &eal);
        *out_size = esz * (size_t)t->array_len;
        *out_align = eal;
        return;
    }
    case CT_TY_STRUCT: {
        const AstItem *decl = t->decl;
        if (decl == NULL || decl->field_count == 0) {
            *out_size = 0;
            *out_align = 1;
            return;
        }
        size_t offset = 0;
        size_t max_al = 1;
        size_t non_zst = 0;
        for (size_t i = 0; i < decl->field_count; i++) {
            uint32_t ftid = ct_resolve_ast_type(ctx, decl->fields[i].type);
            size_t fsz = 0, fal = 1;
            ct_type_layout(ctx, ftid, depth + 1, &fsz, &fal);
            if (!t->is_extern_c && fsz == 0) {
                continue;
            }
            if (fal > max_al) {
                max_al = fal;
            }
            offset = (offset + fal - 1) & ~(fal - 1);
            offset += fsz;
            non_zst++;
        }
        if (non_zst == 0) {
            *out_size = 0;
            *out_align = 1;
            return;
        }
        *out_size = (offset + max_al - 1) & ~(max_al - 1);
        *out_align = max_al;
        return;
    }
    case CT_TY_ENUM: {
        const AstItem *decl = t->decl;
        size_t max_p = 0;
        size_t max_al = 4;
        if (decl != NULL) {
            for (size_t v = 0; v < decl->variant_count; v++) {
                size_t vo = 0;
                size_t val = 1;
                for (size_t p = 0; p < decl->variants[v].payload_count; p++) {
                    uint32_t ptid = ct_resolve_ast_type(
                        ctx, decl->variants[v].payload_types[p]);
                    size_t psz = 0, pal = 1;
                    ct_type_layout(ctx, ptid, depth + 1, &psz, &pal);
                    if (psz == 0) {
                        continue;
                    }
                    if (pal > val) {
                        val = pal;
                    }
                    vo = (vo + pal - 1) & ~(pal - 1);
                    vo += psz;
                }
                vo = (vo + val - 1) & ~(val - 1);
                if (vo > max_p) {
                    max_p = vo;
                }
                if (val > max_al) {
                    max_al = val;
                }
            }
        }
        if (max_p == 0) {
            *out_size = 4;
            *out_align = 4;
            return;
        }
        size_t off = (4 + max_al - 1) & ~(max_al - 1);
        *out_size = (off + max_p + max_al - 1) & ~(max_al - 1);
        *out_align = max_al;
        return;
    }
    }
}

static bool ct_struct_has_drop(const CtCtx *ctx, SymId struct_name) {
    for (size_t i = 0; i < ctx->mod->item_count; i++) {
        const AstItem *it = ctx->mod->items[i];
        if (it->kind == AST_ITEM_IMPL && it->param_count == 0 &&
            it->trait_name == SYM_INVALID && it->name == struct_name) {
            for (size_t m = 0; m < it->method_count; m++) {
                if (it->methods[m]->name == ctx->sym_drop) {
                    return true;
                }
            }
        }
    }
    for (size_t i = 0; i < ctx->gen_item_count; i++) {
        const AstItem *it = ctx->gen_items[i];
        if (it->kind == AST_ITEM_IMPL && it->param_count == 0 &&
            it->trait_name == SYM_INVALID && it->name == struct_name) {
            for (size_t m = 0; m < it->method_count; m++) {
                if (it->methods[m]->name == ctx->sym_drop) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool ct_type_needs_drop(CtCtx *ctx, uint32_t tid, int depth) {
    if (depth > 32) {
        return false;
    }
    const CtType *t = ct_get_type(ctx, tid);
    if (t == NULL) {
        return false;
    }
    switch (t->kind) {
    case CT_TY_ERROR:
    case CT_TY_UNIT:
    case CT_TY_BOOL:
    case CT_TY_I8:
    case CT_TY_I16:
    case CT_TY_I32:
    case CT_TY_U8:
    case CT_TY_U16:
    case CT_TY_USIZE:
    case CT_TY_ISIZE:
    case CT_TY_U32:
    case CT_TY_U64:
    case CT_TY_I64:
    case CT_TY_F32:
    case CT_TY_F64:
    case CT_TY_PTR:
    case CT_TY_FN_PTR:
    case CT_TY_REF:
    case CT_TY_SLICE:
        return false;
    case CT_TY_STRUCT: {
        if (ct_struct_has_drop(ctx, t->name)) {
            return true;
        }
        const AstItem *decl = t->decl;
        if (decl == NULL) {
            return false;
        }
        for (size_t i = 0; i < decl->field_count; i++) {
            uint32_t ftid = ct_resolve_ast_type(ctx, decl->fields[i].type);
            if (ct_type_needs_drop(ctx, ftid, depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case CT_TY_ENUM: {
        if (ct_struct_has_drop(ctx, t->name)) {
            return true;
        }
        const AstItem *decl = t->decl;
        if (decl == NULL) {
            return false;
        }
        for (size_t v = 0; v < decl->variant_count; v++) {
            for (size_t p = 0; p < decl->variants[v].payload_count; p++) {
                uint32_t ptid =
                    ct_resolve_ast_type(ctx, decl->variants[v].payload_types[p]);
                if (ct_type_needs_drop(ctx, ptid, depth + 1)) {
                    return true;
                }
            }
        }
        return false;
    }
    case CT_TY_OPTION:
        if (ct_type_is_npo(ctx, tid)) {
            return false;
        }
        return ct_type_needs_drop(ctx, t->inner, depth + 1);
    case CT_TY_RESULT:
        return ct_type_needs_drop(ctx, t->inner, depth + 1) ||
               ct_type_needs_drop(ctx, t->err_ty, depth + 1);
    case CT_TY_ARRAY:
        return t->array_len > 0 && ct_type_needs_drop(ctx, t->inner, depth + 1);
    }
    return false;
}

static bool ct_type_is_copy(CtCtx *ctx, uint32_t tid, int depth) {
    if (depth > 32) {
        return true;
    }
    const CtType *t = ct_get_type(ctx, tid);
    if (t == NULL) {
        return true;
    }
    switch (t->kind) {
    case CT_TY_ERROR:
    case CT_TY_UNIT:
    case CT_TY_BOOL:
    case CT_TY_I8:
    case CT_TY_I16:
    case CT_TY_I32:
    case CT_TY_U8:
    case CT_TY_U16:
    case CT_TY_USIZE:
    case CT_TY_ISIZE:
    case CT_TY_U32:
    case CT_TY_U64:
    case CT_TY_I64:
    case CT_TY_F32:
    case CT_TY_F64:
    case CT_TY_PTR:
    case CT_TY_FN_PTR:
        return true;
    case CT_TY_REF:
        return !t->is_mut;
    case CT_TY_SLICE:
        return false;
    case CT_TY_STRUCT: {
        if (ct_struct_has_drop(ctx, t->name)) {
            return false;
        }
        const AstItem *decl = t->decl;
        if (decl == NULL) {
            return true;
        }
        for (size_t i = 0; i < decl->field_count; i++) {
            uint32_t ftid = ct_resolve_ast_type(ctx, decl->fields[i].type);
            if (!ct_type_is_copy(ctx, ftid, depth + 1)) {
                return false;
            }
        }
        return true;
    }
    case CT_TY_ENUM: {
        if (ct_struct_has_drop(ctx, t->name)) {
            return false;
        }
        const AstItem *decl = t->decl;
        if (decl == NULL) {
            return true;
        }
        for (size_t v = 0; v < decl->variant_count; v++) {
            for (size_t p = 0; p < decl->variants[v].payload_count; p++) {
                uint32_t ptid =
                    ct_resolve_ast_type(ctx, decl->variants[v].payload_types[p]);
                if (!ct_type_is_copy(ctx, ptid, depth + 1)) {
                    return false;
                }
            }
        }
        return true;
    }
    case CT_TY_OPTION:
        return ct_type_is_copy(ctx, t->inner, depth + 1);
    case CT_TY_RESULT:
        return ct_type_is_copy(ctx, t->inner, depth + 1) &&
               ct_type_is_copy(ctx, t->err_ty, depth + 1);
    case CT_TY_ARRAY:
        return ct_type_is_copy(ctx, t->inner, depth + 1);
    }
    return true;
}

static bool ct_type_is_c_abi(const CtCtx *ctx, uint32_t tid) {
    const CtType *t = ct_get_type(ctx, tid);
    if (t == NULL) {
        return false;
    }
    switch (t->kind) {
    case CT_TY_BOOL:
    case CT_TY_I8:
    case CT_TY_I16:
    case CT_TY_I32:
    case CT_TY_U8:
    case CT_TY_U16:
    case CT_TY_USIZE:
    case CT_TY_ISIZE:
    case CT_TY_U32:
    case CT_TY_U64:
    case CT_TY_I64:
    case CT_TY_F32:
    case CT_TY_F64:
    case CT_TY_PTR:
    case CT_TY_FN_PTR:
        return true;
    case CT_TY_REF: {
        const CtType *in = ct_get_type(ctx, t->inner);
        return in == NULL || in->kind != CT_TY_SLICE;
    }
    case CT_TY_OPTION:
        return ct_type_is_npo(ctx, tid);
    case CT_TY_ARRAY:
        return ct_type_is_c_abi(ctx, t->inner);
    case CT_TY_STRUCT:
        return t->is_extern_c;
    default:
        return false;
    }
}

static uint32_t ct_eval_type_call_by_name(CtCtx *ctx, SymId fname,
                                          AstExpr *const *arg_exprs,
                                          size_t arg_count, Span span);

static uint32_t ct_resolve_ast_type(CtCtx *ctx, const AstType *ty) {
    if (ty == NULL) {
        return CT_TYID_ERROR;
    }
    switch (ty->kind) {
    case AST_TYPE_UNIT:
        return CT_TYID_UNIT;
    case AST_TYPE_TYPE:
    case AST_TYPE_DYN:
        return CT_TYID_ERROR;
    case AST_TYPE_PTR: {
        uint32_t in = ct_resolve_ast_type(ctx, ty->as.ptr.pointee);
        return in != CT_TYID_ERROR ? ct_intern_ptr(ctx, ty->as.ptr.is_mut, in)
                                   : CT_TYID_ERROR;
    }
    case AST_TYPE_REF: {
        uint32_t in = ct_resolve_ast_type(ctx, ty->as.ref.inner);
        return in != CT_TYID_ERROR ? ct_intern_ref(ctx, ty->as.ref.is_mut, in)
                                   : CT_TYID_ERROR;
    }
    case AST_TYPE_CALL:
        return ct_eval_type_call_by_name(ctx, ty->as.type_call.callee,
                                         ty->as.type_call.args,
                                         ty->as.type_call.arg_count, ty->span);
    case AST_TYPE_ARRAY: {
        uint32_t elem = ct_resolve_ast_type(ctx, ty->as.array.elem);
        if (elem == CT_TYID_ERROR) {
            return CT_TYID_ERROR;
        }
        CtVal lv = ct_eval_expr(ctx, ty->as.array.len_expr);
        if (lv.kind != CT_INT || lv.as.int_val < 0) {
            if (lv.kind != CT_ERR) {
                diag_error(ctx->diags, "E0504", ty->as.array.len_expr->span,
                           "array length must evaluate to a non-negative "
                           "integer");
            }
            return CT_TYID_ERROR;
        }
        return ct_intern_array(ctx, elem, (uint64_t)lv.as.int_val);
    }
    case AST_TYPE_SLICE: {
        uint32_t elem = ct_resolve_ast_type(ctx, ty->as.slice_elem);
        return elem != CT_TYID_ERROR ? ct_intern_slice(ctx, elem)
                                     : CT_TYID_ERROR;
    }
    case AST_TYPE_FN_PTR: {
        uint32_t *pts = NULL;
        if (ty->as.fn_ptr.param_count > 0) {
            pts = ARENA_NEW_ARRAY(ctx->arena, uint32_t,
                                  ty->as.fn_ptr.param_count);
            for (size_t i = 0; i < ty->as.fn_ptr.param_count; i++) {
                pts[i] =
                    ct_resolve_ast_type(ctx, ty->as.fn_ptr.param_types[i]);
                if (pts[i] == CT_TYID_ERROR) {
                    return CT_TYID_ERROR;
                }
            }
        }
        uint32_t rt = ct_resolve_ast_type(ctx, ty->as.fn_ptr.ret_type);
        if (rt == CT_TYID_ERROR) {
            return CT_TYID_ERROR;
        }
        return ct_intern_fn_ptr(ctx, ty->as.fn_ptr.is_unsafe, pts,
                                ty->as.fn_ptr.param_count, rt);
    }
    case AST_TYPE_NAMED: {
        SymId name = ty->as.named.name;
        if (name == ctx->sym_str) {
            return ct_intern_slice(ctx, CT_TYID_U8);
        }
        if (name == ctx->sym_option && ty->as.named.type_arg_count == 1) {
            uint32_t in = ct_resolve_ast_type(ctx, ty->as.named.type_args[0]);
            return in != CT_TYID_ERROR ? ct_intern_option(ctx, in)
                                       : CT_TYID_ERROR;
        }
        if (name == ctx->sym_result && ty->as.named.type_arg_count == 2) {
            uint32_t ok = ct_resolve_ast_type(ctx, ty->as.named.type_args[0]);
            uint32_t err = ct_resolve_ast_type(ctx, ty->as.named.type_args[1]);
            return (ok != CT_TYID_ERROR && err != CT_TYID_ERROR)
                       ? ct_intern_result(ctx, ok, err)
                       : CT_TYID_ERROR;
        }
        /* Check active comptime scope first (e.g. `T: type` or `let P = Pair(i32)`) */
        CtSlot *slot = ct_lookup(ctx, name);
        if (slot != NULL && slot->initialized && slot->val.kind == CT_TYPE) {
            return slot->val.as.type_id;
        }
        if (name == ctx->sym_self_type &&
            ctx->cur_self_type_id != CT_TYID_ERROR) {
            return ctx->cur_self_type_id;
        }
        return ct_find_named_type(ctx, name);
    }
    }
    return CT_TYID_ERROR;
}

static AstType *ct_type_to_ast(CtCtx *ctx, uint32_t tid, Span span) {
    const CtType *t = ct_get_type(ctx, tid);
    if (t == NULL) {
        return NULL;
    }
    AstType *out = ARENA_NEW(ctx->arena, AstType);
    if (out == NULL) {
        return NULL;
    }
    out->span = span;
    switch (t->kind) {
    case CT_TY_UNIT:
        out->kind = AST_TYPE_UNIT;
        return out;
    case CT_TY_BOOL:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_bool;
        return out;
    case CT_TY_I8:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_i8;
        return out;
    case CT_TY_I16:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_i16;
        return out;
    case CT_TY_I32:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_i32;
        return out;
    case CT_TY_U8:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_u8;
        return out;
    case CT_TY_U16:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_u16;
        return out;
    case CT_TY_USIZE:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_usize;
        return out;
    case CT_TY_ISIZE:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_isize;
        return out;
    case CT_TY_U32:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_u32;
        return out;
    case CT_TY_U64:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_u64;
        return out;
    case CT_TY_I64:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_i64;
        return out;
    case CT_TY_F32:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_f32;
        return out;
    case CT_TY_F64:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_f64;
        return out;
    case CT_TY_PTR:
        out->kind = AST_TYPE_PTR;
        out->as.ptr.is_mut = t->is_mut;
        out->as.ptr.pointee = ct_type_to_ast(ctx, t->inner, span);
        return out;
    case CT_TY_REF:
        out->kind = AST_TYPE_REF;
        out->as.ref.is_mut = t->is_mut;
        out->as.ref.lifetime = SYM_INVALID;
        out->as.ref.inner = ct_type_to_ast(ctx, t->inner, span);
        return out;
    case CT_TY_OPTION: {
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_option;
        out->as.named.type_args = ARENA_NEW_ARRAY(ctx->arena, AstType *, 1);
        out->as.named.type_args[0] = ct_type_to_ast(ctx, t->inner, span);
        out->as.named.type_arg_count = 1;
        return out;
    }
    case CT_TY_RESULT: {
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = ctx->sym_result;
        out->as.named.type_args = ARENA_NEW_ARRAY(ctx->arena, AstType *, 2);
        out->as.named.type_args[0] = ct_type_to_ast(ctx, t->inner, span);
        out->as.named.type_args[1] = ct_type_to_ast(ctx, t->err_ty, span);
        out->as.named.type_arg_count = 2;
        return out;
    }
    case CT_TY_ARRAY: {
        out->kind = AST_TYPE_ARRAY;
        out->as.array.elem = ct_type_to_ast(ctx, t->inner, span);
        AstExpr *le = ARENA_NEW(ctx->arena, AstExpr);
        if (le != NULL) {
            le->kind = AST_EXPR_INT_LIT;
            le->span = span;
            le->as.int_val = t->array_len;
        }
        out->as.array.len_expr = le;
        return out;
    }
    case CT_TY_SLICE:
        out->kind = AST_TYPE_SLICE;
        out->as.slice_elem = ct_type_to_ast(ctx, t->inner, span);
        return out;
    case CT_TY_STRUCT:
    case CT_TY_ENUM:
        out->kind = AST_TYPE_NAMED;
        out->as.named.name = t->name;
        return out;
    case CT_TY_FN_PTR:
        out->kind = AST_TYPE_FN_PTR;
        out->as.fn_ptr.is_unsafe = t->fn_is_unsafe;
        out->as.fn_ptr.param_count = t->fn_param_count;
        if (t->fn_param_count > 0) {
            out->as.fn_ptr.param_types =
                ARENA_NEW_ARRAY(ctx->arena, AstType *, t->fn_param_count);
            for (size_t i = 0; i < t->fn_param_count; i++) {
                out->as.fn_ptr.param_types[i] =
                    ct_type_to_ast(ctx, t->fn_params[i], span);
            }
        }
        out->as.fn_ptr.ret_type = ct_type_to_ast(ctx, t->fn_ret, span);
        return out;
    default:
        return NULL;
    }
}

static CtSlot *ct_eval_place(CtCtx *ctx, const AstExpr *expr,
                             bool *out_is_mut) {
    if (expr == NULL) {
        return NULL;
    }
    if (expr->kind == AST_EXPR_IDENT) {
        CtSlot *slot = ct_lookup(ctx, expr->as.ident);
        if (slot == NULL) {
            diag_error(ctx->diags, "E0504", expr->span,
                       "undefined variable '%s' in comptime",
                       interner_cstr(ctx->interner, expr->as.ident));
            return NULL;
        }
        if (out_is_mut != NULL) {
            *out_is_mut = slot->is_mut;
        }
        return slot;
    }
    if (expr->kind == AST_EXPR_UNARY && expr->as.unary.op == AST_UN_DEREF) {
        CtVal rv = ct_eval_expr(ctx, expr->as.unary.operand);
        if (rv.kind != CT_REF || rv.as.ref.slot == NULL) {
            if (rv.kind != CT_ERR) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "cannot dereference non-reference value in comptime");
            }
            return NULL;
        }
        if (out_is_mut != NULL) {
            *out_is_mut = rv.as.ref.is_mut;
        }
        return rv.as.ref.slot;
    }
    diag_error(ctx->diags, "E0504", expr->span,
               "invalid place expression in comptime");
    return NULL;
}

static SymId ct_mangle_call(CtCtx *ctx, SymId fn_name, const CtVal *args,
                            size_t arg_count) {
    char buf[512];
    size_t len = (size_t)snprintf(buf, sizeof(buf), "%s",
                                  interner_cstr(ctx->interner, fn_name));
    for (size_t i = 0; i < arg_count && len + 4 < sizeof(buf); i++) {
        char part[128];
        if (args[i].kind == CT_TYPE) {
            ct_type_format(ctx, args[i].as.type_id, part, sizeof(part), true);
        } else if (args[i].kind == CT_INT) {
            if (args[i].as.int_val < 0) {
                uint64_t mag = (uint64_t)(-(args[i].as.int_val + 1)) + 1ULL;
                (void)snprintf(part, sizeof(part), "neg%" PRIu64, mag);
            } else {
                (void)snprintf(part, sizeof(part), "%" PRId64,
                               args[i].as.int_val);
            }
        } else if (args[i].kind == CT_BOOL) {
            (void)snprintf(part, sizeof(part), "%s",
                           args[i].as.bool_val ? "true" : "false");
        } else {
            (void)snprintf(part, sizeof(part), "arg%zu", i);
        }
        int n = snprintf(buf + len, sizeof(buf) - len, "__%s", part);
        if (n > 0) {
            len += (size_t)n;
        }
    }
    return interner_intern(ctx->interner, buf,
                           len < sizeof(buf) ? len : sizeof(buf) - 1);
}

SymId ct_mangle_sym(CtCtx *ctx, SymId fn_name, const CtVal *args,
                    size_t arg_count) {
    return ct_mangle_call(ctx, fn_name, args, arg_count);
}

static CtVal ct_eval_type_intrinsic(CtCtx *ctx, uint32_t tid, SymId method,
                                    AstExpr *const *args, size_t arg_count,
                                    Span span) {
    const char *mname = interner_cstr(ctx->interner, method);
    if (mname == NULL) {
        diag_error(ctx->diags, "E0504", span,
                   "unknown type reflection intrinsic");
        return ct_err();
    }
    if (strcmp(mname, "implements") == 0) {
        if (arg_count != 1 || args == NULL || args[0] == NULL ||
            args[0]->kind != AST_EXPR_IDENT) {
            diag_error(ctx->diags, "E0504", span,
                       "implements() expects 1 trait name argument");
            return ct_err();
        }
        SymId trait_name = args[0]->as.ident;
        if (ct_find_trait(ctx, trait_name) == NULL) {
            diag_error(ctx->diags, "E0504", args[0]->span,
                       "unknown trait '%s' in implements()",
                       interner_cstr(ctx->interner, trait_name));
            return ct_err();
        }
        return ct_bool(ct_type_implements_trait(ctx, tid, trait_name));
    }
    if (arg_count != 0) {
        diag_error(ctx->diags, "E0504", span,
                   "type reflection method '%s' expects 0 arguments", mname);
        return ct_err();
    }
    if (strcmp(mname, "name") == 0) {
        char nbuf[256];
        ct_type_format(ctx, tid, nbuf, sizeof(nbuf), false);
        return ct_str(interner_intern(ctx->interner, nbuf, strlen(nbuf)));
    }
    if (strcmp(mname, "size") == 0) {
        size_t sz = 0, al = 1;
        ct_type_layout(ctx, tid, 0, &sz, &al);
        return ct_int((int64_t)sz);
    }
    if (strcmp(mname, "align") == 0) {
        size_t sz = 0, al = 1;
        ct_type_layout(ctx, tid, 0, &sz, &al);
        return ct_int((int64_t)al);
    }
    if (strcmp(mname, "needs_drop") == 0) {
        return ct_bool(ct_type_needs_drop(ctx, tid, 0));
    }
    if (strcmp(mname, "is_copy") == 0) {
        return ct_bool(ct_type_is_copy(ctx, tid, 0));
    }
    if (strcmp(mname, "is_c_abi") == 0) {
        return ct_bool(ct_type_is_c_abi(ctx, tid));
    }
    if (strcmp(mname, "is_option") == 0) {
        const CtType *t = ct_get_type(ctx, tid);
        return ct_bool(t != NULL && t->kind == CT_TY_OPTION);
    }
    if (strcmp(mname, "is_result") == 0) {
        const CtType *t = ct_get_type(ctx, tid);
        return ct_bool(t != NULL && t->kind == CT_TY_RESULT);
    }
    if (strcmp(mname, "unwrap_type") == 0) {
        const CtType *t = ct_get_type(ctx, tid);
        if (t == NULL || t->kind != CT_TY_OPTION) {
            char nbuf[128];
            ct_type_format(ctx, tid, nbuf, sizeof(nbuf), false);
            diag_error(ctx->diags, "E0504", span,
                       "unwrap_type() requires an Option<T> type, found '%s'",
                       nbuf);
            return ct_err();
        }
        return ct_type_val(t->inner);
    }
    if (strcmp(mname, "ok_type") == 0 || strcmp(mname, "err_type") == 0) {
        const CtType *t = ct_get_type(ctx, tid);
        if (t == NULL || t->kind != CT_TY_RESULT) {
            char nbuf[128];
            ct_type_format(ctx, tid, nbuf, sizeof(nbuf), false);
            diag_error(ctx->diags, "E0504", span,
                       "%s() requires a Result<T, E> type, found '%s'", mname,
                       nbuf);
            return ct_err();
        }
        return ct_type_val(strcmp(mname, "ok_type") == 0 ? t->inner
                                                         : t->err_ty);
    }
    diag_error(ctx->diags, "E0504", span,
               "unknown type reflection intrinsic '%s'", mname);
    return ct_err();
}

static bool ct_param_is_trait_bounded(const CtCtx *ctx, const AstParam *param) {
    if (param == NULL || param->type == NULL) {
        return false;
    }
    if (param->extra_bound_count > 0) {
        return true;
    }
    return param->type->kind == AST_TYPE_NAMED &&
           ct_find_trait(ctx, param->type->as.named.name) != NULL;
}

static CtVal ct_coerce_comptime_arg(const CtCtx *ctx, const AstParam *param,
                                    CtVal val) {
    if (val.kind == CT_UNIT && param != NULL && param->type != NULL) {
        if (param->type->kind == AST_TYPE_TYPE ||
            ct_param_is_trait_bounded(ctx, param)) {
            return ct_type_val(CT_TYID_UNIT);
        }
    }
    return val;
}

static CtVal ct_eval_fn_invocation(CtCtx *ctx, const AstItem *fn,
                                   const CtVal *arg_vals, size_t arg_count,
                                   Span span) {
    if (fn->kind == AST_ITEM_EXTERN_FN || fn->body == NULL) {
        diag_error(ctx->diags, "E0504", span,
                   "cannot call extern \"C\" function '%s' in comptime",
                   interner_cstr(ctx->interner, fn->name));
        return ct_err();
    }
    if (arg_count != fn->param_count) {
        diag_error(ctx->diags, "E0504", span,
                   "function '%s' expects %zu argument(s), found %zu in "
                   "comptime",
                   interner_cstr(ctx->interner, fn->name), fn->param_count,
                   arg_count);
        return ct_err();
    }
    if (ctx->call_depth >= CT_MAX_CALL_DEPTH) {
        diag_error(ctx->diags, "E0504", span,
                   "comptime call recursion depth exceeded");
        return ct_err();
    }

    CtVal *norm_args = NULL;
    if (arg_count > 0) {
        norm_args = ARENA_NEW_ARRAY(ctx->arena, CtVal, arg_count);
        if (norm_args == NULL) {
            return ct_err();
        }
        for (size_t i = 0; i < arg_count; i++) {
            norm_args[i] =
                ct_coerce_comptime_arg(ctx, &fn->params[i], arg_vals[i]);
        }
    }
    arg_vals = norm_args;

    bool is_type_fn = (fn->ret_type != NULL && fn->ret_type->kind == AST_TYPE_TYPE);
    for (size_t i = 0; i < arg_count; i++) {
        if (is_type_fn || fn->params[i].is_comptime) {
            if (!ct_validate_comptime_arg(ctx, &fn->params[i], arg_vals[i],
                                          span)) {
                return ct_err();
            }
        }
    }
    if (is_type_fn) {
        /* Memoize `(fn_name, arg_vals)` -> canonical TypeId */
        for (size_t i = 0; i < ctx->memo_count; i++) {
            const CtTypeMemo *m = &ctx->memos[i];
            if (m->fn_name == fn->name && m->arg_count == arg_count) {
                bool same = true;
                for (size_t a = 0; a < arg_count; a++) {
                    if (!ct_val_equal(m->args[a], arg_vals[a])) {
                        same = false;
                        break;
                    }
                }
                if (same) {
                    return ct_type_val(m->result_type_id);
                }
            }
        }
    }

    CtScope *saved_scope = ctx->scope;
    bool saved_returned = ctx->returned;
    bool saved_broke = ctx->broke;
    bool saved_continued = ctx->continued;
    uint32_t saved_loop_depth = ctx->loop_depth;
    CtVal saved_ret_val = ctx->ret_val;
    SymId saved_pending = ctx->pending_struct_name;
    uint32_t saved_mod_id = ctx->cur_mod_id;

    ctx->scope = NULL;
    ctx->returned = false;
    ctx->broke = false;
    ctx->continued = false;
    ctx->loop_depth = 0;
    ctx->ret_val = ct_unit();
    ctx->cur_mod_id = fn->owner_mod_id;
    ctx->call_depth++;
    if (is_type_fn) {
        ctx->pending_struct_name =
            ct_mangle_call(ctx, fn->name, arg_vals, arg_count);
    }

    ct_push_scope(ctx);
    for (size_t i = 0; i < fn->param_count; i++) {
        CtVal av = arg_vals[i];
        if (fn->params[i].type != NULL &&
            fn->params[i].type->kind == AST_TYPE_TYPE && av.kind == CT_UNIT) {
            av = ct_type_val(CT_TYID_UNIT);
        }
        (void)ct_define(ctx, fn->params[i].name, false, true, av);
    }
    CtVal body_val = ct_eval_block(ctx, fn->body);
    CtVal result = ctx->returned ? ctx->ret_val : body_val;
    ct_pop_scope(ctx);

    ctx->call_depth--;
    ctx->scope = saved_scope;
    ctx->returned = saved_returned;
    ctx->broke = saved_broke;
    ctx->continued = saved_continued;
    ctx->loop_depth = saved_loop_depth;
    ctx->ret_val = saved_ret_val;
    ctx->pending_struct_name = saved_pending;
    ctx->cur_mod_id = saved_mod_id;

    if (is_type_fn && result.kind == CT_TYPE) {
        if (ctx->memo_count == ctx->memo_cap) {
            size_t ncap = ctx->memo_cap == 0 ? 8 : ctx->memo_cap * 2;
            CtTypeMemo *next = ARENA_NEW_ARRAY(ctx->arena, CtTypeMemo, ncap);
            if (next != NULL) {
                if (ctx->memo_count > 0) {
                    memcpy(next, ctx->memos,
                           ctx->memo_count * sizeof(CtTypeMemo));
                }
                ctx->memos = next;
                ctx->memo_cap = ncap;
            }
        }
        if (ctx->memo_count < ctx->memo_cap) {
            CtVal *saved_args = NULL;
            if (arg_count > 0) {
                saved_args = ARENA_NEW_ARRAY(ctx->arena, CtVal, arg_count);
                if (saved_args != NULL) {
                    memcpy(saved_args, arg_vals, arg_count * sizeof(CtVal));
                }
            }
            ctx->memos[ctx->memo_count].fn_name = fn->name;
            ctx->memos[ctx->memo_count].args = saved_args;
            ctx->memos[ctx->memo_count].arg_count = arg_count;
            ctx->memos[ctx->memo_count].result_type_id = result.as.type_id;
            ctx->memo_count++;
        }
    }

    return result;
}

static uint32_t ct_eval_type_call_by_name(CtCtx *ctx, SymId fname,
                                          AstExpr *const *arg_exprs,
                                          size_t arg_count, Span span) {
    const AstItem *fn = ct_find_fn(ctx, fname);
    if (fn == NULL) {
        diag_error(ctx->diags, "E0504", span,
                   "unknown type-generating function '%s'",
                   interner_cstr(ctx->interner, fname));
        return CT_TYID_ERROR;
    }
    CtVal *arg_vals = NULL;
    if (arg_count > 0) {
        arg_vals = ARENA_NEW_ARRAY(ctx->arena, CtVal, arg_count);
        if (arg_vals == NULL) {
            return CT_TYID_ERROR;
        }
        for (size_t i = 0; i < arg_count; i++) {
            arg_vals[i] = ct_eval_expr(ctx, arg_exprs[i]);
            if (arg_vals[i].kind == CT_ERR) {
                return CT_TYID_ERROR;
            }
        }
    }
    CtVal res = ct_eval_fn_invocation(ctx, fn, arg_vals, arg_count, span);
    if (res.kind != CT_TYPE) {
        if (res.kind != CT_ERR) {
            diag_error(ctx->diags, "E0504", span,
                       "function '%s' did not return a type value",
                       interner_cstr(ctx->interner, fname));
        }
        return CT_TYID_ERROR;
    }
    return res.as.type_id;
}

static const char *ct_host_target_os(void) {
#if defined(__linux__)
    return "linux";
#elif defined(__APPLE__)
    return "macos";
#elif defined(_WIN32)
    return "windows";
#elif defined(__FreeBSD__)
    return "freebsd";
#elif defined(__OpenBSD__)
    return "openbsd";
#elif defined(__NetBSD__)
    return "netbsd";
#else
    return "unknown";
#endif
}

static const char *ct_host_target_arch(void) {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "aarch64";
#elif defined(__i386__) || defined(_M_IX86)
    return "x86";
#elif defined(__arm__) || defined(_M_ARM)
    return "arm";
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 64)
    return "riscv64";
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 32)
    return "riscv32";
#elif defined(__wasm32__)
    return "wasm32";
#elif defined(__wasm64__)
    return "wasm64";
#else
    return "unknown";
#endif
}

static bool expr_is_config_call(const CtCtx *ctx, const AstExpr *expr) {
    if (expr == NULL || expr->kind != AST_EXPR_CALL ||
        expr->as.call.callee == NULL ||
        expr->as.call.callee->kind != AST_EXPR_FIELD) {
        return false;
    }
    const AstExpr *base = expr->as.call.callee->as.field.base;
    if (base == NULL || base->kind != AST_EXPR_IDENT) {
        return false;
    }
    if (base->as.ident != ctx->sym_config ||
        ct_lookup(ctx, ctx->sym_config) != NULL) {
        return false;
    }
    SymId field = expr->as.call.callee->as.field.field;
    return field == ctx->sym_feature || field == ctx->sym_target_os ||
           field == ctx->sym_target_arch || field == ctx->sym_target_ptr_width;
}

static CtVal ct_eval_config_call(CtCtx *ctx, const AstExpr *expr) {
    SymId field = expr->as.call.callee->as.field.field;
    if (field == ctx->sym_feature) {
        if (expr->as.call.arg_count != 1) {
            diag_error(ctx->diags, "E0504", expr->span,
                       "config.feature() expects 1 string argument, found %zu",
                       expr->as.call.arg_count);
            return ct_err();
        }
        CtVal arg = ct_eval_expr(ctx, expr->as.call.args[0]);
        if (arg.kind == CT_ERR) {
            return ct_err();
        }
        if (arg.kind != CT_STR) {
            diag_error(ctx->diags, "E0504", expr->as.call.args[0]->span,
                       "config.feature() argument must be a string literal");
            return ct_err();
        }
        const char *fname = interner_cstr(ctx->interner, arg.as.str_sym);
        bool enabled = false;
        if (ctx->config != NULL && fname != NULL) {
            for (size_t i = 0; i < ctx->config->enabled_feature_count; i++) {
                if (ctx->config->enabled_features[i] != NULL &&
                    strcmp(ctx->config->enabled_features[i], fname) == 0) {
                    enabled = true;
                    break;
                }
            }
        }
        return ct_bool(enabled);
    }

    if (field == ctx->sym_target_os) {
        if (expr->as.call.arg_count != 0) {
            diag_error(ctx->diags, "E0504", expr->span,
                       "config.target_os() expects 0 arguments, found %zu",
                       expr->as.call.arg_count);
            return ct_err();
        }
        const char *os = (ctx->config != NULL && ctx->config->target_os != NULL)
                             ? ctx->config->target_os
                             : ct_host_target_os();
        return ct_str(interner_intern_cstr(ctx->interner, os));
    }

    if (field == ctx->sym_target_arch) {
        if (expr->as.call.arg_count != 0) {
            diag_error(ctx->diags, "E0504", expr->span,
                       "config.target_arch() expects 0 arguments, found %zu",
                       expr->as.call.arg_count);
            return ct_err();
        }
        const char *arch =
            (ctx->config != NULL && ctx->config->target_arch != NULL)
                ? ctx->config->target_arch
                : ct_host_target_arch();
        return ct_str(interner_intern_cstr(ctx->interner, arch));
    }

    if (field == ctx->sym_target_ptr_width) {
        if (expr->as.call.arg_count != 0) {
            diag_error(
                ctx->diags, "E0504", expr->span,
                "config.target_ptr_width() expects 0 arguments, found %zu",
                expr->as.call.arg_count);
            return ct_err();
        }
        uint32_t bits =
            (ctx->config != NULL && ctx->config->target_ptr_width != 0)
                ? ctx->config->target_ptr_width
                : (uint32_t)(sizeof(void *) * 8u);
        return ct_int((int64_t)bits);
    }

    diag_error(ctx->diags, "E0504", expr->span,
               "unknown config query 'config.%s()'",
               interner_cstr(ctx->interner, field));
    return ct_err();
}

static CtVal ct_eval_call(CtCtx *ctx, const AstExpr *expr) {
    if (expr_is_config_call(ctx, expr)) {
        return ct_eval_config_call(ctx, expr);
    }
    if (expr->as.call.callee->kind == AST_EXPR_FIELD) {
        const AstExpr *fbase = expr->as.call.callee->as.field.base;
        CtVal base = (fbase->kind == AST_EXPR_UNIT_LIT)
                         ? ct_type_val(CT_TYID_UNIT)
                         : ct_eval_expr(ctx, fbase);
        if (base.kind == CT_ERR) {
            return ct_err();
        }
        if (base.kind == CT_TYPE) {
            return ct_eval_type_intrinsic(
                ctx, base.as.type_id, expr->as.call.callee->as.field.field,
                expr->as.call.args, expr->as.call.arg_count, expr->span);
        }
        diag_error(ctx->diags, "E0504", expr->span,
                   "unsupported method call in comptime");
        return ct_err();
    }

    if (expr->as.call.callee->kind != AST_EXPR_IDENT) {
        diag_error(ctx->diags, "E0504", expr->span,
                   "unsupported callee in comptime call");
        return ct_err();
    }
    SymId fname = expr->as.call.callee->as.ident;
    const AstItem *fn = ct_find_fn(ctx, fname);
    if (fn == NULL) {
        diag_error(ctx->diags, "E0504", expr->span,
                   "unknown function '%s' in comptime",
                   interner_cstr(ctx->interner, fname));
        return ct_err();
    }

    CtVal *arg_vals = NULL;
    if (expr->as.call.arg_count > 0) {
        arg_vals = ARENA_NEW_ARRAY(ctx->arena, CtVal, expr->as.call.arg_count);
        if (arg_vals == NULL) {
            return ct_err();
        }
        for (size_t i = 0; i < expr->as.call.arg_count; i++) {
            arg_vals[i] = ct_eval_expr(ctx, expr->as.call.args[i]);
            if (arg_vals[i].kind == CT_ERR) {
                return ct_err();
            }
        }
    }

    return ct_eval_fn_invocation(ctx, fn, arg_vals, expr->as.call.arg_count,
                                 expr->span);
}

static bool fn_is_generic_runtime(const AstItem *fn);

static void ct_copy_impl_lifetimes(Arena *arena, AstItem *impl_item,
                                   const AstItem *struct_item) {
    if (impl_item == NULL || struct_item == NULL ||
        struct_item->lifetime_param_count == 0) {
        return;
    }
    size_t n = struct_item->lifetime_param_count;
    impl_item->lifetime_params = ARENA_NEW_ARRAY(arena, SymId, n);
    impl_item->lifetime_param_spans = ARENA_NEW_ARRAY(arena, Span, n);
    impl_item->lifetime_param_count = n;
    memcpy(impl_item->lifetime_params, struct_item->lifetime_params,
           n * sizeof(SymId));
    memcpy(impl_item->lifetime_param_spans, struct_item->lifetime_param_spans,
           n * sizeof(Span));

    impl_item->target_lifetime_args = ARENA_NEW_ARRAY(arena, SymId, n);
    impl_item->target_lifetime_arg_spans = ARENA_NEW_ARRAY(arena, Span, n);
    impl_item->target_lifetime_arg_count = n;
    memcpy(impl_item->target_lifetime_args, struct_item->lifetime_params,
           n * sizeof(SymId));
    memcpy(impl_item->target_lifetime_arg_spans,
           struct_item->lifetime_param_spans, n * sizeof(Span));
}

static CtVal ct_eval_anon_struct(CtCtx *ctx, const AstExpr *expr) {
    SymId sname = ctx->pending_struct_name;
    if (sname == SYM_INVALID) {
        char buf[64];
        (void)snprintf(buf, sizeof(buf), "__anon_struct_%" PRIu32,
                       ctx->next_anon_struct_id++);
        sname = interner_intern(ctx->interner, buf, strlen(buf));
    }

    /* Check if struct with this exact name was already generated */
    uint32_t existing = ct_find_named_type(ctx, sname);
    if (existing != CT_TYID_ERROR) {
        return ct_type_val(existing);
    }

    AstItem *sitem = ARENA_NEW(ctx->arena, AstItem);
    if (sitem == NULL) {
        return ct_err();
    }
    sitem->kind = AST_ITEM_STRUCT;
    sitem->owner_mod_id = ctx->cur_mod_id;
    sitem->span = expr->span;
    sitem->name = sname;
    sitem->name_span = expr->span;
    if (expr->as.anon_struct.lifetime_param_count > 0) {
        size_t n = expr->as.anon_struct.lifetime_param_count;
        sitem->lifetime_params = ARENA_NEW_ARRAY(ctx->arena, SymId, n);
        sitem->lifetime_param_spans = ARENA_NEW_ARRAY(ctx->arena, Span, n);
        sitem->lifetime_param_count = n;
        memcpy(sitem->lifetime_params, expr->as.anon_struct.lifetime_params,
               n * sizeof(SymId));
        memcpy(sitem->lifetime_param_spans,
               expr->as.anon_struct.lifetime_param_spans, n * sizeof(Span));
    }
    sitem->field_count = expr->as.anon_struct.field_count;
    if (sitem->field_count > 0) {
        sitem->fields =
            ARENA_NEW_ARRAY(ctx->arena, AstFieldDef, sitem->field_count);
        if (sitem->fields == NULL) {
            return ct_err();
        }
        for (size_t i = 0; i < sitem->field_count; i++) {
            const AstFieldDef *src = &expr->as.anon_struct.fields[i];
            AstType *cloned = ast_clone_type(ctx->arena, src->type);
            AstType *expanded = expand_type(ctx, cloned);
            uint32_t ftid = ct_resolve_ast_type(ctx, expanded);
            if (ftid == CT_TYID_ERROR) {
                diag_error(ctx->diags, "E0504", src->type->span,
                           "could not resolve type of field '%s' in generated "
                           "struct",
                           interner_cstr(ctx->interner, src->name));
                return ct_err();
            }
            sitem->fields[i].is_pub = src->is_pub;
            sitem->fields[i].name = src->name;
            sitem->fields[i].name_span = src->name_span;
            sitem->fields[i].type = expanded;
            sitem->fields[i].span = src->span;
        }
    }

    ct_add_gen_item(ctx, sitem);

    CtType ct;
    memset(&ct, 0, sizeof(ct));
    ct.kind = CT_TY_STRUCT;
    ct.name = sname;
    ct.is_extern_c = false;
    ct.decl = sitem;
    uint32_t tid = ct_add_type(ctx, ct);

    SymId saved_self_sym = ctx->cur_self_sym;
    uint32_t saved_self_tid = ctx->cur_self_type_id;
    SymId saved_pending = ctx->pending_struct_name;
    ctx->cur_self_sym = sname;
    ctx->cur_self_type_id = tid;
    ctx->pending_struct_name = SYM_INVALID;

    if (expr->as.anon_struct.method_count > 0) {
        AstItem *impl_item = ARENA_NEW(ctx->arena, AstItem);
        if (impl_item == NULL) {
            ctx->cur_self_sym = saved_self_sym;
            ctx->cur_self_type_id = saved_self_tid;
            ctx->pending_struct_name = saved_pending;
            return ct_err();
        }
        impl_item->kind = AST_ITEM_IMPL;
        impl_item->owner_mod_id = ctx->cur_mod_id;
        impl_item->span = expr->span;
        impl_item->name = sname;
        impl_item->name_span = expr->span;
        ct_copy_impl_lifetimes(ctx->arena, impl_item, sitem);

        AstItem **concrete_meths = ARENA_NEW_ARRAY(
            ctx->arena, AstItem *, expr->as.anon_struct.method_count);
        size_t concrete_count = 0;

        for (size_t i = 0; i < expr->as.anon_struct.method_count; i++) {
            const AstItem *src_m = expr->as.anon_struct.methods[i];
            if (fn_is_generic_runtime(src_m)) {
                AstItem *tmpl =
                    ast_clone_fn_item(ctx->arena, src_m, src_m->name, false);
                if (tmpl != NULL) {
                    tmpl->owner_mod_id = ctx->cur_mod_id;
                    tmpl->is_pub = src_m->is_pub;
                    ct_register_method_template(ctx, sname, impl_item, tmpl,
                                                true);
                }
                continue;
            }
            AstItem *m =
                ast_clone_fn_item(ctx->arena, src_m, src_m->name, false);
            if (m == NULL) {
                ctx->cur_self_sym = saved_self_sym;
                ctx->cur_self_type_id = saved_self_tid;
                ctx->pending_struct_name = saved_pending;
                return ct_err();
            }
            m->owner_mod_id = ctx->cur_mod_id;
            m->is_pub = src_m->is_pub;
            for (size_t p = 0; p < m->param_count; p++) {
                m->params[p].type = expand_type(ctx, m->params[p].type);
            }
            m->ret_type = expand_type(ctx, m->ret_type);
            concrete_meths[concrete_count++] = m;
        }
        impl_item->methods = concrete_meths;
        impl_item->method_count = concrete_count;
        if (concrete_count > 0) {
            ct_add_gen_item(ctx, impl_item);
        }
        for (size_t i = 0; i < concrete_count; i++) {
            AstItem *m = concrete_meths[i];
            ct_push_scope(ctx);
            for (size_t p = 0; p < m->param_count; p++) {
                uint32_t ptid = ct_resolve_ast_type(ctx, m->params[p].type);
                (void)ct_define_runtime(ctx, m->params[p].name, ptid);
            }
            m->body = expand_block(ctx, m->body);
            ct_pop_scope(ctx);
        }
    }

    for (size_t ti_idx = 0; ti_idx < expr->as.anon_struct.trait_impl_count;
         ti_idx++) {
        const AstItem *src_ti = expr->as.anon_struct.trait_impls[ti_idx];
        AstItem *ti = ARENA_NEW(ctx->arena, AstItem);
        if (ti == NULL) {
            ctx->cur_self_sym = saved_self_sym;
            ctx->cur_self_type_id = saved_self_tid;
            ctx->pending_struct_name = saved_pending;
            return ct_err();
        }
        ti->kind = AST_ITEM_IMPL;
        ti->owner_mod_id = ctx->cur_mod_id;
        ti->span = src_ti->span;
        ti->name = sname;
        ti->name_span = expr->span;
        ti->trait_name = src_ti->trait_name;
        ti->trait_name_span = src_ti->trait_name_span;
        ct_copy_impl_lifetimes(ctx->arena, ti, sitem);
        ti->method_count = src_ti->method_count;
        if (ti->method_count > 0) {
            ti->methods =
                ARENA_NEW_ARRAY(ctx->arena, AstItem *, ti->method_count);
            for (size_t j = 0; j < src_ti->method_count; j++) {
                const AstItem *src_m = src_ti->methods[j];
                AstItem *m =
                    ast_clone_fn_item(ctx->arena, src_m, src_m->name, false);
                if (m == NULL) {
                    ctx->cur_self_sym = saved_self_sym;
                    ctx->cur_self_type_id = saved_self_tid;
                    ctx->pending_struct_name = saved_pending;
                    return ct_err();
                }
                m->owner_mod_id = ctx->cur_mod_id;
                m->is_pub = src_m->is_pub;
                for (size_t p = 0; p < m->param_count; p++) {
                    m->params[p].type = expand_type(ctx, m->params[p].type);
                }
                m->ret_type = expand_type(ctx, m->ret_type);
                ti->methods[j] = m;
            }
        }
        ct_add_gen_item(ctx, ti);
        for (size_t j = 0; j < ti->method_count; j++) {
            AstItem *m = ti->methods[j];
            ct_push_scope(ctx);
            for (size_t p = 0; p < m->param_count; p++) {
                uint32_t ptid = ct_resolve_ast_type(ctx, m->params[p].type);
                (void)ct_define_runtime(ctx, m->params[p].name, ptid);
            }
            m->body = expand_block(ctx, m->body);
            ct_pop_scope(ctx);
        }
    }

    ctx->cur_self_sym = saved_self_sym;
    ctx->cur_self_type_id = saved_self_tid;
    ctx->pending_struct_name = saved_pending;

    return ct_type_val(tid);
}

static bool ct_lookup_const(const CtCtx *ctx, SymId name, CtVal *out_val) {
    for (size_t i = 0; i < ctx->const_count; i++) {
        if (ctx->consts[i].name == name) {
            if (out_val != NULL) {
                *out_val = ctx->consts[i].val;
            }
            return true;
        }
    }
    return false;
}

static void ct_register_const(CtCtx *ctx, SymId name, CtVal val) {
    for (size_t i = 0; i < ctx->const_count; i++) {
        if (ctx->consts[i].name == name) {
            ctx->consts[i].val = val;
            return;
        }
    }
    if (ctx->const_count == ctx->const_cap) {
        size_t ncap = ctx->const_cap == 0 ? 8 : ctx->const_cap * 2;
        CtConstEntry *next = ARENA_NEW_ARRAY(ctx->arena, CtConstEntry, ncap);
        if (next == NULL) {
            return;
        }
        if (ctx->const_count > 0) {
            memcpy(next, ctx->consts, ctx->const_count * sizeof(CtConstEntry));
        }
        ctx->consts = next;
        ctx->const_cap = ncap;
    }
    ctx->consts[ctx->const_count].name = name;
    ctx->consts[ctx->const_count].val = val;
    ctx->const_count++;
}

#define CT_MAX_EVAL_DEPTH 512u

static CtVal ct_eval_expr_inner(CtCtx *ctx, const AstExpr *expr);

static CtVal ct_eval_expr(CtCtx *ctx, const AstExpr *expr) {
    if (expr == NULL || !ct_tick(ctx, expr->span)) {
        return ct_err();
    }
    if (ctx->eval_depth >= CT_MAX_EVAL_DEPTH) {
        diag_error(ctx->diags, "E0504", expr->span,
                   "comptime expression nesting depth exceeded");
        return ct_err();
    }
    ctx->eval_depth++;
    CtVal res = ct_eval_expr_inner(ctx, expr);
    ctx->eval_depth--;
    return res;
}

static CtVal ct_eval_expr_inner(CtCtx *ctx, const AstExpr *expr) {
    switch (expr->kind) {
    case AST_EXPR_UNIT_LIT:
        return ct_unit();
    case AST_EXPR_BOOL_LIT:
        return ct_bool(expr->as.bool_val);
    case AST_EXPR_INT_LIT:
    case AST_EXPR_CHAR_LIT:
    case AST_EXPR_BYTE_LIT:
        return ct_int((int64_t)expr->as.int_val);
    case AST_EXPR_FLOAT_LIT:
        return ct_float(expr->as.float_val);
    case AST_EXPR_STR_LIT:
        return ct_str(expr->as.str_sym);
    case AST_EXPR_TYPE_LIT: {
        uint32_t tid = ct_resolve_ast_type(ctx, expr->as.type_lit);
        if (tid == CT_TYID_ERROR) {
            diag_error(ctx->diags, "E0504", expr->span,
                       "could not resolve type expression in comptime");
            return ct_err();
        }
        return ct_type_val(tid);
    }
    case AST_EXPR_ANON_STRUCT:
        return ct_eval_anon_struct(ctx, expr);
    case AST_EXPR_IDENT: {
        CtSlot *slot = ct_lookup(ctx, expr->as.ident);
        if (slot != NULL) {
            if (!slot->initialized) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "use of uninitialized variable '%s' in comptime",
                           interner_cstr(ctx->interner, expr->as.ident));
                return ct_err();
            }
            return slot->val;
        }
        CtVal cval;
        if (ct_lookup_const(ctx, expr->as.ident, &cval)) {
            return cval;
        }
        uint32_t tid = ct_find_named_type(ctx, expr->as.ident);
        if (tid != CT_TYID_ERROR) {
            return ct_type_val(tid);
        }
        diag_error(ctx->diags, "E0504", expr->span,
                   "undefined variable or type '%s' in comptime",
                   interner_cstr(ctx->interner, expr->as.ident));
        return ct_err();
    }
    case AST_EXPR_UNARY: {
        AstUnaryOp op = expr->as.unary.op;
        if (op == AST_UN_REF || op == AST_UN_REF_MUT) {
            /* If operand is a type expression (e.g. `&i32`, `&T`, `&Option<i32>`,
             * `&[i32]`, `&mut [T]`, `&Slot(K, V)`), build a reference type value. */
            const AstExpr *inner_e = expr->as.unary.operand;
            if (inner_e->kind == AST_EXPR_ARRAY_LIT &&
                inner_e->as.array_lit.elem_count == 1 &&
                expr_is_comptime_type_expr(ctx,
                                           inner_e->as.array_lit.elems[0])) {
                CtVal ev = ct_eval_expr(ctx, inner_e->as.array_lit.elems[0]);
                if (ev.kind == CT_TYPE) {
                    uint32_t sl_tid = ct_intern_slice(ctx, ev.as.type_id);
                    return ct_type_val(
                        ct_intern_ref(ctx, op == AST_UN_REF_MUT, sl_tid));
                }
            } else if (inner_e->kind == AST_EXPR_TYPE_LIT ||
                       inner_e->kind == AST_EXPR_ARRAY_REPEAT ||
                       expr_is_type_call(ctx, inner_e) ||
                       (inner_e->kind == AST_EXPR_UNARY &&
                        (inner_e->as.unary.op == AST_UN_REF ||
                         inner_e->as.unary.op == AST_UN_REF_MUT) &&
                        expr_is_comptime_type_expr(ctx, inner_e))) {
                CtVal iv = ct_eval_expr(ctx, inner_e);
                if (iv.kind == CT_TYPE) {
                    return ct_type_val(
                        ct_intern_ref(ctx, op == AST_UN_REF_MUT, iv.as.type_id));
                }
            } else if (inner_e->kind == AST_EXPR_UNIT_LIT) {
                return ct_type_val(
                    ct_intern_ref(ctx, op == AST_UN_REF_MUT, CT_TYID_UNIT));
            } else if (inner_e->kind == AST_EXPR_IDENT) {
                CtSlot *ts = ct_lookup(ctx, inner_e->as.ident);
                if (ts != NULL && ts->initialized && ts->val.kind == CT_TYPE) {
                    return ct_type_val(ct_intern_ref(ctx, op == AST_UN_REF_MUT,
                                                     ts->val.as.type_id));
                }
                if (ts == NULL) {
                    uint32_t inner = ct_find_named_type(ctx, inner_e->as.ident);
                    if (inner != CT_TYID_ERROR) {
                        return ct_type_val(
                            ct_intern_ref(ctx, op == AST_UN_REF_MUT, inner));
                    }
                }
            }
            bool is_mut_place = false;
            CtSlot *slot =
                ct_eval_place(ctx, expr->as.unary.operand, &is_mut_place);
            if (slot == NULL) {
                return ct_err();
            }
            if (op == AST_UN_REF_MUT && !is_mut_place) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "cannot take mutable reference to immutable value "
                           "in comptime");
                return ct_err();
            }
            CtVal v;
            memset(&v, 0, sizeof(v));
            v.kind = CT_REF;
            v.as.ref.is_mut = (op == AST_UN_REF_MUT);
            v.as.ref.slot = slot;
            return v;
        }
        if (op == AST_UN_DEREF) {
            CtVal rv = ct_eval_expr(ctx, expr->as.unary.operand);
            if (rv.kind == CT_ERR) {
                return ct_err();
            }
            if (rv.kind != CT_REF || rv.as.ref.slot == NULL) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "cannot dereference non-reference value in comptime");
                return ct_err();
            }
            return rv.as.ref.slot->val;
        }
        CtVal v = ct_eval_expr(ctx, expr->as.unary.operand);
        if (v.kind == CT_ERR) {
            return ct_err();
        }
        if (op == AST_UN_NEG) {
            if (v.kind == CT_FLOAT) {
                return ct_float(-v.as.float_val);
            }
            if (v.kind != CT_INT) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "unary '-' requires numeric operand in comptime");
                return ct_err();
            }
            return ct_int((int64_t)(0ULL - (uint64_t)v.as.int_val));
        }
        if (op == AST_UN_NOT) {
            if (v.kind != CT_BOOL) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "unary '!' requires bool operand in comptime");
                return ct_err();
            }
            return ct_bool(!v.as.bool_val);
        }
        if (op == AST_UN_BITNOT) {
            if (v.kind != CT_INT) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "unary '~' requires integer operand in comptime");
                return ct_err();
            }
            return ct_int((int64_t)(~(uint64_t)v.as.int_val));
        }
        return ct_err();
    }
    case AST_EXPR_BINARY: {
        AstBinOp op = expr->as.binary.op;
        if (op == AST_BIN_AND || op == AST_BIN_OR) {
            CtVal lhs = ct_eval_expr(ctx, expr->as.binary.lhs);
            if (lhs.kind == CT_ERR) {
                return ct_err();
            }
            if (lhs.kind != CT_BOOL) {
                diag_error(ctx->diags, "E0504", expr->as.binary.lhs->span,
                           "logical operator requires bool operand in comptime");
                return ct_err();
            }
            if (op == AST_BIN_AND && !lhs.as.bool_val) {
                return ct_bool(false);
            }
            if (op == AST_BIN_OR && lhs.as.bool_val) {
                return ct_bool(true);
            }
            CtVal rhs = ct_eval_expr(ctx, expr->as.binary.rhs);
            if (rhs.kind == CT_ERR) {
                return ct_err();
            }
            if (rhs.kind != CT_BOOL) {
                diag_error(ctx->diags, "E0504", expr->as.binary.rhs->span,
                           "logical operator requires bool operand in comptime");
                return ct_err();
            }
            return ct_bool(rhs.as.bool_val);
        }

        CtVal lhs = ct_eval_expr(ctx, expr->as.binary.lhs);
        if (lhs.kind == CT_ERR) {
            return ct_err();
        }
        CtVal rhs = ct_eval_expr(ctx, expr->as.binary.rhs);
        if (rhs.kind == CT_ERR) {
            return ct_err();
        }

        if (op == AST_BIN_EQ || op == AST_BIN_NE) {
            if (lhs.kind != rhs.kind) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "mismatched operand types for equality in comptime");
                return ct_err();
            }
            if (lhs.kind == CT_REF) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "unsupported equality operand in comptime");
                return ct_err();
            }
            bool eq = ct_val_equal(lhs, rhs);
            return ct_bool(op == AST_BIN_EQ ? eq : !eq);
        }

        if (lhs.kind == CT_FLOAT && rhs.kind == CT_FLOAT) {
            double fa = lhs.as.float_val;
            double fb = rhs.as.float_val;
            switch (op) {
            case AST_BIN_ADD:
                return ct_float(fa + fb);
            case AST_BIN_SUB:
                return ct_float(fa - fb);
            case AST_BIN_MUL:
                return ct_float(fa * fb);
            case AST_BIN_DIV:
                if (fb == 0.0) {
                    diag_error(ctx->diags, "E0503", expr->span,
                               "division by zero in comptime evaluation");
                    return ct_err();
                }
                return ct_float(fa / fb);
            case AST_BIN_LT:
                return ct_bool(fa < fb);
            case AST_BIN_LE:
                return ct_bool(fa <= fb);
            case AST_BIN_GT:
                return ct_bool(fa > fb);
            case AST_BIN_GE:
                return ct_bool(fa >= fb);
            default:
                diag_error(ctx->diags, "E0504", expr->span,
                           "unsupported floating-point operator in comptime");
                return ct_err();
            }
        }

        if (lhs.kind != CT_INT || rhs.kind != CT_INT) {
            diag_error(ctx->diags, "E0504", expr->span,
                       "arithmetic/comparison requires integer operands in "
                       "comptime");
            return ct_err();
        }
        uint64_t ua = (uint64_t)lhs.as.int_val;
        uint64_t ub = (uint64_t)rhs.as.int_val;
        switch (op) {
        case AST_BIN_ADD:
            return ct_int((int64_t)(ua + ub));
        case AST_BIN_SUB:
            return ct_int((int64_t)(ua - ub));
        case AST_BIN_MUL:
            return ct_int((int64_t)(ua * ub));
        case AST_BIN_DIV:
            if (rhs.as.int_val == 0) {
                diag_error(ctx->diags, "E0503", expr->span,
                           "division by zero in comptime evaluation");
                return ct_err();
            }
            if (lhs.as.int_val == INT64_MIN && rhs.as.int_val == -1) {
                return ct_int(INT64_MIN);
            }
            return ct_int(lhs.as.int_val / rhs.as.int_val);
        case AST_BIN_MOD:
            if (rhs.as.int_val == 0) {
                diag_error(ctx->diags, "E0503", expr->span,
                           "division by zero in comptime evaluation");
                return ct_err();
            }
            if (lhs.as.int_val == INT64_MIN && rhs.as.int_val == -1) {
                return ct_int(0);
            }
            return ct_int(lhs.as.int_val % rhs.as.int_val);
        case AST_BIN_BITAND:
            return ct_int((int64_t)(ua & ub));
        case AST_BIN_BITOR:
            return ct_int((int64_t)(ua | ub));
        case AST_BIN_BITXOR:
            return ct_int((int64_t)(ua ^ ub));
        case AST_BIN_SHL:
            if (ub >= 64ULL) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "shift count out of range in comptime evaluation");
                return ct_err();
            }
            return ct_int((int64_t)(ua << ub));
        case AST_BIN_SHR:
            if (ub >= 64ULL) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "shift count out of range in comptime evaluation");
                return ct_err();
            }
            return ct_int(lhs.as.int_val >> ub);
        case AST_BIN_LT:
            return ct_bool(lhs.as.int_val < rhs.as.int_val);
        case AST_BIN_LE:
            return ct_bool(lhs.as.int_val <= rhs.as.int_val);
        case AST_BIN_GT:
            return ct_bool(lhs.as.int_val > rhs.as.int_val);
        case AST_BIN_GE:
            return ct_bool(lhs.as.int_val >= rhs.as.int_val);
        default:
            return ct_err();
        }
    }
    case AST_EXPR_CALL:
        return ct_eval_call(ctx, expr);
    case AST_EXPR_COMPTIME_BLOCK:
        return ct_eval_block(ctx, expr->as.comptime_block);
    case AST_EXPR_CAST: {
        CtVal v = ct_eval_expr(ctx, expr->as.cast.expr);
        if (v.kind == CT_ERR) {
            return ct_err();
        }
        uint32_t dst_tid = ct_resolve_ast_type(ctx, expr->as.cast.target_type);
        const CtType *dst = ct_get_type(ctx, dst_tid);
        if (dst == NULL) {
            diag_error(ctx->diags, "E0504", expr->span,
                       "invalid target type in comptime cast");
            return ct_err();
        }
        if (dst->kind == CT_TY_F32 || dst->kind == CT_TY_F64) {
            double fv = 0.0;
            if (v.kind == CT_FLOAT) {
                fv = v.as.float_val;
            } else if (v.kind == CT_INT) {
                fv = (double)v.as.int_val;
            } else {
                diag_error(ctx->diags, "E0504", expr->span,
                           "unsupported operand in comptime cast");
                return ct_err();
            }
            return ct_float(dst->kind == CT_TY_F32 ? (double)(float)fv : fv);
        }
        int64_t raw = 0;
        if (v.kind == CT_INT) {
            raw = v.as.int_val;
        } else if (v.kind == CT_FLOAT) {
            raw = (int64_t)v.as.float_val;
        } else if (v.kind == CT_BOOL) {
            raw = v.as.bool_val ? 1 : 0;
        } else {
            diag_error(ctx->diags, "E0504", expr->span,
                       "unsupported operand in comptime cast");
            return ct_err();
        }
        switch (dst->kind) {
        case CT_TY_I8:
            return ct_int((int64_t)(int8_t)raw);
        case CT_TY_U8:
            return ct_int((int64_t)(uint8_t)raw);
        case CT_TY_I16:
            return ct_int((int64_t)(int16_t)raw);
        case CT_TY_U16:
            return ct_int((int64_t)(uint16_t)raw);
        case CT_TY_I32:
            return ct_int((int64_t)(int32_t)raw);
        case CT_TY_U32:
            return ct_int((int64_t)(uint32_t)raw);
        case CT_TY_I64:
        case CT_TY_ISIZE:
            return ct_int(raw);
        case CT_TY_U64:
        case CT_TY_USIZE:
            return ct_int((int64_t)(uint64_t)raw);
        default:
            diag_error(ctx->diags, "E0504", expr->span,
                       "unsupported target type in comptime cast");
            return ct_err();
        }
    }
    case AST_EXPR_ARRAY_REPEAT: {
        const AstExpr *elem_e = expr->as.array_repeat.elem;
        CtVal ev = (elem_e->kind == AST_EXPR_UNIT_LIT)
                       ? ct_type_val(CT_TYID_UNIT)
                       : ct_eval_expr(ctx, elem_e);
        if (ev.kind == CT_ERR) {
            return ct_err();
        }
        if (ev.kind == CT_TYPE) {
            CtVal lv = ct_eval_expr(ctx, expr->as.array_repeat.len_expr);
            if (lv.kind == CT_ERR) {
                return ct_err();
            }
            if (lv.kind != CT_INT || lv.as.int_val < 0) {
                diag_error(ctx->diags, "E0504",
                           expr->as.array_repeat.len_expr->span,
                           "array length must evaluate to a non-negative "
                           "integer");
                return ct_err();
            }
            return ct_type_val(ct_intern_array(ctx, ev.as.type_id,
                                               (uint64_t)lv.as.int_val));
        }
        diag_error(ctx->diags, "E0504", expr->span,
                   "unsupported array expression in comptime evaluation");
        return ct_err();
    }
    default:
        diag_error(ctx->diags, "E0504", expr->span,
                   "unsupported expression in comptime evaluation");
        return ct_err();
    }
}

static bool ct_eval_stmt(CtCtx *ctx, const AstStmt *stmt) {
    if (stmt == NULL || ctx->returned || ctx->broke || ctx->continued ||
        !ct_tick(ctx, stmt->span)) {
        return !diag_has_errors(ctx->diags);
    }

    switch (stmt->kind) {
    case AST_STMT_LET:
    case AST_STMT_VAR: {
        bool is_mut = (stmt->kind == AST_STMT_VAR);
        if (stmt->as.binding.init == NULL) {
            (void)ct_define(ctx, stmt->as.binding.name, is_mut, false,
                            ct_unit());
            return true;
        }
        CtVal val = ct_eval_expr(ctx, stmt->as.binding.init);
        if (val.kind == CT_ERR) {
            return false;
        }
        (void)ct_define(ctx, stmt->as.binding.name, is_mut, true, val);
        return true;
    }
    case AST_STMT_ASSIGN: {
        bool is_mut = false;
        CtSlot *slot = ct_eval_place(ctx, stmt->as.assign.target, &is_mut);
        if (slot == NULL) {
            return false;
        }
        if (!is_mut) {
            diag_error(ctx->diags, "E0504", stmt->as.assign.target->span,
                       "cannot assign to immutable place in comptime");
            return false;
        }
        CtVal val = ct_eval_expr(ctx, stmt->as.assign.value);
        if (val.kind == CT_ERR) {
            return false;
        }
        slot->val = val;
        slot->initialized = true;
        return true;
    }
    case AST_STMT_IF: {
        CtVal cond = ct_eval_expr(ctx, stmt->as.if_stmt.cond);
        if (cond.kind == CT_ERR) {
            return false;
        }
        if (cond.kind != CT_BOOL) {
            diag_error(ctx->diags, "E0504", stmt->as.if_stmt.cond->span,
                       "if condition must be bool in comptime");
            return false;
        }
        if (cond.as.bool_val) {
            CtVal v = ct_eval_block(ctx, stmt->as.if_stmt.then_block);
            return v.kind != CT_ERR;
        }
        if (stmt->as.if_stmt.else_if != NULL) {
            return ct_eval_stmt(ctx, stmt->as.if_stmt.else_if);
        }
        if (stmt->as.if_stmt.else_block != NULL) {
            CtVal v = ct_eval_block(ctx, stmt->as.if_stmt.else_block);
            return v.kind != CT_ERR;
        }
        return true;
    }
    case AST_STMT_WHILE: {
        ctx->loop_depth++;
        for (;;) {
            if (!ct_tick(ctx, stmt->span)) {
                ctx->loop_depth--;
                return false;
            }
            CtVal cond = ct_eval_expr(ctx, stmt->as.while_stmt.cond);
            if (cond.kind == CT_ERR) {
                ctx->loop_depth--;
                return false;
            }
            if (cond.kind != CT_BOOL) {
                diag_error(ctx->diags, "E0504", stmt->as.while_stmt.cond->span,
                           "while condition must be bool in comptime");
                ctx->loop_depth--;
                return false;
            }
            if (!cond.as.bool_val) {
                break;
            }
            CtVal bv = ct_eval_block(ctx, stmt->as.while_stmt.body);
            if (bv.kind == CT_ERR) {
                ctx->loop_depth--;
                return false;
            }
            if (ctx->returned) {
                break;
            }
            if (ctx->broke) {
                ctx->broke = false;
                break;
            }
            if (ctx->continued) {
                ctx->continued = false;
                continue;
            }
        }
        ctx->loop_depth--;
        return true;
    }
    case AST_STMT_FOR: {
        if (!stmt->as.for_stmt.is_range) {
            diag_error(ctx->diags, "E0504", stmt->span,
                       "only range 'for' loops are supported in comptime");
            return false;
        }
        CtVal start_v = ct_eval_expr(ctx, stmt->as.for_stmt.start_expr);
        if (start_v.kind == CT_ERR) {
            return false;
        }
        CtVal end_v = ct_eval_expr(ctx, stmt->as.for_stmt.end_expr);
        if (end_v.kind == CT_ERR) {
            return false;
        }
        if (start_v.kind != CT_INT || end_v.kind != CT_INT) {
            diag_error(ctx->diags, "E0504", stmt->span,
                       "for range bounds must be integers in comptime");
            return false;
        }
        ctx->loop_depth++;
        for (int64_t idx = start_v.as.int_val; idx < end_v.as.int_val; idx++) {
            if (!ct_tick(ctx, stmt->span)) {
                ctx->loop_depth--;
                return false;
            }
            ct_push_scope(ctx);
            (void)ct_define(ctx, stmt->as.for_stmt.var_name, false, true,
                            ct_int(idx));
            CtVal bv = ct_eval_block(ctx, stmt->as.for_stmt.body);
            ct_pop_scope(ctx);
            if (bv.kind == CT_ERR) {
                ctx->loop_depth--;
                return false;
            }
            if (ctx->returned) {
                break;
            }
            if (ctx->broke) {
                ctx->broke = false;
                break;
            }
            if (ctx->continued) {
                ctx->continued = false;
                continue;
            }
        }
        ctx->loop_depth--;
        return true;
    }
    case AST_STMT_BREAK:
        if (ctx->loop_depth == 0) {
            diag_error(ctx->diags, "E0504", stmt->span,
                       "'break' outside of a loop in comptime");
            return false;
        }
        ctx->broke = true;
        return true;
    case AST_STMT_CONTINUE:
        if (ctx->loop_depth == 0) {
            diag_error(ctx->diags, "E0504", stmt->span,
                       "'continue' outside of a loop in comptime");
            return false;
        }
        ctx->continued = true;
        return true;
    case AST_STMT_RETURN: {
        CtVal val = ct_unit();
        if (stmt->as.ret_stmt.value != NULL) {
            val = ct_eval_expr(ctx, stmt->as.ret_stmt.value);
            if (val.kind == CT_ERR) {
                return false;
            }
        }
        ctx->returned = true;
        ctx->ret_val = val;
        return true;
    }
    case AST_STMT_EXPR: {
        CtVal v = ct_eval_expr(ctx, stmt->as.expr_stmt.expr);
        return v.kind != CT_ERR;
    }
    case AST_STMT_BLOCK: {
        CtVal v = ct_eval_block(ctx, stmt->as.block);
        return v.kind != CT_ERR;
    }
    case AST_STMT_COMPTIME_ASSERT: {
        CtVal cond = ct_eval_expr(ctx, stmt->as.comptime_assert.cond);
        if (cond.kind == CT_ERR) {
            return false;
        }
        if (cond.kind != CT_BOOL) {
            diag_error(ctx->diags, "E0504", stmt->as.comptime_assert.cond->span,
                       "comptime assert condition must be bool");
            return false;
        }
        if (!cond.as.bool_val) {
            const char *msg = "assertion failed";
            if (stmt->as.comptime_assert.msg != NULL) {
                CtVal mv = ct_eval_expr(ctx, stmt->as.comptime_assert.msg);
                if (mv.kind == CT_STR) {
                    const char *s = interner_cstr(ctx->interner, mv.as.str_sym);
                    if (s != NULL) {
                        msg = s;
                    }
                }
            }
            diag_error(ctx->diags, "E0501", stmt->span,
                       "comptime assertion failed: %s", msg);
            return false;
        }
        return true;
    }
    default:
        diag_error(ctx->diags, "E0504", stmt->span,
                   "unsupported statement in comptime evaluation");
        return false;
    }
}

static CtVal ct_eval_block(CtCtx *ctx, const AstBlock *block) {
    if (block == NULL) {
        return ct_unit();
    }
    ct_push_scope(ctx);
    for (size_t i = 0; i < block->stmt_count; i++) {
        if (!ct_eval_stmt(ctx, block->stmts[i])) {
            ct_pop_scope(ctx);
            return ct_err();
        }
        if (ctx->returned) {
            ct_pop_scope(ctx);
            return ctx->ret_val;
        }
        if (ctx->broke || ctx->continued) {
            ct_pop_scope(ctx);
            return ct_unit();
        }
    }
    CtVal res = ct_unit();
    if (block->tail_expr != NULL) {
        res = ct_eval_expr(ctx, block->tail_expr);
    }
    ct_pop_scope(ctx);
    return res;
}

/* ---------- Boundary Promotion: CtVal -> Runtime AST Expression ---------- */

static AstExpr *ct_promote_value(CtCtx *ctx, CtVal val, Span span) {
    switch (val.kind) {
    case CT_ERR:
        return NULL;
    case CT_UNIT: {
        AstExpr *e = ARENA_NEW(ctx->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_UNIT_LIT;
        e->span = span;
        return e;
    }
    case CT_BOOL: {
        AstExpr *e = ARENA_NEW(ctx->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_BOOL_LIT;
        e->span = span;
        e->as.bool_val = val.as.bool_val;
        return e;
    }
    case CT_INT: {
        if (val.as.int_val >= 0) {
            AstExpr *e = ARENA_NEW(ctx->arena, AstExpr);
            if (e == NULL) {
                return NULL;
            }
            e->kind = AST_EXPR_INT_LIT;
            e->span = span;
            e->as.int_val = (uint64_t)val.as.int_val;
            return e;
        }
        uint64_t mag = (uint64_t)(-(val.as.int_val + 1)) + 1ULL;
        AstExpr *lit = ARENA_NEW(ctx->arena, AstExpr);
        AstExpr *neg = ARENA_NEW(ctx->arena, AstExpr);
        if (lit == NULL || neg == NULL) {
            return NULL;
        }
        lit->kind = AST_EXPR_INT_LIT;
        lit->span = span;
        lit->as.int_val = mag;
        neg->kind = AST_EXPR_UNARY;
        neg->span = span;
        neg->as.unary.op = AST_UN_NEG;
        neg->as.unary.operand = lit;
        return neg;
    }
    case CT_FLOAT: {
        AstExpr *e = ARENA_NEW(ctx->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_FLOAT_LIT;
        e->span = span;
        e->as.float_val = val.as.float_val;
        return e;
    }
    case CT_STR: {
        AstExpr *e = ARENA_NEW(ctx->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_STR_LIT;
        e->span = span;
        e->as.str_sym = val.as.str_sym;
        return e;
    }
    case CT_REF: {
        if (val.as.ref.is_mut) {
            diag_error(ctx->diags, "E0502", span,
                       "cannot return mutable reference (&mut) from comptime "
                       "block to runtime");
            return NULL;
        }
        if (val.as.ref.slot == NULL || !val.as.ref.slot->initialized) {
            diag_error(ctx->diags, "E0502", span,
                       "cannot promote dangling or uninitialized comptime "
                       "reference");
            return NULL;
        }
        AstExpr *inner = ct_promote_value(ctx, val.as.ref.slot->val, span);
        if (inner == NULL) {
            return NULL;
        }
        AstExpr *sref = ARENA_NEW(ctx->arena, AstExpr);
        if (sref == NULL) {
            return NULL;
        }
        sref->kind = AST_EXPR_STATIC_REF;
        sref->span = span;
        sref->as.static_ref.value = inner;
        sref->as.static_ref.rodata_id = ctx->next_rodata_id++;
        return sref;
    }
    case CT_TYPE:
        diag_error(ctx->diags, "E0502", span,
                   "cannot promote first-class 'type' value to runtime");
        return NULL;
    }
    return NULL;
}

/* ---------- AST Rewriting (Folding, Dead-Branch Pruning & Type Calls) ---------- */

static AstType *expand_type(CtCtx *ctx, AstType *ty) {
    if (ty == NULL) {
        return NULL;
    }
    switch (ty->kind) {
    case AST_TYPE_UNIT:
    case AST_TYPE_TYPE:
    case AST_TYPE_DYN:
        return ty;
    case AST_TYPE_FN_PTR:
        for (size_t i = 0; i < ty->as.fn_ptr.param_count; i++) {
            ty->as.fn_ptr.param_types[i] =
                expand_type(ctx, ty->as.fn_ptr.param_types[i]);
        }
        ty->as.fn_ptr.ret_type = expand_type(ctx, ty->as.fn_ptr.ret_type);
        return ty;
    case AST_TYPE_PTR:
        ty->as.ptr.pointee = expand_type(ctx, ty->as.ptr.pointee);
        return ty;
    case AST_TYPE_REF:
        ty->as.ref.inner = expand_type(ctx, ty->as.ref.inner);
        (void)ct_resolve_type_for_infer(ctx, ty);
        return ty;
    case AST_TYPE_CALL: {
        uint32_t tid = ct_eval_type_call_by_name(
            ctx, ty->as.type_call.callee, ty->as.type_call.args,
            ty->as.type_call.arg_count, ty->span);
        if (tid == CT_TYID_ERROR) {
            return ty;
        }
        AstType *concrete = ct_type_to_ast(ctx, tid, ty->span);
        if (concrete != NULL && concrete->kind == AST_TYPE_NAMED &&
            ty->as.type_call.lifetime_arg_count > 0) {
            size_t n = ty->as.type_call.lifetime_arg_count;
            concrete->as.named.lifetime_args =
                ARENA_NEW_ARRAY(ctx->arena, SymId, n);
            concrete->as.named.lifetime_arg_spans =
                ARENA_NEW_ARRAY(ctx->arena, Span, n);
            concrete->as.named.lifetime_arg_count = n;
            memcpy(concrete->as.named.lifetime_args,
                   ty->as.type_call.lifetime_args, n * sizeof(SymId));
            memcpy(concrete->as.named.lifetime_arg_spans,
                   ty->as.type_call.lifetime_arg_spans, n * sizeof(Span));
        }
        return concrete != NULL ? concrete : ty;
    }
    case AST_TYPE_NAMED: {
        CtSlot *slot = ct_lookup(ctx, ty->as.named.name);
        if (slot != NULL && slot->initialized && slot->val.kind == CT_TYPE) {
            AstType *concrete =
                ct_type_to_ast(ctx, slot->val.as.type_id, ty->span);
            if (concrete != NULL && concrete->kind == AST_TYPE_NAMED &&
                ty->as.named.lifetime_arg_count > 0) {
                size_t n = ty->as.named.lifetime_arg_count;
                concrete->as.named.lifetime_args =
                    ARENA_NEW_ARRAY(ctx->arena, SymId, n);
                concrete->as.named.lifetime_arg_spans =
                    ARENA_NEW_ARRAY(ctx->arena, Span, n);
                concrete->as.named.lifetime_arg_count = n;
                memcpy(concrete->as.named.lifetime_args,
                       ty->as.named.lifetime_args, n * sizeof(SymId));
                memcpy(concrete->as.named.lifetime_arg_spans,
                       ty->as.named.lifetime_arg_spans, n * sizeof(Span));
            }
            return concrete != NULL ? concrete : ty;
        }
        for (size_t i = 0; i < ty->as.named.type_arg_count; i++) {
            ty->as.named.type_args[i] =
                expand_type(ctx, ty->as.named.type_args[i]);
        }
        if (ty->as.named.type_arg_count > 0) {
            (void)ct_resolve_type_for_infer(ctx, ty);
        }
        return ty;
    }
    case AST_TYPE_ARRAY: {
        ty->as.array.elem = expand_type(ctx, ty->as.array.elem);
        CtVal lv = ct_eval_expr(ctx, ty->as.array.len_expr);
        if (lv.kind == CT_INT && lv.as.int_val >= 0) {
            AstExpr *lit = ct_promote_value(ctx, lv, ty->as.array.len_expr->span);
            if (lit != NULL) {
                ty->as.array.len_expr = lit;
            }
            (void)ct_resolve_type_for_infer(ctx, ty);
        } else if (lv.kind != CT_ERR) {
            diag_error(ctx->diags, "E0504", ty->as.array.len_expr->span,
                       "array length must evaluate to a non-negative integer");
        }
        return ty;
    }
    case AST_TYPE_SLICE:
        ty->as.slice_elem = expand_type(ctx, ty->as.slice_elem);
        (void)ct_resolve_type_for_infer(ctx, ty);
        return ty;
    }
    return ty;
}

static bool expr_is_type_call(const CtCtx *ctx, const AstExpr *expr) {
    if (expr == NULL || expr->kind != AST_EXPR_CALL ||
        expr->as.call.callee->kind != AST_EXPR_IDENT) {
        return false;
    }
    const AstItem *fn = ct_find_fn(ctx, expr->as.call.callee->as.ident);
    return fn != NULL && fn->ret_type != NULL &&
           fn->ret_type->kind == AST_TYPE_TYPE;
}

static bool fn_is_generic_runtime(const AstItem *fn) {
    if (fn == NULL || fn->kind != AST_ITEM_FN) {
        return false;
    }
    if (fn->ret_type != NULL && fn->ret_type->kind == AST_TYPE_TYPE) {
        return false;
    }
    for (size_t i = 0; i < fn->param_count; i++) {
        if (fn->params[i].is_comptime) {
            return true;
        }
    }
    return false;
}

static bool ct_validate_comptime_arg(CtCtx *ctx, const AstParam *param,
                                     CtVal val, Span span) {
    if (val.kind == CT_ERR) {
        return false;
    }
    if (param->type == NULL) {
        return true;
    }
    if (param->type->kind == AST_TYPE_TYPE) {
        if (val.kind != CT_TYPE) {
            diag_error(ctx->diags, "E0504", span,
                       "expected type argument for comptime parameter '%s'",
                       interner_cstr(ctx->interner, param->name));
            return false;
        }
        return true;
    }
    if (ct_param_is_trait_bounded(ctx, param)) {
        size_t bound_count = 1 + param->extra_bound_count;
        for (size_t b = 0; b < bound_count; b++) {
            const AstType *bty =
                (b == 0) ? param->type : param->extra_bounds[b - 1];
            if (bty == NULL || bty->kind != AST_TYPE_NAMED ||
                ct_find_trait(ctx, bty->as.named.name) == NULL) {
                const char *bname =
                    (bty != NULL && bty->kind == AST_TYPE_NAMED)
                        ? interner_cstr(ctx->interner, bty->as.named.name)
                        : "<invalid>";
                diag_error(ctx->diags, "E0504",
                           bty != NULL ? bty->span : span,
                           "unknown trait '%s' in comptime bound for '%s'",
                           bname, interner_cstr(ctx->interner, param->name));
                return false;
            }
        }
        if (val.kind != CT_TYPE) {
            diag_error(ctx->diags, "E0504", span,
                       "expected type argument for trait-bounded comptime "
                       "parameter '%s: %s'",
                       interner_cstr(ctx->interner, param->name),
                       interner_cstr(ctx->interner,
                                     param->type->as.named.name));
            return false;
        }
        for (size_t b = 0; b < bound_count; b++) {
            const AstType *bty =
                (b == 0) ? param->type : param->extra_bounds[b - 1];
            SymId tname = bty->as.named.name;
            if (!ct_type_implements_trait(ctx, val.as.type_id, tname)) {
                char tbuf[128];
                ct_type_format(ctx, val.as.type_id, tbuf, sizeof(tbuf), false);
                diag_error(ctx->diags, "E0504", span,
                           "type '%s' does not implement trait '%s'", tbuf,
                           interner_cstr(ctx->interner, tname));
                return false;
            }
        }
        return true;
    }
    if (param->type->kind == AST_TYPE_NAMED) {
        SymId tname = param->type->as.named.name;
        if (tname == ctx->sym_bool) {
            if (val.kind != CT_BOOL) {
                diag_error(ctx->diags, "E0504", span,
                           "expected bool argument for comptime parameter '%s'",
                           interner_cstr(ctx->interner, param->name));
                return false;
            }
            return true;
        }
        if (tname == ctx->sym_i8 || tname == ctx->sym_i16 ||
            tname == ctx->sym_i32 || tname == ctx->sym_u8 ||
            tname == ctx->sym_u16 || tname == ctx->sym_usize ||
            tname == ctx->sym_isize || tname == ctx->sym_u32 ||
            tname == ctx->sym_u64 || tname == ctx->sym_i64) {
            if (val.kind != CT_INT) {
                diag_error(
                    ctx->diags, "E0504", span,
                    "expected integer argument for comptime parameter '%s'",
                    interner_cstr(ctx->interner, param->name));
                return false;
            }
            if ((tname == ctx->sym_usize || tname == ctx->sym_u16 ||
                 tname == ctx->sym_u32 || tname == ctx->sym_u64) &&
                val.as.int_val < 0) {
                diag_error(
                    ctx->diags, "E0504", span,
                    "negative value for unsigned comptime parameter '%s'",
                    interner_cstr(ctx->interner, param->name));
                return false;
            }
            if (tname == ctx->sym_u8 &&
                (val.as.int_val < 0 || val.as.int_val > 255)) {
                diag_error(ctx->diags, "E0504", span,
                           "value out of range for u8 comptime parameter '%s'",
                           interner_cstr(ctx->interner, param->name));
                return false;
            }
            if (tname == ctx->sym_u16 && val.as.int_val > 65535) {
                diag_error(ctx->diags, "E0504", span,
                           "value out of range for u16 comptime parameter '%s'",
                           interner_cstr(ctx->interner, param->name));
                return false;
            }
            if (tname == ctx->sym_i8 &&
                (val.as.int_val < -128 || val.as.int_val > 127)) {
                diag_error(ctx->diags, "E0504", span,
                           "value out of range for i8 comptime parameter '%s'",
                           interner_cstr(ctx->interner, param->name));
                return false;
            }
            if (tname == ctx->sym_i16 &&
                (val.as.int_val < -32768 || val.as.int_val > 32767)) {
                diag_error(ctx->diags, "E0504", span,
                           "value out of range for i16 comptime parameter '%s'",
                           interner_cstr(ctx->interner, param->name));
                return false;
            }
            return true;
        }
        if (tname == ctx->sym_f32 || tname == ctx->sym_f64) {
            if (val.kind != CT_FLOAT) {
                diag_error(
                    ctx->diags, "E0504", span,
                    "expected floating-point argument for comptime parameter "
                    "'%s'",
                    interner_cstr(ctx->interner, param->name));
                return false;
            }
            return true;
        }
    }
    return true;
}

static bool expr_is_comptime_type_expr(CtCtx *ctx, const AstExpr *base) {
    if (base == NULL) {
        return false;
    }
    if (base->kind == AST_EXPR_TYPE_LIT || base->kind == AST_EXPR_UNIT_LIT) {
        return true;
    }
    if (base->kind == AST_EXPR_ARRAY_REPEAT) {
        return expr_is_comptime_type_expr(ctx, base->as.array_repeat.elem);
    }
    if (base->kind == AST_EXPR_ARRAY_LIT) {
        return base->as.array_lit.elem_count == 1 &&
               expr_is_comptime_type_expr(ctx, base->as.array_lit.elems[0]);
    }
    if (base->kind == AST_EXPR_UNARY &&
        (base->as.unary.op == AST_UN_REF ||
         base->as.unary.op == AST_UN_REF_MUT)) {
        return expr_is_comptime_type_expr(ctx, base->as.unary.operand);
    }
    if (expr_is_type_call(ctx, base)) {
        return true;
    }
    if (base->kind == AST_EXPR_IDENT) {
        CtSlot *slot = ct_lookup(ctx, base->as.ident);
        if (slot != NULL) {
            return slot->initialized && slot->val.kind == CT_TYPE;
        }
        if (ct_lookup_const(ctx, base->as.ident, NULL)) {
            return false;
        }
        return ct_find_named_type(ctx, base->as.ident) != CT_TYID_ERROR;
    }
    return false;
}

static bool expr_is_type_reflection_base(CtCtx *ctx, const AstExpr *base) {
    return expr_is_comptime_type_expr(ctx, base);
}

static void expand_pattern(CtCtx *ctx, AstPattern *pat) {
    if (pat == NULL) {
        return;
    }
    if (pat->kind == AST_PAT_OR) {
        for (size_t i = 0; i < pat->alt_count; i++) {
            expand_pattern(ctx, pat->alts[i]);
        }
        return;
    }
    if (pat->kind == AST_PAT_VARIANT) {
        CtSlot *slot = ct_lookup(ctx, pat->type_name);
        if (slot != NULL && slot->initialized && slot->val.kind == CT_TYPE) {
            const CtType *ct = ct_get_type(ctx, slot->val.as.type_id);
            if (ct != NULL && ct->kind == CT_TY_ENUM) {
                pat->type_name = ct->name;
            }
        }
    }
}

static uint32_t ct_infer_expr_type(CtCtx *ctx, const AstExpr *expr);

static bool ast_type_safe_for_silent_resolve(const AstType *ty) {
    if (ty == NULL) {
        return false;
    }
    switch (ty->kind) {
    case AST_TYPE_UNIT:
        return true;
    case AST_TYPE_CALL:
    case AST_TYPE_TYPE:
    case AST_TYPE_DYN:
        return false;
    case AST_TYPE_PTR:
        return ast_type_safe_for_silent_resolve(ty->as.ptr.pointee);
    case AST_TYPE_REF:
        return ast_type_safe_for_silent_resolve(ty->as.ref.inner);
    case AST_TYPE_SLICE:
        return ast_type_safe_for_silent_resolve(ty->as.slice_elem);
    case AST_TYPE_ARRAY:
        return ty->as.array.len_expr != NULL &&
               ty->as.array.len_expr->kind == AST_EXPR_INT_LIT &&
               ast_type_safe_for_silent_resolve(ty->as.array.elem);
    case AST_TYPE_FN_PTR:
        for (size_t i = 0; i < ty->as.fn_ptr.param_count; i++) {
            if (!ast_type_safe_for_silent_resolve(ty->as.fn_ptr.param_types[i])) {
                return false;
            }
        }
        return ast_type_safe_for_silent_resolve(ty->as.fn_ptr.ret_type);
    case AST_TYPE_NAMED:
        for (size_t i = 0; i < ty->as.named.type_arg_count; i++) {
            if (!ast_type_safe_for_silent_resolve(ty->as.named.type_args[i])) {
                return false;
            }
        }
        return true;
    }
    return false;
}

static uint32_t ct_resolve_type_for_infer(CtCtx *ctx, const AstType *ty) {
    if (!ast_type_safe_for_silent_resolve(ty)) {
        return CT_TYID_ERROR;
    }
    return ct_resolve_ast_type(ctx, ty);
}

static const AstItem *ct_find_method_on_type(CtCtx *ctx, uint32_t target_tid,
                                             SymId method_name) {
    const CtType *t = ct_get_type(ctx, target_tid);
    if (t == NULL) {
        return NULL;
    }
    SymId tname = ct_type_sym_name(ctx, t);
    for (size_t i = 0; i < ctx->mod->item_count; i++) {
        const AstItem *it = ctx->mod->items[i];
        if (it->kind == AST_ITEM_IMPL && it->param_count == 0 &&
            ct_impl_matches_type(ctx, it, target_tid, tname)) {
            for (size_t m = 0; m < it->method_count; m++) {
                if (it->methods[m]->name == method_name) {
                    return it->methods[m];
                }
            }
        }
    }
    for (size_t i = 0; i < ctx->gen_item_count; i++) {
        const AstItem *it = ctx->gen_items[i];
        if (it->kind == AST_ITEM_IMPL && it->param_count == 0 &&
            ct_impl_matches_type(ctx, it, target_tid, tname)) {
            for (size_t m = 0; m < it->method_count; m++) {
                if (it->methods[m]->name == method_name) {
                    return it->methods[m];
                }
            }
        }
    }
    return NULL;
}

static uint32_t ct_infer_method_ret_type_by_tid(CtCtx *ctx, uint32_t target_tid,
                                                SymId method_name) {
    const AstItem *meth = ct_find_method_on_type(ctx, target_tid, method_name);
    if (meth == NULL || meth->ret_type == NULL) {
        return CT_TYID_ERROR;
    }
    const CtType *t = ct_get_type(ctx, target_tid);
    SymId saved_self_sym = ctx->cur_self_sym;
    uint32_t saved_self_tid = ctx->cur_self_type_id;
    ctx->cur_self_sym =
        (t != NULL && (t->kind == CT_TY_STRUCT || t->kind == CT_TY_ENUM))
            ? t->name
            : SYM_INVALID;
    ctx->cur_self_type_id = target_tid;
    uint32_t rtid = ct_resolve_type_for_infer(ctx, meth->ret_type);
    ctx->cur_self_sym = saved_self_sym;
    ctx->cur_self_type_id = saved_self_tid;
    return rtid;
}

static uint32_t ct_infer_method_ret_type(CtCtx *ctx, SymId struct_sym,
                                         SymId method_name) {
    uint32_t stid = ct_find_named_type(ctx, struct_sym);
    if (stid != CT_TYID_ERROR) {
        return ct_infer_method_ret_type_by_tid(ctx, stid, method_name);
    }
    const AstItem *meth = ct_find_method_on_struct(ctx, struct_sym, method_name);
    if (meth == NULL || meth->ret_type == NULL) {
        return CT_TYID_ERROR;
    }
    SymId saved_self_sym = ctx->cur_self_sym;
    uint32_t saved_self_tid = ctx->cur_self_type_id;
    ctx->cur_self_sym = struct_sym;
    ctx->cur_self_type_id = stid;
    uint32_t rtid = ct_resolve_type_for_infer(ctx, meth->ret_type);
    ctx->cur_self_sym = saved_self_sym;
    ctx->cur_self_type_id = saved_self_tid;
    return rtid;
}

static uint32_t ct_infer_expr_type(CtCtx *ctx, const AstExpr *expr) {
    if (expr == NULL) {
        return CT_TYID_ERROR;
    }
    switch (expr->kind) {
    case AST_EXPR_UNIT_LIT:
        return CT_TYID_UNIT;
    case AST_EXPR_BOOL_LIT:
        return CT_TYID_BOOL;
    case AST_EXPR_INT_LIT:
        return CT_TYID_I32;
    case AST_EXPR_FLOAT_LIT:
        return CT_TYID_F64;
    case AST_EXPR_CHAR_LIT:
        return CT_TYID_U32;
    case AST_EXPR_BYTE_LIT:
        return CT_TYID_U8;
    case AST_EXPR_STR_LIT:
        return ct_intern_ref(ctx, false, ct_intern_slice(ctx, CT_TYID_U8));
    case AST_EXPR_IDENT: {
        CtSlot *slot = ct_lookup(ctx, expr->as.ident);
        if (slot != NULL) {
            return slot->runtime_type_id;
        }
        for (size_t i = 0; i < ctx->mod->item_count; i++) {
            const AstItem *it = ctx->mod->items[i];
            if ((it->kind == AST_ITEM_STATIC || it->kind == AST_ITEM_CONST) &&
                it->name == expr->as.ident) {
                return ct_resolve_type_for_infer(ctx, it->ret_type);
            }
        }
        return CT_TYID_ERROR;
    }
    case AST_EXPR_STRUCT_LIT: {
        if (expr->as.struct_lit.type_call != NULL) {
            CtVal tv = ct_eval_expr(ctx, expr->as.struct_lit.type_call);
            if (tv.kind == CT_TYPE) {
                return tv.as.type_id;
            }
            return CT_TYID_ERROR;
        }
        SymId sname = expr->as.struct_lit.type_name;
        if (sname == ctx->sym_self_type &&
            ctx->cur_self_type_id != CT_TYID_ERROR) {
            return ctx->cur_self_type_id;
        }
        return ct_find_named_type(ctx, sname);
    }
    case AST_EXPR_PATH: {
        SymId tname = expr->as.path.type_name;
        if (tname == ctx->sym_self_type &&
            ctx->cur_self_type_id != CT_TYID_ERROR) {
            return ctx->cur_self_type_id;
        }
        uint32_t tid = ct_find_named_type(ctx, tname);
        const CtType *ct = ct_get_type(ctx, tid);
        if (ct != NULL && ct->kind == CT_TY_ENUM) {
            return tid;
        }
        return CT_TYID_ERROR;
    }
    case AST_EXPR_UNARY: {
        uint32_t in = ct_infer_expr_type(ctx, expr->as.unary.operand);
        if (in == CT_TYID_ERROR) {
            return CT_TYID_ERROR;
        }
        if (expr->as.unary.op == AST_UN_REF) {
            return ct_intern_ref(ctx, false, in);
        }
        if (expr->as.unary.op == AST_UN_REF_MUT) {
            return ct_intern_ref(ctx, true, in);
        }
        if (expr->as.unary.op == AST_UN_DEREF) {
            const CtType *t = ct_get_type(ctx, in);
            if (t != NULL && (t->kind == CT_TY_REF || t->kind == CT_TY_PTR)) {
                return t->inner;
            }
            return CT_TYID_ERROR;
        }
        return in;
    }
    case AST_EXPR_FIELD: {
        uint32_t btid = ct_infer_expr_type(ctx, expr->as.field.base);
        const CtType *bt = ct_get_type(ctx, btid);
        if (bt != NULL && bt->kind == CT_TY_REF) {
            bt = ct_get_type(ctx, bt->inner);
        }
        if (bt != NULL && bt->kind == CT_TY_STRUCT && bt->decl != NULL) {
            for (size_t i = 0; i < bt->decl->field_count; i++) {
                if (bt->decl->fields[i].name == expr->as.field.field) {
                    return ct_resolve_type_for_infer(ctx,
                                                     bt->decl->fields[i].type);
                }
            }
        }
        return CT_TYID_ERROR;
    }
    case AST_EXPR_CALL: {
        const AstExpr *callee = expr->as.call.callee;
        if (callee == NULL) {
            return CT_TYID_ERROR;
        }
        if (callee->kind == AST_EXPR_IDENT) {
            if (callee->as.ident == ctx->sym_some &&
                expr->as.call.arg_count == 1) {
                uint32_t in = ct_infer_expr_type(ctx, expr->as.call.args[0]);
                return in != CT_TYID_ERROR ? ct_intern_option(ctx, in)
                                           : CT_TYID_ERROR;
            }
            const AstItem *fn = ct_find_fn_any(ctx, callee->as.ident);
            if (fn != NULL) {
                return ct_resolve_type_for_infer(ctx, fn->ret_type);
            }
            return CT_TYID_ERROR;
        }
        if (callee->kind == AST_EXPR_PATH) {
            if (callee->as.path.type_name == ctx->sym_option &&
                callee->as.path.member == ctx->sym_some &&
                expr->as.call.arg_count == 1) {
                uint32_t in = ct_infer_expr_type(ctx, expr->as.call.args[0]);
                return in != CT_TYID_ERROR ? ct_intern_option(ctx, in)
                                           : CT_TYID_ERROR;
            }
            SymId tname = callee->as.path.type_name;
            if (tname == ctx->sym_self_type &&
                ctx->cur_self_sym != SYM_INVALID) {
                tname = ctx->cur_self_sym;
            }
            uint32_t mret =
                ct_infer_method_ret_type(ctx, tname, callee->as.path.member);
            if (mret != CT_TYID_ERROR) {
                return mret;
            }
            uint32_t tid = ct_find_named_type(ctx, tname);
            const CtType *ct = ct_get_type(ctx, tid);
            if (ct != NULL && ct->kind == CT_TY_ENUM) {
                return tid;
            }
            return CT_TYID_ERROR;
        }
        if (callee->kind == AST_EXPR_FIELD) {
            uint32_t btid = ct_infer_expr_type(ctx, callee->as.field.base);
            const CtType *bt = ct_get_type(ctx, btid);
            SymId mname = callee->as.field.field;
            if (mname == ctx->sym_take && bt != NULL) {
                if (bt->kind == CT_TY_OPTION) {
                    return btid;
                }
                if (bt->kind == CT_TY_REF) {
                    const CtType *inn = ct_get_type(ctx, bt->inner);
                    if (inn != NULL && inn->kind == CT_TY_OPTION) {
                        return bt->inner;
                    }
                }
            }
            uint32_t rtid =
                ct_infer_method_ret_type_by_tid(ctx, btid, mname);
            if (rtid != CT_TYID_ERROR) {
                return rtid;
            }
            if (bt != NULL && bt->kind == CT_TY_REF) {
                rtid = ct_infer_method_ret_type_by_tid(ctx, bt->inner, mname);
                if (rtid != CT_TYID_ERROR) {
                    return rtid;
                }
            }
            return CT_TYID_ERROR;
        }
        return CT_TYID_ERROR;
    }
    case AST_EXPR_INDEX: {
        uint32_t btid = ct_infer_expr_type(ctx, expr->as.index.base);
        const CtType *bt = ct_get_type(ctx, btid);
        if (bt != NULL && bt->kind == CT_TY_REF) {
            bt = ct_get_type(ctx, bt->inner);
        }
        if (bt != NULL &&
            (bt->kind == CT_TY_ARRAY || bt->kind == CT_TY_SLICE)) {
            return bt->inner;
        }
        return CT_TYID_ERROR;
    }
    case AST_EXPR_SLICE: {
        uint32_t btid = ct_infer_expr_type(ctx, expr->as.slice.base);
        const CtType *bt = ct_get_type(ctx, btid);
        if (bt != NULL && bt->kind == CT_TY_REF) {
            bt = ct_get_type(ctx, bt->inner);
        }
        if (bt != NULL &&
            (bt->kind == CT_TY_ARRAY || bt->kind == CT_TY_SLICE)) {
            return ct_intern_slice(ctx, bt->inner);
        }
        return CT_TYID_ERROR;
    }
    case AST_EXPR_ARRAY_LIT: {
        if (expr->as.array_lit.elem_count == 0) {
            return CT_TYID_ERROR;
        }
        uint32_t et = ct_infer_expr_type(ctx, expr->as.array_lit.elems[0]);
        if (et == CT_TYID_ERROR) {
            return CT_TYID_ERROR;
        }
        return ct_intern_array(ctx, et, (uint64_t)expr->as.array_lit.elem_count);
    }
    case AST_EXPR_TRY: {
        uint32_t otid = ct_infer_expr_type(ctx, expr->as.try_expr.operand);
        const CtType *ot = ct_get_type(ctx, otid);
        if (ot != NULL &&
            (ot->kind == CT_TY_OPTION || ot->kind == CT_TY_RESULT)) {
            return ot->inner;
        }
        return CT_TYID_ERROR;
    }
    case AST_EXPR_CAST:
        return ct_resolve_type_for_infer(ctx, expr->as.cast.target_type);
    case AST_EXPR_UNSAFE_BLOCK:
        if (expr->as.unsafe_block != NULL &&
            expr->as.unsafe_block->tail_expr != NULL) {
            return ct_infer_expr_type(ctx, expr->as.unsafe_block->tail_expr);
        }
        return CT_TYID_ERROR;
    case AST_EXPR_MATCH:
        for (size_t i = 0; i < expr->as.match_expr.arm_count; i++) {
            const AstMatchArm *arm = &expr->as.match_expr.arms[i];
            uint32_t atid = CT_TYID_ERROR;
            if (arm->expr_body != NULL) {
                atid = ct_infer_expr_type(ctx, arm->expr_body);
            } else if (arm->block_body != NULL &&
                       arm->block_body->tail_expr != NULL) {
                atid = ct_infer_expr_type(ctx, arm->block_body->tail_expr);
            }
            if (atid != CT_TYID_ERROR) {
                return atid;
            }
        }
        return CT_TYID_ERROR;
    default:
        return CT_TYID_ERROR;
    }
}

static void shadow_pattern_bindings(CtCtx *ctx, const AstPattern *pat,
                                    uint32_t scrut_tid) {
    if (pat == NULL) {
        return;
    }
    if (pat->kind == AST_PAT_OR) {
        for (size_t i = 0; i < pat->alt_count; i++) {
            shadow_pattern_bindings(ctx, pat->alts[i], scrut_tid);
        }
        return;
    }
    const CtType *st = ct_get_type(ctx, scrut_tid);
    bool by_ref = false;
    bool ref_mut = false;
    if (st != NULL && st->kind == CT_TY_REF) {
        by_ref = true;
        ref_mut = st->is_mut;
        st = ct_get_type(ctx, st->inner);
    }
    for (size_t i = 0; i < pat->binding_count; i++) {
        if (pat->bindings[i] != SYM_INVALID) {
            uint32_t btid = CT_TYID_ERROR;
            if (st != NULL) {
                if (pat->kind == AST_PAT_SOME && st->kind == CT_TY_OPTION &&
                    i == 0) {
                    btid = st->inner;
                } else if (pat->kind == AST_PAT_OK &&
                           st->kind == CT_TY_RESULT && i == 0) {
                    btid = st->inner;
                } else if (pat->kind == AST_PAT_ERR &&
                           st->kind == CT_TY_RESULT && i == 0) {
                    btid = st->err_ty;
                } else if (pat->kind == AST_PAT_VARIANT &&
                           st->kind == CT_TY_ENUM && st->decl != NULL) {
                    for (size_t v = 0; v < st->decl->variant_count; v++) {
                        if (st->decl->variants[v].name == pat->member &&
                            i < st->decl->variants[v].payload_count) {
                            btid = ct_resolve_type_for_infer(
                                ctx, st->decl->variants[v].payload_types[i]);
                            break;
                        }
                    }
                }
                if (btid != CT_TYID_ERROR && by_ref) {
                    btid = ct_intern_ref(ctx, ref_mut, btid);
                }
            }
            (void)ct_define_runtime(ctx, pat->bindings[i], btid);
        }
    }
}

static AstExpr *expand_expr(CtCtx *ctx, AstExpr *expr);
static AstBlock *expand_block(CtCtx *ctx, AstBlock *block);
static AstStmt *expand_stmt(CtCtx *ctx, AstStmt *stmt);

static bool ct_find_method_self_idx(const CtCtx *ctx, const AstItem *meth,
                                    size_t *out_self_idx) {
    if (meth == NULL) {
        return false;
    }
    for (size_t i = 0; i < meth->param_count; i++) {
        if (meth->params[i].is_comptime) {
            continue;
        }
        if (meth->params[i].name == ctx->sym_self) {
            if (out_self_idx != NULL) {
                *out_self_idx = i;
            }
            return true;
        }
        return false;
    }
    return false;
}

static bool ct_specialize_method_call(CtCtx *ctx, AstExpr *expr,
                                      const CtMethodTemplate *mt,
                                      size_t skip_self_idx,
                                      SymId *out_spec_sym) {
    const AstItem *meth = mt->method;
    size_t expected_args =
        meth->param_count - (skip_self_idx < meth->param_count ? 1u : 0u);
    if (expr->as.call.arg_count != expected_args) {
        diag_error(ctx->diags, "E0504", expr->span,
                   "generic method '%s::%s' expects %zu argument(s), found %zu",
                   interner_cstr(ctx->interner, mt->target_struct),
                   interner_cstr(ctx->interner, meth->name), expected_args,
                   expr->as.call.arg_count);
        return false;
    }
    if (ctx->mono_method_cb == NULL) {
        diag_error(ctx->diags, "E0504", expr->span,
                   "monomorphization is not enabled for call to '%s::%s'",
                   interner_cstr(ctx->interner, mt->target_struct),
                   interner_cstr(ctx->interner, meth->name));
        return false;
    }

    size_t ct_count = 0;
    size_t rt_count = 0;
    for (size_t i = 0; i < meth->param_count; i++) {
        if (i == skip_self_idx) {
            continue;
        }
        if (meth->params[i].is_comptime) {
            ct_count++;
        } else {
            rt_count++;
        }
    }

    CtVal *ct_args =
        ct_count > 0 ? ARENA_NEW_ARRAY(ctx->arena, CtVal, ct_count) : NULL;
    AstExpr **rt_args =
        rt_count > 0 ? ARENA_NEW_ARRAY(ctx->arena, AstExpr *, rt_count) : NULL;

    size_t ci = 0;
    size_t ri = 0;
    size_t aidx = 0;
    bool ok = true;
    for (size_t i = 0; i < meth->param_count; i++) {
        if (i == skip_self_idx) {
            continue;
        }
        if (meth->params[i].is_comptime) {
            CtVal v = ct_coerce_comptime_arg(
                ctx, &meth->params[i],
                ct_eval_expr(ctx, expr->as.call.args[aidx]));
            if (!ct_validate_comptime_arg(ctx, &meth->params[i], v,
                                          expr->as.call.args[aidx]->span)) {
                ok = false;
            }
            if (ct_args != NULL) {
                ct_args[ci] = v;
            }
            ci++;
        } else {
            AstExpr *ra = expand_expr(ctx, expr->as.call.args[aidx]);
            if (rt_args != NULL) {
                rt_args[ri] = ra;
            }
            ri++;
        }
        aidx++;
    }
    if (!ok) {
        return false;
    }

    SymId spec_sym = ctx->mono_method_cb(
        ctx->mono_user, ctx, mt->target_struct, mt->impl_item, meth, ct_args,
        ct_count, expr->span);
    if (spec_sym == SYM_INVALID) {
        return false;
    }
    *out_spec_sym = spec_sym;
    expr->as.call.args = rt_args;
    expr->as.call.arg_count = rt_count;
    return true;
}

static bool impl_is_comptime_template(const AstItem *item) {
    return item != NULL && item->kind == AST_ITEM_IMPL && item->param_count > 0;
}

static void ct_register_impl_template(CtCtx *ctx, const AstItem *item) {
    if (ctx->impl_template_count == ctx->impl_template_cap) {
        size_t ncap =
            ctx->impl_template_cap == 0 ? 8 : ctx->impl_template_cap * 2;
        const AstItem **next =
            ARENA_NEW_ARRAY(ctx->arena, const AstItem *, ncap);
        if (next == NULL) {
            return;
        }
        if (ctx->impl_template_count > 0) {
            memcpy(next, ctx->impl_templates,
                   ctx->impl_template_count * sizeof(const AstItem *));
        }
        ctx->impl_templates = next;
        ctx->impl_template_cap = ncap;
    }
    ctx->impl_templates[ctx->impl_template_count++] = item;
}

static const CtImplSpec *ct_find_impl_spec(const CtCtx *ctx,
                                           const AstItem *impl_template,
                                           uint32_t target_tid,
                                           SymId method_name,
                                           const CtVal *method_ct_args,
                                           size_t method_ct_arg_count) {
    for (size_t i = 0; i < ctx->impl_spec_count; i++) {
        const CtImplSpec *s = &ctx->impl_specs[i];
        if (s->impl_template == impl_template && s->target_tid == target_tid &&
            s->method_name == method_name &&
            s->method_ct_arg_count == method_ct_arg_count &&
            ct_val_arrays_equal(s->method_ct_args, method_ct_args,
                                method_ct_arg_count)) {
            return s;
        }
    }
    return NULL;
}

static void ct_record_impl_spec(CtCtx *ctx, const AstItem *impl_template,
                                uint32_t target_tid, SymId method_name,
                                const CtVal *method_ct_args,
                                size_t method_ct_arg_count,
                                SymId mangled_method_name) {
    if (ctx->impl_spec_count == ctx->impl_spec_cap) {
        size_t ncap = ctx->impl_spec_cap == 0 ? 16 : ctx->impl_spec_cap * 2;
        CtImplSpec *next = ARENA_NEW_ARRAY(ctx->arena, CtImplSpec, ncap);
        if (next == NULL) {
            return;
        }
        if (ctx->impl_spec_count > 0) {
            memcpy(next, ctx->impl_specs,
                   ctx->impl_spec_count * sizeof(CtImplSpec));
        }
        ctx->impl_specs = next;
        ctx->impl_spec_cap = ncap;
    }
    CtImplSpec *s = &ctx->impl_specs[ctx->impl_spec_count++];
    s->impl_template = impl_template;
    s->target_tid = target_tid;
    s->method_name = method_name;
    s->method_ct_args =
        ct_val_clone_array(ctx->arena, method_ct_args, method_ct_arg_count);
    s->method_ct_arg_count = method_ct_arg_count;
    s->mangled_method_name = mangled_method_name;
}

static bool ct_comptime_arg_matches_param(CtCtx *ctx, const AstParam *param,
                                          CtVal val) {
    if (val.kind == CT_ERR) {
        return false;
    }
    if (param->type == NULL || param->type->kind == AST_TYPE_TYPE) {
        return val.kind == CT_TYPE;
    }
    if (ct_param_is_trait_bounded(ctx, param)) {
        if (val.kind != CT_TYPE) {
            return false;
        }
        size_t bound_count = 1 + param->extra_bound_count;
        for (size_t b = 0; b < bound_count; b++) {
            const AstType *bty =
                (b == 0) ? param->type : param->extra_bounds[b - 1];
            if (bty == NULL || bty->kind != AST_TYPE_NAMED ||
                ct_find_trait(ctx, bty->as.named.name) == NULL) {
                return false;
            }
            if (!ct_type_implements_trait(ctx, val.as.type_id,
                                          bty->as.named.name)) {
                return false;
            }
        }
        return true;
    }
    if (param->type->kind == AST_TYPE_NAMED) {
        SymId tname = param->type->as.named.name;
        if (tname == ctx->sym_bool) {
            return val.kind == CT_BOOL;
        }
        if (tname == ctx->sym_i8 || tname == ctx->sym_i16 ||
            tname == ctx->sym_i32 || tname == ctx->sym_u8 ||
            tname == ctx->sym_u16 || tname == ctx->sym_usize ||
            tname == ctx->sym_isize || tname == ctx->sym_u32 ||
            tname == ctx->sym_u64 || tname == ctx->sym_i64) {
            if (val.kind != CT_INT) {
                return false;
            }
            if ((tname == ctx->sym_usize || tname == ctx->sym_u8 ||
                 tname == ctx->sym_u16 || tname == ctx->sym_u32 ||
                 tname == ctx->sym_u64) &&
                val.as.int_val < 0) {
                return false;
            }
            if (tname == ctx->sym_u8 && val.as.int_val > 255) {
                return false;
            }
            if (tname == ctx->sym_u16 && val.as.int_val > 65535) {
                return false;
            }
            if (tname == ctx->sym_i8 &&
                (val.as.int_val < -128 || val.as.int_val > 127)) {
                return false;
            }
            if (tname == ctx->sym_i16 &&
                (val.as.int_val < -32768 || val.as.int_val > 32767)) {
                return false;
            }
            return true;
        }
        if (tname == ctx->sym_f32 || tname == ctx->sym_f64) {
            return val.kind == CT_FLOAT;
        }
    }
    return false;
}

static bool ct_unify_type_pat(CtCtx *ctx, const AstItem *tmpl,
                              const AstType *pat, uint32_t tid, CtVal *bound,
                              bool *is_bound, int depth);

static bool ct_unify_expr_pat(CtCtx *ctx, const AstItem *tmpl,
                              const AstExpr *pat_expr, CtVal val, CtVal *bound,
                              bool *is_bound, int depth) {
    if (depth > 32 || pat_expr == NULL) {
        return false;
    }
    if (pat_expr->kind == AST_EXPR_IDENT) {
        SymId pname = pat_expr->as.ident;
        for (size_t k = 0; k < tmpl->param_count; k++) {
            if (tmpl->params[k].name == pname) {
                if (!is_bound[k]) {
                    bound[k] = val;
                    is_bound[k] = true;
                    return true;
                }
                return ct_val_equal(bound[k], val);
            }
        }
        if (val.kind == CT_TYPE) {
            uint32_t resolved = ct_find_named_type(ctx, pname);
            return resolved != CT_TYID_ERROR && resolved == val.as.type_id;
        }
        CtVal cval;
        if (ct_lookup_const(ctx, pname, &cval)) {
            return ct_val_equal(cval, val);
        }
        return false;
    }
    if (val.kind == CT_TYPE) {
        uint32_t tid = val.as.type_id;
        const CtType *t = ct_get_type(ctx, tid);
        if (t == NULL) {
            return false;
        }
        if (pat_expr->kind == AST_EXPR_UNIT_LIT) {
            return t->kind == CT_TY_UNIT;
        }
        if (pat_expr->kind == AST_EXPR_TYPE_LIT) {
            return ct_unify_type_pat(ctx, tmpl, pat_expr->as.type_lit, tid,
                                     bound, is_bound, depth + 1);
        }
        if (pat_expr->kind == AST_EXPR_UNARY &&
            (pat_expr->as.unary.op == AST_UN_REF ||
             pat_expr->as.unary.op == AST_UN_REF_MUT)) {
            bool pat_mut = (pat_expr->as.unary.op == AST_UN_REF_MUT);
            if (t->kind != CT_TY_REF || t->is_mut != pat_mut) {
                return false;
            }
            const AstExpr *inner_e = pat_expr->as.unary.operand;
            if (inner_e != NULL && inner_e->kind == AST_EXPR_ARRAY_LIT &&
                inner_e->as.array_lit.elem_count == 1) {
                const CtType *in_t = ct_get_type(ctx, t->inner);
                if (in_t == NULL || in_t->kind != CT_TY_SLICE) {
                    return false;
                }
                return ct_unify_expr_pat(ctx, tmpl,
                                         inner_e->as.array_lit.elems[0],
                                         ct_type_val(in_t->inner), bound,
                                         is_bound, depth + 1);
            }
            return ct_unify_expr_pat(ctx, tmpl, inner_e, ct_type_val(t->inner),
                                     bound, is_bound, depth + 1);
        }
        if (pat_expr->kind == AST_EXPR_ARRAY_REPEAT) {
            if (t->kind != CT_TY_ARRAY) {
                return false;
            }
            return ct_unify_expr_pat(ctx, tmpl, pat_expr->as.array_repeat.elem,
                                     ct_type_val(t->inner), bound, is_bound,
                                     depth + 1) &&
                   ct_unify_expr_pat(ctx, tmpl,
                                     pat_expr->as.array_repeat.len_expr,
                                     ct_int((int64_t)t->array_len), bound,
                                     is_bound, depth + 1);
        }
        if (pat_expr->kind == AST_EXPR_CALL &&
            pat_expr->as.call.callee != NULL &&
            pat_expr->as.call.callee->kind == AST_EXPR_IDENT) {
            SymId callee = pat_expr->as.call.callee->as.ident;
            for (size_t mi = 0; mi < ctx->memo_count; mi++) {
                const CtTypeMemo *m = &ctx->memos[mi];
                if (m->result_type_id == tid && m->fn_name == callee &&
                    m->arg_count == pat_expr->as.call.arg_count) {
                    bool ok = true;
                    for (size_t a = 0; a < m->arg_count; a++) {
                        if (!ct_unify_expr_pat(ctx, tmpl,
                                               pat_expr->as.call.args[a],
                                               m->args[a], bound, is_bound,
                                               depth + 1)) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok) {
                        return true;
                    }
                }
            }
        }
        return false;
    }
    if (val.kind == CT_INT && pat_expr->kind == AST_EXPR_INT_LIT) {
        return (int64_t)pat_expr->as.int_val == val.as.int_val;
    }
    if (val.kind == CT_BOOL && pat_expr->kind == AST_EXPR_BOOL_LIT) {
        return pat_expr->as.bool_val == val.as.bool_val;
    }
    return false;
}

static bool ct_unify_type_pat(CtCtx *ctx, const AstItem *tmpl,
                              const AstType *pat, uint32_t tid, CtVal *bound,
                              bool *is_bound, int depth) {
    if (depth > 32 || pat == NULL || tid == CT_TYID_ERROR) {
        return false;
    }
    const CtType *t = ct_get_type(ctx, tid);
    if (t == NULL) {
        return false;
    }
    switch (pat->kind) {
    case AST_TYPE_UNIT:
        return t->kind == CT_TY_UNIT;
    case AST_TYPE_NAMED: {
        if (pat->as.named.type_arg_count == 0) {
            SymId pname = pat->as.named.name;
            for (size_t k = 0; k < tmpl->param_count; k++) {
                if (tmpl->params[k].name == pname) {
                    if (!is_bound[k]) {
                        bound[k] = ct_type_val(tid);
                        is_bound[k] = true;
                        return true;
                    }
                    return bound[k].kind == CT_TYPE &&
                           bound[k].as.type_id == tid;
                }
            }
            uint32_t resolved = ct_resolve_type_for_infer(ctx, pat);
            return resolved != CT_TYID_ERROR && resolved == tid;
        }
        if (pat->as.named.name == ctx->sym_option &&
            pat->as.named.type_arg_count == 1) {
            if (t->kind != CT_TY_OPTION) {
                return false;
            }
            return ct_unify_type_pat(ctx, tmpl, pat->as.named.type_args[0],
                                     t->inner, bound, is_bound, depth + 1);
        }
        if (pat->as.named.name == ctx->sym_result &&
            pat->as.named.type_arg_count == 2) {
            if (t->kind != CT_TY_RESULT) {
                return false;
            }
            return ct_unify_type_pat(ctx, tmpl, pat->as.named.type_args[0],
                                     t->inner, bound, is_bound, depth + 1) &&
                   ct_unify_type_pat(ctx, tmpl, pat->as.named.type_args[1],
                                     t->err_ty, bound, is_bound, depth + 1);
        }
        return false;
    }
    case AST_TYPE_REF:
        if (t->kind != CT_TY_REF || t->is_mut != pat->as.ref.is_mut) {
            return false;
        }
        return ct_unify_type_pat(ctx, tmpl, pat->as.ref.inner, t->inner, bound,
                                 is_bound, depth + 1);
    case AST_TYPE_PTR:
        if (t->kind != CT_TY_PTR || t->is_mut != pat->as.ptr.is_mut) {
            return false;
        }
        return ct_unify_type_pat(ctx, tmpl, pat->as.ptr.pointee, t->inner,
                                 bound, is_bound, depth + 1);
    case AST_TYPE_SLICE:
        if (t->kind != CT_TY_SLICE) {
            return false;
        }
        return ct_unify_type_pat(ctx, tmpl, pat->as.slice_elem, t->inner, bound,
                                 is_bound, depth + 1);
    case AST_TYPE_ARRAY: {
        if (t->kind != CT_TY_ARRAY) {
            return false;
        }
        if (!ct_unify_type_pat(ctx, tmpl, pat->as.array.elem, t->inner, bound,
                               is_bound, depth + 1)) {
            return false;
        }
        const AstExpr *le = pat->as.array.len_expr;
        if (le == NULL) {
            return false;
        }
        if (le->kind == AST_EXPR_IDENT) {
            for (size_t k = 0; k < tmpl->param_count; k++) {
                if (tmpl->params[k].name == le->as.ident) {
                    if (!is_bound[k]) {
                        bound[k] = ct_int((int64_t)t->array_len);
                        is_bound[k] = true;
                        return true;
                    }
                    return bound[k].kind == CT_INT &&
                           bound[k].as.int_val >= 0 &&
                           (uint64_t)bound[k].as.int_val == t->array_len;
                }
            }
        }
        if (le->kind == AST_EXPR_INT_LIT) {
            return le->as.int_val == t->array_len;
        }
        return false;
    }
    case AST_TYPE_FN_PTR:
        if (t->kind != CT_TY_FN_PTR ||
            t->fn_is_unsafe != pat->as.fn_ptr.is_unsafe ||
            t->fn_param_count != pat->as.fn_ptr.param_count) {
            return false;
        }
        for (size_t i = 0; i < pat->as.fn_ptr.param_count; i++) {
            if (!ct_unify_type_pat(ctx, tmpl, pat->as.fn_ptr.param_types[i],
                                   t->fn_params[i], bound, is_bound,
                                   depth + 1)) {
                return false;
            }
        }
        return ct_unify_type_pat(ctx, tmpl, pat->as.fn_ptr.ret_type, t->fn_ret,
                                 bound, is_bound, depth + 1);
    case AST_TYPE_CALL: {
        SymId callee = pat->as.type_call.callee;
        for (size_t mi = 0; mi < ctx->memo_count; mi++) {
            const CtTypeMemo *m = &ctx->memos[mi];
            if (m->result_type_id == tid && m->fn_name == callee &&
                m->arg_count == pat->as.type_call.arg_count) {
                CtVal *saved_bound =
                    ARENA_NEW_ARRAY(ctx->arena, CtVal, tmpl->param_count);
                bool *saved_is_bound =
                    ARENA_NEW_ARRAY(ctx->arena, bool, tmpl->param_count);
                if (saved_bound == NULL || saved_is_bound == NULL) {
                    return false;
                }
                memcpy(saved_bound, bound, tmpl->param_count * sizeof(CtVal));
                memcpy(saved_is_bound, is_bound,
                       tmpl->param_count * sizeof(bool));
                bool ok = true;
                for (size_t a = 0; a < m->arg_count; a++) {
                    if (!ct_unify_expr_pat(ctx, tmpl,
                                           pat->as.type_call.args[a],
                                           m->args[a], bound, is_bound,
                                           depth + 1)) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    return true;
                }
                memcpy(bound, saved_bound, tmpl->param_count * sizeof(CtVal));
                memcpy(is_bound, saved_is_bound,
                       tmpl->param_count * sizeof(bool));
            }
        }
        return false;
    }
    default:
        return false;
    }
}

static bool ct_unify_impl_target(CtCtx *ctx, const AstItem *tmpl,
                                 uint32_t concrete_tid, CtVal *out_bound) {
    if (tmpl == NULL || tmpl->target_type == NULL || tmpl->param_count == 0 ||
        concrete_tid == CT_TYID_ERROR) {
        return false;
    }
    bool *is_bound = ARENA_NEW_ARRAY(ctx->arena, bool, tmpl->param_count);
    if (is_bound == NULL) {
        return false;
    }
    if (!ct_unify_type_pat(ctx, tmpl, tmpl->target_type, concrete_tid,
                           out_bound, is_bound, 0)) {
        return false;
    }
    for (size_t k = 0; k < tmpl->param_count; k++) {
        if (!is_bound[k]) {
            return false;
        }
        if (!ct_comptime_arg_matches_param(ctx, &tmpl->params[k],
                                           out_bound[k])) {
            return false;
        }
    }
    return true;
}

static AstItem *ct_make_concrete_impl_header(CtCtx *ctx, const AstItem *tmpl,
                                             uint32_t target_tid) {
    AstItem *spec = ARENA_NEW(ctx->arena, AstItem);
    if (spec == NULL) {
        return NULL;
    }
    spec->kind = AST_ITEM_IMPL;
    spec->owner_mod_id = tmpl->owner_mod_id;
    spec->span = tmpl->span;
    spec->name_span = tmpl->name_span;
    spec->trait_name = tmpl->trait_name;
    spec->trait_name_span = tmpl->trait_name_span;
    if (tmpl->lifetime_param_count > 0) {
        size_t n = tmpl->lifetime_param_count;
        spec->lifetime_params = ARENA_NEW_ARRAY(ctx->arena, SymId, n);
        spec->lifetime_param_spans = ARENA_NEW_ARRAY(ctx->arena, Span, n);
        spec->lifetime_param_count = n;
        memcpy(spec->lifetime_params, tmpl->lifetime_params, n * sizeof(SymId));
        memcpy(spec->lifetime_param_spans, tmpl->lifetime_param_spans,
               n * sizeof(Span));
    }

    AstType *cloned_target = ast_clone_type(ctx->arena, tmpl->target_type);
    AstType *expanded_target = expand_type(ctx, cloned_target);
    if (expanded_target == NULL) {
        expanded_target = ct_type_to_ast(ctx, target_tid, tmpl->name_span);
    }
    if (expanded_target != NULL && expanded_target->kind == AST_TYPE_NAMED &&
        expanded_target->as.named.type_arg_count == 0) {
        spec->name = expanded_target->as.named.name;
        if (expanded_target->as.named.lifetime_arg_count > 0) {
            spec->target_lifetime_args =
                expanded_target->as.named.lifetime_args;
            spec->target_lifetime_arg_spans =
                expanded_target->as.named.lifetime_arg_spans;
            spec->target_lifetime_arg_count =
                expanded_target->as.named.lifetime_arg_count;
        }
        spec->target_type = NULL;
    } else {
        spec->target_type = expanded_target;
        if (expanded_target != NULL &&
            expanded_target->kind == AST_TYPE_NAMED) {
            spec->name = expanded_target->as.named.name;
        }
    }
    return spec;
}

static void ct_instantiate_trait_impl(CtCtx *ctx, const AstItem *tmpl,
                                      uint32_t target_tid,
                                      const CtVal *bound) {
    if (tmpl == NULL || tmpl->trait_name == SYM_INVALID) {
        return;
    }
    if (ct_find_impl_spec(ctx, tmpl, target_tid, SYM_INVALID, NULL, 0) !=
        NULL) {
        return;
    }
    /* Memoize before expanding method bodies so recursive trait impls
     * (e.g. Option<Option<i32>>::eq) terminate cleanly. */
    ct_record_impl_spec(ctx, tmpl, target_tid, SYM_INVALID, NULL, 0,
                        SYM_INVALID);

    CtScope *saved_scope = ctx->scope;
    SymId saved_self_sym = ctx->cur_self_sym;
    uint32_t saved_self_tid = ctx->cur_self_type_id;
    uint32_t saved_mod_id = ctx->cur_mod_id;

    const CtType *t = ct_get_type(ctx, target_tid);
    ctx->scope = NULL;
    ctx->cur_self_sym =
        (t != NULL && (t->kind == CT_TY_STRUCT || t->kind == CT_TY_ENUM))
            ? t->name
            : SYM_INVALID;
    ctx->cur_self_type_id = target_tid;
    ctx->cur_mod_id = tmpl->owner_mod_id;

    ct_push_scope(ctx);
    for (size_t k = 0; k < tmpl->param_count; k++) {
        (void)ct_define(ctx, tmpl->params[k].name, false, true, bound[k]);
    }

    AstItem *spec_impl = ct_make_concrete_impl_header(ctx, tmpl, target_tid);
    if (spec_impl != NULL) {
        spec_impl->method_count = tmpl->method_count;
        if (tmpl->method_count > 0) {
            spec_impl->methods =
                ARENA_NEW_ARRAY(ctx->arena, AstItem *, tmpl->method_count);
            for (size_t m = 0; m < tmpl->method_count; m++) {
                const AstItem *src_m = tmpl->methods[m];
                AstItem *cm = ast_clone_fn_item(ctx->arena, src_m, src_m->name,
                                                false);
                if (cm != NULL) {
                    cm->owner_mod_id = src_m->owner_mod_id != 0
                                           ? src_m->owner_mod_id
                                           : tmpl->owner_mod_id;
                    for (size_t p = 0; p < cm->param_count; p++) {
                        cm->params[p].type =
                            expand_type(ctx, cm->params[p].type);
                    }
                    cm->ret_type = expand_type(ctx, cm->ret_type);
                }
                spec_impl->methods[m] = cm;
            }
        }
        ct_add_gen_item(ctx, spec_impl);

        for (size_t m = 0; m < spec_impl->method_count; m++) {
            AstItem *cm = spec_impl->methods[m];
            if (cm == NULL) {
                continue;
            }
            ct_push_scope(ctx);
            for (size_t p = 0; p < cm->param_count; p++) {
                uint32_t ptid =
                    ct_resolve_type_for_infer(ctx, cm->params[p].type);
                (void)ct_define_runtime(ctx, cm->params[p].name, ptid);
            }
            cm->body = expand_block(ctx, cm->body);
            ct_pop_scope(ctx);
        }
    }

    ct_pop_scope(ctx);
    ctx->scope = saved_scope;
    ctx->cur_self_sym = saved_self_sym;
    ctx->cur_self_type_id = saved_self_tid;
    ctx->cur_mod_id = saved_mod_id;
}

static SymId ct_instantiate_inherent_method(CtCtx *ctx, const AstItem *tmpl,
                                            uint32_t target_tid,
                                            const CtVal *impl_bound,
                                            const AstItem *meth_tmpl,
                                            const CtVal *meth_ct_args,
                                            size_t meth_ct_arg_count) {
    const CtImplSpec *existing =
        ct_find_impl_spec(ctx, tmpl, target_tid, meth_tmpl->name, meth_ct_args,
                          meth_ct_arg_count);
    if (existing != NULL) {
        return existing->mangled_method_name;
    }

    SymId out_name =
        meth_ct_arg_count > 0
            ? ct_mangle_sym(ctx, meth_tmpl->name, meth_ct_args,
                            meth_ct_arg_count)
            : meth_tmpl->name;
    ct_record_impl_spec(ctx, tmpl, target_tid, meth_tmpl->name, meth_ct_args,
                        meth_ct_arg_count, out_name);

    CtScope *saved_scope = ctx->scope;
    SymId saved_self_sym = ctx->cur_self_sym;
    uint32_t saved_self_tid = ctx->cur_self_type_id;
    uint32_t saved_mod_id = ctx->cur_mod_id;

    const CtType *t = ct_get_type(ctx, target_tid);
    ctx->scope = NULL;
    ctx->cur_self_sym =
        (t != NULL && (t->kind == CT_TY_STRUCT || t->kind == CT_TY_ENUM))
            ? t->name
            : SYM_INVALID;
    ctx->cur_self_type_id = target_tid;
    ctx->cur_mod_id = meth_tmpl->owner_mod_id != 0 ? meth_tmpl->owner_mod_id
                                                   : tmpl->owner_mod_id;

    ct_push_scope(ctx);
    for (size_t k = 0; k < tmpl->param_count; k++) {
        (void)ct_define(ctx, tmpl->params[k].name, false, true, impl_bound[k]);
    }
    size_t ci = 0;
    for (size_t p = 0; p < meth_tmpl->param_count; p++) {
        if (meth_tmpl->params[p].is_comptime && ci < meth_ct_arg_count) {
            (void)ct_define(ctx, meth_tmpl->params[p].name, false, true,
                            meth_ct_args[ci]);
            ci++;
        }
    }

    AstItem *spec_meth = ast_clone_fn_item(ctx->arena, meth_tmpl, out_name,
                                           meth_ct_arg_count > 0);
    if (spec_meth != NULL) {
        spec_meth->owner_mod_id = ctx->cur_mod_id;
        for (size_t p = 0; p < spec_meth->param_count; p++) {
            spec_meth->params[p].type =
                expand_type(ctx, spec_meth->params[p].type);
        }
        spec_meth->ret_type = expand_type(ctx, spec_meth->ret_type);

        AstItem *spec_impl =
            ct_make_concrete_impl_header(ctx, tmpl, target_tid);
        if (spec_impl != NULL) {
            spec_impl->methods = ARENA_NEW_ARRAY(ctx->arena, AstItem *, 1);
            if (spec_impl->methods != NULL) {
                spec_impl->methods[0] = spec_meth;
                spec_impl->method_count = 1;
            }
            ct_add_gen_item(ctx, spec_impl);
        }

        ct_push_scope(ctx);
        for (size_t p = 0; p < spec_meth->param_count; p++) {
            uint32_t ptid =
                ct_resolve_type_for_infer(ctx, spec_meth->params[p].type);
            (void)ct_define_runtime(ctx, spec_meth->params[p].name, ptid);
        }
        spec_meth->body = expand_block(ctx, spec_meth->body);
        ct_pop_scope(ctx);
    }

    ct_pop_scope(ctx);
    ctx->scope = saved_scope;
    ctx->cur_self_sym = saved_self_sym;
    ctx->cur_self_type_id = saved_self_tid;
    ctx->cur_mod_id = saved_mod_id;
    return out_name;
}

static bool ct_has_concrete_mod_method(CtCtx *ctx, uint32_t target_tid,
                                       SymId method_name) {
    const CtType *t = ct_get_type(ctx, target_tid);
    if (t == NULL) {
        return false;
    }
    SymId tname = ct_type_sym_name(ctx, t);
    for (size_t i = 0; i < ctx->mod->item_count; i++) {
        const AstItem *it = ctx->mod->items[i];
        if (it->kind == AST_ITEM_IMPL && it->param_count == 0 &&
            ct_impl_matches_type(ctx, it, target_tid, tname)) {
            for (size_t m = 0; m < it->method_count; m++) {
                if (it->methods[m]->name == method_name) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool ct_try_specialize_generic_impl_call(CtCtx *ctx, AstExpr *expr,
                                                uint32_t target_tid,
                                                SymId method_name,
                                                bool is_dot_call,
                                                SymId *out_method_sym) {
    if (target_tid == CT_TYID_ERROR || ctx->impl_template_count == 0) {
        return false;
    }
    if (ct_has_concrete_mod_method(ctx, target_tid, method_name)) {
        return false;
    }
    for (size_t i = 0; i < ctx->impl_template_count; i++) {
        const AstItem *tmpl = ctx->impl_templates[i];
        const AstItem *meth = NULL;
        for (size_t m = 0; m < tmpl->method_count; m++) {
            if (tmpl->methods[m]->name == method_name) {
                meth = tmpl->methods[m];
                break;
            }
        }
        if (meth == NULL) {
            continue;
        }
        size_t skip_self_idx = SIZE_MAX;
        if (is_dot_call) {
            if (!ct_find_method_self_idx(ctx, meth, &skip_self_idx)) {
                continue;
            }
        }
        CtVal *impl_bound =
            ARENA_NEW_ARRAY(ctx->arena, CtVal, tmpl->param_count);
        if (impl_bound == NULL) {
            continue;
        }
        if (!ct_unify_impl_target(ctx, tmpl, target_tid, impl_bound)) {
            continue;
        }
        if (tmpl->trait_name != SYM_INVALID) {
            ct_instantiate_trait_impl(ctx, tmpl, target_tid, impl_bound);
            for (size_t a = 0; a < expr->as.call.arg_count; a++) {
                expr->as.call.args[a] = expand_expr(ctx, expr->as.call.args[a]);
            }
            *out_method_sym = method_name;
            return true;
        }
        if (fn_is_generic_runtime(meth)) {
            size_t expected_args =
                meth->param_count - (skip_self_idx < meth->param_count ? 1u : 0u);
            if (expr->as.call.arg_count != expected_args) {
                diag_error(ctx->diags, "E0504", expr->span,
                           "generic method '%s' expects %zu argument(s), "
                           "found %zu",
                           interner_cstr(ctx->interner, meth->name),
                           expected_args, expr->as.call.arg_count);
                return true;
            }
            size_t ct_count = 0;
            size_t rt_count = 0;
            for (size_t p = 0; p < meth->param_count; p++) {
                if (p == skip_self_idx) {
                    continue;
                }
                if (meth->params[p].is_comptime) {
                    ct_count++;
                } else {
                    rt_count++;
                }
            }
            CtVal *ct_args =
                ct_count > 0 ? ARENA_NEW_ARRAY(ctx->arena, CtVal, ct_count)
                             : NULL;
            AstExpr **rt_args =
                rt_count > 0 ? ARENA_NEW_ARRAY(ctx->arena, AstExpr *, rt_count)
                             : NULL;
            size_t ci = 0;
            size_t ri = 0;
            size_t aidx = 0;
            bool ok = true;
            for (size_t p = 0; p < meth->param_count; p++) {
                if (p == skip_self_idx) {
                    continue;
                }
                if (meth->params[p].is_comptime) {
                    CtVal v = ct_coerce_comptime_arg(
                        ctx, &meth->params[p],
                        ct_eval_expr(ctx, expr->as.call.args[aidx]));
                    if (!ct_validate_comptime_arg(
                            ctx, &meth->params[p], v,
                            expr->as.call.args[aidx]->span)) {
                        ok = false;
                    }
                    if (ct_args != NULL) {
                        ct_args[ci] = v;
                    }
                    ci++;
                } else {
                    AstExpr *ra = expand_expr(ctx, expr->as.call.args[aidx]);
                    if (rt_args != NULL) {
                        rt_args[ri] = ra;
                    }
                    ri++;
                }
                aidx++;
            }
            if (!ok) {
                return true;
            }
            SymId spec_sym = ct_instantiate_inherent_method(
                ctx, tmpl, target_tid, impl_bound, meth, ct_args, ct_count);
            *out_method_sym = spec_sym;
            expr->as.call.args = rt_args;
            expr->as.call.arg_count = rt_count;
            return true;
        }
        (void)ct_instantiate_inherent_method(ctx, tmpl, target_tid, impl_bound,
                                             meth, NULL, 0);
        for (size_t a = 0; a < expr->as.call.arg_count; a++) {
            expr->as.call.args[a] = expand_expr(ctx, expr->as.call.args[a]);
        }
        *out_method_sym = method_name;
        return true;
    }
    return false;
}

static AstExpr *expand_expr(CtCtx *ctx, AstExpr *expr);
static AstBlock *expand_block(CtCtx *ctx, AstBlock *block);
static AstStmt *expand_stmt(CtCtx *ctx, AstStmt *stmt);

static AstExpr *expand_expr(CtCtx *ctx, AstExpr *expr) {
    if (expr == NULL) {
        return NULL;
    }
    switch (expr->kind) {
    case AST_EXPR_IDENT: {
        CtSlot *slot = ct_lookup(ctx, expr->as.ident);
        if (slot != NULL && slot->initialized && slot->val.kind != CT_TYPE &&
            slot->val.kind != CT_ERR) {
            AstExpr *promoted = ct_promote_value(ctx, slot->val, expr->span);
            return promoted != NULL ? promoted : expr;
        }
        return expr;
    }
    case AST_EXPR_PATH: {
        if (expr->as.path.type_call != NULL) {
            CtVal tv = ct_eval_expr(ctx, expr->as.path.type_call);
            if (tv.kind == CT_TYPE) {
                const CtType *ct = ct_get_type(ctx, tv.as.type_id);
                if (ct != NULL &&
                    (ct->kind == CT_TY_STRUCT || ct->kind == CT_TY_ENUM)) {
                    expr->as.path.type_name = ct->name;
                    expr->as.path.type_call = NULL;
                } else {
                    diag_error(ctx->diags, "E0504", expr->as.path.type_span,
                               "associated item target must evaluate to a "
                               "struct or enum type");
                }
            }
            return expr;
        }
        CtSlot *slot = ct_lookup(ctx, expr->as.path.type_name);
        if (slot != NULL && slot->initialized && slot->val.kind == CT_TYPE) {
            const CtType *ct = ct_get_type(ctx, slot->val.as.type_id);
            if (ct != NULL &&
                (ct->kind == CT_TY_ENUM || ct->kind == CT_TY_STRUCT)) {
                expr->as.path.type_name = ct->name;
            }
        }
        return expr;
    }
    case AST_EXPR_COMPTIME_BLOCK: {
        bool saved_ret = ctx->returned;
        bool saved_brk = ctx->broke;
        bool saved_cont = ctx->continued;
        uint32_t saved_ld = ctx->loop_depth;
        CtVal saved_rv = ctx->ret_val;
        ctx->returned = false;
        ctx->broke = false;
        ctx->continued = false;
        ctx->loop_depth = 0;
        ctx->ret_val = ct_unit();

        CtVal v = ct_eval_block(ctx, expr->as.comptime_block);
        CtVal out = ctx->returned ? ctx->ret_val : v;

        ctx->returned = saved_ret;
        ctx->broke = saved_brk;
        ctx->continued = saved_cont;
        ctx->loop_depth = saved_ld;
        ctx->ret_val = saved_rv;

        if (out.kind == CT_ERR) {
            return expr;
        }
        AstExpr *promoted = ct_promote_value(ctx, out, expr->span);
        return promoted != NULL ? promoted : expr;
    }
    case AST_EXPR_UNARY:
        expr->as.unary.operand = expand_expr(ctx, expr->as.unary.operand);
        return expr;
    case AST_EXPR_BINARY:
        expr->as.binary.lhs = expand_expr(ctx, expr->as.binary.lhs);
        expr->as.binary.rhs = expand_expr(ctx, expr->as.binary.rhs);
        return expr;
    case AST_EXPR_CALL: {
        /* Direct config.* query in runtime expression */
        if (expr_is_config_call(ctx, expr)) {
            CtVal v = ct_eval_config_call(ctx, expr);
            if (v.kind == CT_ERR) {
                return expr;
            }
            AstExpr *promoted = ct_promote_value(ctx, v, expr->span);
            return promoted != NULL ? promoted : expr;
        }

        /* Direct type reflection intrinsic call in runtime expr (e.g. T.size()) */
        if (expr->as.call.callee != NULL &&
            expr->as.call.callee->kind == AST_EXPR_FIELD &&
            expr_is_type_reflection_base(ctx,
                                         expr->as.call.callee->as.field.base)) {
            CtVal v = ct_eval_expr(ctx, expr);
            if (v.kind == CT_ERR) {
                return expr;
            }
            AstExpr *promoted = ct_promote_value(ctx, v, expr->span);
            return promoted != NULL ? promoted : expr;
        }

        /* Generic runtime function call -> on-demand monomorphization */
        if (expr->as.call.callee != NULL &&
            expr->as.call.callee->kind == AST_EXPR_IDENT) {
            const AstItem *fn =
                ct_find_fn(ctx, expr->as.call.callee->as.ident);
            if (fn != NULL && fn_is_generic_runtime(fn)) {
                if (expr->as.call.arg_count != fn->param_count) {
                    diag_error(ctx->diags, "E0504", expr->span,
                               "generic function '%s' expects %zu argument(s), "
                               "found %zu",
                               interner_cstr(ctx->interner, fn->name),
                               fn->param_count, expr->as.call.arg_count);
                    return expr;
                }
                if (ctx->mono_cb == NULL) {
                    diag_error(ctx->diags, "E0504", expr->span,
                               "monomorphization is not enabled for call to "
                               "'%s'",
                               interner_cstr(ctx->interner, fn->name));
                    return expr;
                }

                size_t ct_count = 0;
                size_t rt_count = 0;
                for (size_t i = 0; i < fn->param_count; i++) {
                    if (fn->params[i].is_comptime) {
                        ct_count++;
                    } else {
                        rt_count++;
                    }
                }

                CtVal *ct_args =
                    ct_count > 0
                        ? ARENA_NEW_ARRAY(ctx->arena, CtVal, ct_count)
                        : NULL;
                AstExpr **rt_args =
                    rt_count > 0
                        ? ARENA_NEW_ARRAY(ctx->arena, AstExpr *, rt_count)
                        : NULL;

                size_t ci = 0;
                size_t ri = 0;
                bool ok = true;
                for (size_t i = 0; i < fn->param_count; i++) {
                    if (fn->params[i].is_comptime) {
                        CtVal v = ct_coerce_comptime_arg(
                            ctx, &fn->params[i],
                            ct_eval_expr(ctx, expr->as.call.args[i]));
                        if (!ct_validate_comptime_arg(
                                ctx, &fn->params[i], v,
                                expr->as.call.args[i]->span)) {
                            ok = false;
                        }
                        if (ct_args != NULL) {
                            ct_args[ci] = v;
                        }
                        ci++;
                    } else {
                        AstExpr *ra = expand_expr(ctx, expr->as.call.args[i]);
                        if (rt_args != NULL) {
                            rt_args[ri] = ra;
                        }
                        ri++;
                    }
                }
                if (!ok) {
                    return expr;
                }

                SymId spec_sym =
                    ctx->mono_cb(ctx->mono_user, ctx, fn, ct_args, ct_count,
                                 expr->span);
                if (spec_sym == SYM_INVALID) {
                    return expr;
                }
                expr->as.call.callee->as.ident = spec_sym;
                expr->as.call.args = rt_args;
                expr->as.call.arg_count = rt_count;
                return expr;
            }
        }

        /* Generic associated method call: `Type::method(comptime_args..., args...)` */
        if (expr->as.call.callee != NULL &&
            expr->as.call.callee->kind == AST_EXPR_PATH) {
            expr->as.call.callee = expand_expr(ctx, expr->as.call.callee);
            SymId target_sym = expr->as.call.callee->as.path.type_name;
            uint32_t target_tid = CT_TYID_ERROR;
            if (target_sym == ctx->sym_self_type) {
                if (ctx->cur_self_sym != SYM_INVALID) {
                    target_sym = ctx->cur_self_sym;
                }
                target_tid = ctx->cur_self_type_id;
            } else {
                target_tid = ct_find_named_type(ctx, target_sym);
            }
            const CtMethodTemplate *mt = ct_find_method_template(
                ctx, target_sym, expr->as.call.callee->as.path.member);
            if (mt != NULL) {
                SymId spec_sym = SYM_INVALID;
                if (ct_specialize_method_call(ctx, expr, mt, SIZE_MAX,
                                              &spec_sym)) {
                    expr->as.call.callee->as.path.member = spec_sym;
                }
                return expr;
            }
            SymId gspec = SYM_INVALID;
            if (ct_try_specialize_generic_impl_call(
                    ctx, expr, target_tid, expr->as.call.callee->as.path.member,
                    false, &gspec)) {
                if (gspec != SYM_INVALID) {
                    expr->as.call.callee->as.path.member = gspec;
                }
                return expr;
            }
            for (size_t i = 0; i < expr->as.call.arg_count; i++) {
                expr->as.call.args[i] = expand_expr(ctx, expr->as.call.args[i]);
            }
            return expr;
        }

        /* Generic instance method call: `obj.method(comptime_args..., args...)` */
        if (expr->as.call.callee != NULL &&
            expr->as.call.callee->kind == AST_EXPR_FIELD) {
            expr->as.call.callee->as.field.base =
                expand_expr(ctx, expr->as.call.callee->as.field.base);
            uint32_t btid =
                ct_infer_expr_type(ctx, expr->as.call.callee->as.field.base);
            const CtType *bt_exact = ct_get_type(ctx, btid);
            const CtType *bt = bt_exact;
            if (bt != NULL && bt->kind == CT_TY_REF) {
                bt = ct_get_type(ctx, bt->inner);
            }
            if (bt != NULL &&
                (bt->kind == CT_TY_STRUCT || bt->kind == CT_TY_ENUM)) {
                const CtMethodTemplate *mt = ct_find_method_template(
                    ctx, bt->name, expr->as.call.callee->as.field.field);
                size_t self_idx = 0;
                if (mt != NULL &&
                    ct_find_method_self_idx(ctx, mt->method, &self_idx)) {
                    SymId spec_sym = SYM_INVALID;
                    if (ct_specialize_method_call(ctx, expr, mt, self_idx,
                                                  &spec_sym)) {
                        expr->as.call.callee->as.field.field = spec_sym;
                    }
                    return expr;
                }
            }
            SymId mname = expr->as.call.callee->as.field.field;
            SymId gspec = SYM_INVALID;
            if (ct_try_specialize_generic_impl_call(ctx, expr, btid, mname,
                                                    true, &gspec) ||
                (bt_exact != NULL && bt_exact->kind == CT_TY_REF &&
                 ct_try_specialize_generic_impl_call(
                     ctx, expr, bt_exact->inner, mname, true, &gspec))) {
                if (gspec != SYM_INVALID) {
                    expr->as.call.callee->as.field.field = gspec;
                }
                return expr;
            }
            for (size_t i = 0; i < expr->as.call.arg_count; i++) {
                expr->as.call.args[i] = expand_expr(ctx, expr->as.call.args[i]);
            }
            return expr;
        }

        expr->as.call.callee = expand_expr(ctx, expr->as.call.callee);
        for (size_t i = 0; i < expr->as.call.arg_count; i++) {
            expr->as.call.args[i] = expand_expr(ctx, expr->as.call.args[i]);
        }
        return expr;
    }
    case AST_EXPR_FIELD:
        expr->as.field.base = expand_expr(ctx, expr->as.field.base);
        return expr;
    case AST_EXPR_STRUCT_LIT: {
        if (expr->as.struct_lit.type_call != NULL) {
            CtVal tv = ct_eval_expr(ctx, expr->as.struct_lit.type_call);
            if (tv.kind == CT_TYPE) {
                const CtType *ct = ct_get_type(ctx, tv.as.type_id);
                if (ct != NULL && ct->kind == CT_TY_STRUCT) {
                    expr->as.struct_lit.type_name = ct->name;
                    expr->as.struct_lit.type_call = NULL;
                } else {
                    diag_error(ctx->diags, "E0504",
                               expr->as.struct_lit.type_span,
                               "struct literal target must evaluate to a "
                               "struct type");
                }
            }
        } else {
            CtSlot *slot = ct_lookup(ctx, expr->as.struct_lit.type_name);
            if (slot != NULL && slot->initialized &&
                slot->val.kind == CT_TYPE) {
                const CtType *ct = ct_get_type(ctx, slot->val.as.type_id);
                if (ct != NULL && ct->kind == CT_TY_STRUCT) {
                    expr->as.struct_lit.type_name = ct->name;
                }
            }
        }
        for (size_t i = 0; i < expr->as.struct_lit.field_count; i++) {
            expr->as.struct_lit.fields[i].value =
                expand_expr(ctx, expr->as.struct_lit.fields[i].value);
        }
        return expr;
    }
    case AST_EXPR_MATCH: {
        expr->as.match_expr.scrutinee =
            expand_expr(ctx, expr->as.match_expr.scrutinee);
        uint32_t scrut_tid =
            ct_infer_expr_type(ctx, expr->as.match_expr.scrutinee);
        for (size_t i = 0; i < expr->as.match_expr.arm_count; i++) {
            AstMatchArm *arm = &expr->as.match_expr.arms[i];
            expand_pattern(ctx, arm->pat);
            ct_push_scope(ctx);
            shadow_pattern_bindings(ctx, arm->pat, scrut_tid);
            if (arm->block_body != NULL) {
                arm->block_body = expand_block(ctx, arm->block_body);
            } else if (arm->expr_body != NULL) {
                arm->expr_body = expand_expr(ctx, arm->expr_body);
            }
            ct_pop_scope(ctx);
        }
        return expr;
    }
    case AST_EXPR_TRY:
        expr->as.try_expr.operand = expand_expr(ctx, expr->as.try_expr.operand);
        return expr;
    case AST_EXPR_ARRAY_REPEAT: {
        expr->as.array_repeat.elem = expand_expr(ctx, expr->as.array_repeat.elem);
        CtVal lv = ct_eval_expr(ctx, expr->as.array_repeat.len_expr);
        if (lv.kind == CT_INT && lv.as.int_val >= 0) {
            AstExpr *lit =
                ct_promote_value(ctx, lv, expr->as.array_repeat.len_expr->span);
            if (lit != NULL) {
                expr->as.array_repeat.len_expr = lit;
            }
        } else if (lv.kind != CT_ERR) {
            diag_error(ctx->diags, "E0504",
                       expr->as.array_repeat.len_expr->span,
                       "array repeat length must evaluate to a non-negative "
                       "integer");
        }
        return expr;
    }
    case AST_EXPR_ARRAY_LIT:
        for (size_t i = 0; i < expr->as.array_lit.elem_count; i++) {
            expr->as.array_lit.elems[i] =
                expand_expr(ctx, expr->as.array_lit.elems[i]);
        }
        return expr;
    case AST_EXPR_INDEX:
        expr->as.index.base = expand_expr(ctx, expr->as.index.base);
        expr->as.index.index = expand_expr(ctx, expr->as.index.index);
        return expr;
    case AST_EXPR_SLICE:
        expr->as.slice.base = expand_expr(ctx, expr->as.slice.base);
        if (expr->as.slice.start != NULL) {
            expr->as.slice.start = expand_expr(ctx, expr->as.slice.start);
        }
        if (expr->as.slice.end != NULL) {
            expr->as.slice.end = expand_expr(ctx, expr->as.slice.end);
        }
        return expr;
    case AST_EXPR_CAST:
        expr->as.cast.expr = expand_expr(ctx, expr->as.cast.expr);
        expr->as.cast.target_type = expand_type(ctx, expr->as.cast.target_type);
        return expr;
    case AST_EXPR_UNSAFE_BLOCK:
        expr->as.unsafe_block = expand_block(ctx, expr->as.unsafe_block);
        return expr;
    default:
        return expr;
    }
}

static AstStmt *expand_stmt(CtCtx *ctx, AstStmt *stmt) {
    if (stmt == NULL) {
        return NULL;
    }
    switch (stmt->kind) {
    case AST_STMT_LET:
    case AST_STMT_VAR: {
        bool is_type_alias =
            (stmt->kind == AST_STMT_LET &&
             ((stmt->as.binding.type != NULL &&
               stmt->as.binding.type->kind == AST_TYPE_TYPE) ||
              expr_is_type_call(ctx, stmt->as.binding.init) ||
              (stmt->as.binding.init != NULL &&
               (stmt->as.binding.init->kind == AST_EXPR_ANON_STRUCT ||
                stmt->as.binding.init->kind == AST_EXPR_TYPE_LIT))));
        if (is_type_alias) {
            CtVal tv = ct_eval_expr(ctx, stmt->as.binding.init);
            if (tv.kind == CT_TYPE) {
                (void)ct_define(ctx, stmt->as.binding.name, false, true, tv);
            }
            return NULL; /* Compile-time type alias elided from runtime AST */
        }
        if (stmt->as.binding.type != NULL) {
            stmt->as.binding.type = expand_type(ctx, stmt->as.binding.type);
        }
        stmt->as.binding.init = expand_expr(ctx, stmt->as.binding.init);
        /* Shadow any outer comptime binding with this runtime local */
        uint32_t rt_tid =
            stmt->as.binding.type != NULL
                ? ct_resolve_type_for_infer(ctx, stmt->as.binding.type)
                : ct_infer_expr_type(ctx, stmt->as.binding.init);
        (void)ct_define_runtime(ctx, stmt->as.binding.name, rt_tid);
        return stmt;
    }
    case AST_STMT_ASSIGN:
        stmt->as.assign.target = expand_expr(ctx, stmt->as.assign.target);
        stmt->as.assign.value = expand_expr(ctx, stmt->as.assign.value);
        return stmt;
    case AST_STMT_IF:
        if (stmt->as.if_stmt.is_comptime) {
            CtVal cond = ct_eval_expr(ctx, stmt->as.if_stmt.cond);
            if (cond.kind == CT_ERR) {
                return NULL;
            }
            if (cond.kind != CT_BOOL) {
                diag_error(ctx->diags, "E0504", stmt->as.if_stmt.cond->span,
                           "comptime if condition must evaluate to bool");
                return NULL;
            }
            if (cond.as.bool_val) {
                AstBlock *taken = expand_block(ctx, stmt->as.if_stmt.then_block);
                AstStmt *blk_stmt = ARENA_NEW(ctx->arena, AstStmt);
                if (blk_stmt == NULL) {
                    return NULL;
                }
                blk_stmt->kind = AST_STMT_BLOCK;
                blk_stmt->span = taken != NULL ? taken->span : stmt->span;
                blk_stmt->as.block = taken;
                return blk_stmt;
            }
            if (stmt->as.if_stmt.else_if != NULL) {
                return expand_stmt(ctx, stmt->as.if_stmt.else_if);
            }
            if (stmt->as.if_stmt.else_block != NULL) {
                AstBlock *taken = expand_block(ctx, stmt->as.if_stmt.else_block);
                AstStmt *blk_stmt = ARENA_NEW(ctx->arena, AstStmt);
                if (blk_stmt == NULL) {
                    return NULL;
                }
                blk_stmt->kind = AST_STMT_BLOCK;
                blk_stmt->span = taken != NULL ? taken->span : stmt->span;
                blk_stmt->as.block = taken;
                return blk_stmt;
            }
            return NULL;
        }
        stmt->as.if_stmt.cond = expand_expr(ctx, stmt->as.if_stmt.cond);
        stmt->as.if_stmt.then_block =
            expand_block(ctx, stmt->as.if_stmt.then_block);
        if (stmt->as.if_stmt.else_if != NULL) {
            stmt->as.if_stmt.else_if =
                expand_stmt(ctx, stmt->as.if_stmt.else_if);
        }
        if (stmt->as.if_stmt.else_block != NULL) {
            stmt->as.if_stmt.else_block =
                expand_block(ctx, stmt->as.if_stmt.else_block);
        }
        return stmt;
    case AST_STMT_IF_LET: {
        expand_pattern(ctx, stmt->as.if_let_stmt.pat);
        stmt->as.if_let_stmt.expr = expand_expr(ctx, stmt->as.if_let_stmt.expr);
        uint32_t scrut_tid =
            ct_infer_expr_type(ctx, stmt->as.if_let_stmt.expr);
        ct_push_scope(ctx);
        shadow_pattern_bindings(ctx, stmt->as.if_let_stmt.pat, scrut_tid);
        stmt->as.if_let_stmt.then_block =
            expand_block(ctx, stmt->as.if_let_stmt.then_block);
        ct_pop_scope(ctx);
        if (stmt->as.if_let_stmt.else_if != NULL) {
            stmt->as.if_let_stmt.else_if =
                expand_stmt(ctx, stmt->as.if_let_stmt.else_if);
        }
        if (stmt->as.if_let_stmt.else_block != NULL) {
            stmt->as.if_let_stmt.else_block =
                expand_block(ctx, stmt->as.if_let_stmt.else_block);
        }
        return stmt;
    }
    case AST_STMT_WHILE:
        stmt->as.while_stmt.cond = expand_expr(ctx, stmt->as.while_stmt.cond);
        stmt->as.while_stmt.body = expand_block(ctx, stmt->as.while_stmt.body);
        return stmt;
    case AST_STMT_FOR: {
        stmt->as.for_stmt.start_expr =
            expand_expr(ctx, stmt->as.for_stmt.start_expr);
        if (stmt->as.for_stmt.end_expr != NULL) {
            stmt->as.for_stmt.end_expr =
                expand_expr(ctx, stmt->as.for_stmt.end_expr);
        }
        uint32_t var_tid = CT_TYID_ERROR;
        if (stmt->as.for_stmt.is_range) {
            var_tid = ct_infer_expr_type(ctx, stmt->as.for_stmt.start_expr);
        } else {
            uint32_t itid =
                ct_infer_expr_type(ctx, stmt->as.for_stmt.start_expr);
            const CtType *it = ct_get_type(ctx, itid);
            if (it != NULL && it->kind == CT_TY_REF) {
                it = ct_get_type(ctx, it->inner);
            }
            if (it != NULL &&
                (it->kind == CT_TY_SLICE || it->kind == CT_TY_ARRAY)) {
                var_tid = it->inner;
            }
        }
        ct_push_scope(ctx);
        (void)ct_define_runtime(ctx, stmt->as.for_stmt.var_name, var_tid);
        stmt->as.for_stmt.body = expand_block(ctx, stmt->as.for_stmt.body);
        ct_pop_scope(ctx);
        return stmt;
    }
    case AST_STMT_BREAK:
    case AST_STMT_CONTINUE:
        return stmt;
    case AST_STMT_RETURN:
        stmt->as.ret_stmt.value = expand_expr(ctx, stmt->as.ret_stmt.value);
        return stmt;
    case AST_STMT_EXPR:
        stmt->as.expr_stmt.expr = expand_expr(ctx, stmt->as.expr_stmt.expr);
        return stmt;
    case AST_STMT_BLOCK:
        stmt->as.block = expand_block(ctx, stmt->as.block);
        return stmt;
    case AST_STMT_COMPTIME_ASSERT:
        (void)ct_eval_stmt(ctx, stmt);
        return NULL;
    }
    return stmt;
}

static AstBlock *expand_block(CtCtx *ctx, AstBlock *block) {
    if (block == NULL) {
        return NULL;
    }
    ct_push_scope(ctx);
    size_t write_idx = 0;
    for (size_t i = 0; i < block->stmt_count; i++) {
        AstStmt *expanded = expand_stmt(ctx, block->stmts[i]);
        if (expanded != NULL) {
            block->stmts[write_idx++] = expanded;
        }
    }
    block->stmt_count = write_idx;
    if (block->tail_expr != NULL) {
        block->tail_expr = expand_expr(ctx, block->tail_expr);
    }
    ct_pop_scope(ctx);
    return block;
}

void ct_ctx_expand_specialized_fn(CtCtx *ctx, AstItem *spec_fn,
                                  const AstItem *fn_template,
                                  const CtVal *comptime_args,
                                  size_t comptime_arg_count) {
    if (ctx == NULL || spec_fn == NULL || fn_template == NULL) {
        return;
    }
    CtScope *saved_scope = ctx->scope;
    SymId saved_self_sym = ctx->cur_self_sym;
    uint32_t saved_self_tid = ctx->cur_self_type_id;
    uint32_t saved_mod_id = ctx->cur_mod_id;
    ctx->scope = NULL;
    ctx->cur_self_sym = SYM_INVALID;
    ctx->cur_self_type_id = CT_TYID_ERROR;
    ctx->cur_mod_id = fn_template->owner_mod_id;
    ct_push_scope(ctx);

    size_t ci = 0;
    for (size_t i = 0; i < fn_template->param_count; i++) {
        if (fn_template->params[i].is_comptime && ci < comptime_arg_count) {
            (void)ct_define(ctx, fn_template->params[i].name, false, true,
                            comptime_args[ci]);
            ci++;
        }
    }

    for (size_t p = 0; p < spec_fn->param_count; p++) {
        spec_fn->params[p].type = expand_type(ctx, spec_fn->params[p].type);
    }
    spec_fn->ret_type = expand_type(ctx, spec_fn->ret_type);

    ct_add_gen_item(ctx, spec_fn);

    for (size_t p = 0; p < spec_fn->param_count; p++) {
        uint32_t ptid = ct_resolve_type_for_infer(ctx, spec_fn->params[p].type);
        (void)ct_define_runtime(ctx, spec_fn->params[p].name, ptid);
    }

    spec_fn->body = expand_block(ctx, spec_fn->body);

    ct_pop_scope(ctx);
    ctx->scope = saved_scope;
    ctx->cur_self_sym = saved_self_sym;
    ctx->cur_self_type_id = saved_self_tid;
    ctx->cur_mod_id = saved_mod_id;
}

void ct_ctx_expand_specialized_method(CtCtx *ctx, SymId target_struct,
                                      const AstItem *impl_item,
                                      AstItem *spec_method,
                                      const AstItem *method_template,
                                      const CtVal *comptime_args,
                                      size_t comptime_arg_count) {
    if (ctx == NULL || spec_method == NULL || method_template == NULL) {
        return;
    }
    CtScope *saved_scope = ctx->scope;
    SymId saved_self_sym = ctx->cur_self_sym;
    uint32_t saved_self_tid = ctx->cur_self_type_id;
    uint32_t saved_mod_id = ctx->cur_mod_id;

    uint32_t stid = ct_find_named_type(ctx, target_struct);
    ctx->scope = NULL;
    ctx->cur_self_sym = target_struct;
    ctx->cur_self_type_id = stid;
    ctx->cur_mod_id =
        method_template->owner_mod_id != 0
            ? method_template->owner_mod_id
            : (impl_item != NULL ? impl_item->owner_mod_id : 0);

    ct_push_scope(ctx);

    /* Restore captured outer comptime bindings for methods inside anon structs */
    for (size_t i = 0; i < ctx->method_template_count; i++) {
        if (ctx->method_templates[i].target_struct == target_struct &&
            ctx->method_templates[i].method == method_template) {
            const CtMethodTemplate *mt = &ctx->method_templates[i];
            for (size_t c = 0; c < mt->capture_count; c++) {
                (void)ct_define(ctx, mt->captures[c].name, false, true,
                                mt->captures[c].val);
            }
            break;
        }
    }

    size_t ci = 0;
    for (size_t i = 0; i < method_template->param_count; i++) {
        if (method_template->params[i].is_comptime && ci < comptime_arg_count) {
            (void)ct_define(ctx, method_template->params[i].name, false, true,
                            comptime_args[ci]);
            ci++;
        }
    }

    for (size_t p = 0; p < spec_method->param_count; p++) {
        spec_method->params[p].type =
            expand_type(ctx, spec_method->params[p].type);
    }
    spec_method->ret_type = expand_type(ctx, spec_method->ret_type);

    AstItem *spec_impl = ARENA_NEW(ctx->arena, AstItem);
    if (spec_impl != NULL) {
        spec_impl->kind = AST_ITEM_IMPL;
        spec_impl->owner_mod_id = ctx->cur_mod_id;
        spec_impl->span = spec_method->span;
        spec_impl->name = target_struct;
        spec_impl->name_span =
            impl_item != NULL ? impl_item->name_span : spec_method->span;
        spec_impl->trait_name = SYM_INVALID;
        if (impl_item != NULL && impl_item->lifetime_param_count > 0) {
            size_t n = impl_item->lifetime_param_count;
            spec_impl->lifetime_params = ARENA_NEW_ARRAY(ctx->arena, SymId, n);
            spec_impl->lifetime_param_spans =
                ARENA_NEW_ARRAY(ctx->arena, Span, n);
            spec_impl->lifetime_param_count = n;
            memcpy(spec_impl->lifetime_params, impl_item->lifetime_params,
                   n * sizeof(SymId));
            memcpy(spec_impl->lifetime_param_spans,
                   impl_item->lifetime_param_spans, n * sizeof(Span));
        }
        if (impl_item != NULL && impl_item->target_lifetime_arg_count > 0) {
            size_t n = impl_item->target_lifetime_arg_count;
            spec_impl->target_lifetime_args =
                ARENA_NEW_ARRAY(ctx->arena, SymId, n);
            spec_impl->target_lifetime_arg_spans =
                ARENA_NEW_ARRAY(ctx->arena, Span, n);
            spec_impl->target_lifetime_arg_count = n;
            memcpy(spec_impl->target_lifetime_args,
                   impl_item->target_lifetime_args, n * sizeof(SymId));
            memcpy(spec_impl->target_lifetime_arg_spans,
                   impl_item->target_lifetime_arg_spans, n * sizeof(Span));
        }
        spec_impl->methods = ARENA_NEW_ARRAY(ctx->arena, AstItem *, 1);
        if (spec_impl->methods != NULL) {
            spec_impl->methods[0] = spec_method;
            spec_impl->method_count = 1;
        }
        ct_add_gen_item(ctx, spec_impl);
    }

    for (size_t p = 0; p < spec_method->param_count; p++) {
        uint32_t ptid =
            ct_resolve_type_for_infer(ctx, spec_method->params[p].type);
        (void)ct_define_runtime(ctx, spec_method->params[p].name, ptid);
    }

    spec_method->body = expand_block(ctx, spec_method->body);

    ct_pop_scope(ctx);
    ctx->scope = saved_scope;
    ctx->cur_self_sym = saved_self_sym;
    ctx->cur_self_type_id = saved_self_tid;
    ctx->cur_mod_id = saved_mod_id;
}

static bool fn_is_comptime_template(const AstItem *item) {
    if (item == NULL || item->kind != AST_ITEM_FN) {
        return false;
    }
    if (item->ret_type != NULL && item->ret_type->kind == AST_TYPE_TYPE) {
        return true;
    }
    for (size_t i = 0; i < item->param_count; i++) {
        if (item->params[i].is_comptime) {
            return true;
        }
    }
    return false;
}

static AstExpr *ct_promote_for_declared_type(CtCtx *ctx, CtVal val,
                                             const AstType *decl_ty,
                                             Span span) {
    if (val.kind == CT_INT && decl_ty != NULL &&
        decl_ty->kind == AST_TYPE_NAMED) {
        SymId tn = decl_ty->as.named.name;
        if (tn == ctx->sym_u8 || tn == ctx->sym_u16 || tn == ctx->sym_u32 ||
            tn == ctx->sym_u64 || tn == ctx->sym_usize) {
            uint64_t uval = (uint64_t)val.as.int_val;
            if (tn == ctx->sym_u8) {
                uval &= 0xFFULL;
            } else if (tn == ctx->sym_u16) {
                uval &= 0xFFFFULL;
            } else if (tn == ctx->sym_u32) {
                uval &= 0xFFFFFFFFULL;
            }
            AstExpr *e = ARENA_NEW(ctx->arena, AstExpr);
            if (e == NULL) {
                return NULL;
            }
            e->kind = AST_EXPR_INT_LIT;
            e->span = span;
            e->as.int_val = uval;
            return e;
        }
    }
    return ct_promote_value(ctx, val, span);
}

static AstExpr *ct_expand_static_init(CtCtx *ctx, AstExpr *expr,
                                      const AstType *decl_ty) {
    if (expr == NULL) {
        return NULL;
    }
    switch (expr->kind) {
    case AST_EXPR_IDENT:
        if (expr->as.ident == ctx->sym_none ||
            ct_find_fn_any(ctx, expr->as.ident) != NULL) {
            return expr;
        }
        break;
    case AST_EXPR_PATH:
        return expr;
    case AST_EXPR_ARRAY_REPEAT: {
        const AstType *elem_ty =
            (decl_ty != NULL && decl_ty->kind == AST_TYPE_ARRAY)
                ? decl_ty->as.array.elem
                : NULL;
        expr->as.array_repeat.elem =
            ct_expand_static_init(ctx, expr->as.array_repeat.elem, elem_ty);
        if (expr->as.array_repeat.len_expr != NULL) {
            CtVal lv = ct_eval_expr(ctx, expr->as.array_repeat.len_expr);
            if (lv.kind != CT_ERR) {
                AstExpr *lp =
                    ct_promote_value(ctx, lv,
                                     expr->as.array_repeat.len_expr->span);
                if (lp != NULL) {
                    expr->as.array_repeat.len_expr = lp;
                }
            }
        }
        return expr;
    }
    case AST_EXPR_ARRAY_LIT: {
        const AstType *elem_ty =
            (decl_ty != NULL && decl_ty->kind == AST_TYPE_ARRAY)
                ? decl_ty->as.array.elem
                : NULL;
        for (size_t i = 0; i < expr->as.array_lit.elem_count; i++) {
            expr->as.array_lit.elems[i] = ct_expand_static_init(
                ctx, expr->as.array_lit.elems[i], elem_ty);
        }
        return expr;
    }
    case AST_EXPR_STRUCT_LIT: {
        if (expr->as.struct_lit.type_call != NULL) {
            CtVal tv = ct_eval_expr(ctx, expr->as.struct_lit.type_call);
            if (tv.kind == CT_TYPE) {
                const CtType *ct = ct_get_type(ctx, tv.as.type_id);
                if (ct != NULL && ct->kind == CT_TY_STRUCT) {
                    expr->as.struct_lit.type_name = ct->name;
                    expr->as.struct_lit.type_call = NULL;
                } else {
                    diag_error(ctx->diags, "E0504",
                               expr->as.struct_lit.type_span,
                               "struct literal target must evaluate to a "
                               "struct type");
                }
            }
        } else {
            CtSlot *slot = ct_lookup(ctx, expr->as.struct_lit.type_name);
            if (slot != NULL && slot->initialized &&
                slot->val.kind == CT_TYPE) {
                const CtType *ct = ct_get_type(ctx, slot->val.as.type_id);
                if (ct != NULL && ct->kind == CT_TY_STRUCT) {
                    expr->as.struct_lit.type_name = ct->name;
                }
            }
        }
        for (size_t i = 0; i < expr->as.struct_lit.field_count; i++) {
            expr->as.struct_lit.fields[i].value = ct_expand_static_init(
                ctx, expr->as.struct_lit.fields[i].value, NULL);
        }
        return expr;
    }
    case AST_EXPR_CAST: {
        expr->as.cast.target_type = expand_type(ctx, expr->as.cast.target_type);
        if (expr->as.cast.target_type != NULL &&
            expr->as.cast.target_type->kind == AST_TYPE_PTR) {
            AstExpr *inner = expr->as.cast.expr;
            if (inner != NULL && inner->kind == AST_EXPR_CAST) {
                inner->as.cast.target_type =
                    expand_type(ctx, inner->as.cast.target_type);
                inner->as.cast.expr =
                    ct_expand_static_init(ctx, inner->as.cast.expr, NULL);
            } else {
                expr->as.cast.expr = ct_expand_static_init(ctx, inner, NULL);
            }
            return expr;
        }
        break;
    }
    case AST_EXPR_CALL: {
        const AstExpr *callee = expr->as.call.callee;
        if (callee != NULL &&
            ((callee->kind == AST_EXPR_IDENT &&
              (callee->as.ident == ctx->sym_some ||
               callee->as.ident == ctx->sym_ok ||
               callee->as.ident == ctx->sym_err)) ||
             callee->kind == AST_EXPR_PATH)) {
            for (size_t i = 0; i < expr->as.call.arg_count; i++) {
                expr->as.call.args[i] =
                    ct_expand_static_init(ctx, expr->as.call.args[i], NULL);
            }
            return expr;
        }
        break;
    }
    default:
        break;
    }

    CtVal v = ct_eval_expr(ctx, expr);
    if (v.kind != CT_ERR) {
        AstExpr *promoted =
            ct_promote_for_declared_type(ctx, v, decl_ty, expr->span);
        if (promoted != NULL) {
            return promoted;
        }
    }
    return expr;
}

AstModule *comptime_eval_module_full(AstModule *ast, Arena *arena,
                                     Interner *interner, DiagBag *diags,
                                     const ComptimeConfig *config,
                                     ComptimeSpecializeFn mono_cb,
                                     ComptimeSpecializeMethodFn mono_method_cb,
                                     void *mono_user) {
    if (ast == NULL || arena == NULL || interner == NULL || diags == NULL) {
        return NULL;
    }

    CtCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.arena = arena;
    ctx.interner = interner;
    ctx.diags = diags;
    ctx.mod = ast;
    ctx.config = config;
    ctx.mono_cb = mono_cb;
    ctx.mono_method_cb = mono_method_cb;
    ctx.mono_user = mono_user;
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
    ctx.sym_config = interner_intern_cstr(interner, "config");
    ctx.sym_feature = interner_intern_cstr(interner, "feature");
    ctx.sym_target_os = interner_intern_cstr(interner, "target_os");
    ctx.sym_target_arch = interner_intern_cstr(interner, "target_arch");
    ctx.sym_target_ptr_width =
        interner_intern_cstr(interner, "target_ptr_width");
    ctx.sym_drop = interner_intern_cstr(interner, "drop");
    ctx.sym_self = interner_intern_cstr(interner, "self");
    ctx.sym_self_type = interner_intern_cstr(interner, "Self");
    ctx.sym_some = interner_intern_cstr(interner, "Some");
    ctx.sym_none = interner_intern_cstr(interner, "None");
    ctx.sym_ok = interner_intern_cstr(interner, "Ok");
    ctx.sym_err = interner_intern_cstr(interner, "Err");
    ctx.sym_take = interner_intern_cstr(interner, "take");

    ct_init_builtin_types(&ctx);

    /* Pre-pass: register parameterized `impl(comptime ...)` templates before
     * Pass 0 so trait-bound checks in type aliases (e.g.
     * `type OptPair = Pair(Option<i32>);`) can resolve conditional impls. */
    for (size_t i = 0; i < ast->item_count; i++) {
        AstItem *item = ast->items[i];
        if (impl_is_comptime_template(item)) {
            ct_register_impl_template(&ctx, item);
        }
    }

    /* Pass 0: expand type-alias RHS types (e.g. `type IntPair = Pair(i32);`) */
    for (size_t i = 0; i < ast->item_count; i++) {
        AstItem *item = ast->items[i];
        if (item->kind == AST_ITEM_TYPE_ALIAS) {
            item->ret_type = expand_type(&ctx, item->ret_type);
        }
    }

    /* Pass 1a: evaluate top-level `const` declarations via comptime so they
     * are available in array lengths, comptime asserts, statics, and items. */
    for (size_t i = 0; i < ast->item_count; i++) {
        AstItem *item = ast->items[i];
        if (item->kind == AST_ITEM_CONST) {
            item->ret_type = expand_type(&ctx, item->ret_type);
            if (item->init_expr != NULL &&
                (item->init_expr->kind == AST_EXPR_ARRAY_LIT ||
                 item->init_expr->kind == AST_EXPR_ARRAY_REPEAT ||
                 item->init_expr->kind == AST_EXPR_STRUCT_LIT)) {
                item->init_expr = ct_expand_static_init(&ctx, item->init_expr,
                                                        item->ret_type);
            } else {
                CtVal v = ct_eval_expr(&ctx, item->init_expr);
                if (v.kind != CT_ERR) {
                    ct_register_const(&ctx, item->name, v);
                    AstExpr *promoted = ct_promote_for_declared_type(
                        &ctx, v, item->ret_type, item->init_expr->span);
                    if (promoted != NULL) {
                        item->init_expr = promoted;
                    }
                }
            }
        }
    }
    /* Pass 1b: evaluate top-level `static` / `static mut` initializers. */
    for (size_t i = 0; i < ast->item_count; i++) {
        AstItem *item = ast->items[i];
        if (item->kind == AST_ITEM_STATIC) {
            item->ret_type = expand_type(&ctx, item->ret_type);
            item->init_expr = ct_expand_static_init(&ctx, item->init_expr,
                                                    item->ret_type);
        }
    }
    /* Pass 1c: resolve `impl [Trait for] TypeCall(...)` targets and register
     * generic impl templates and generic impl method templates before
     * expanding runtime function bodies. */
    for (size_t i = 0; i < ast->item_count; i++) {
        AstItem *item = ast->items[i];
        if (item->kind != AST_ITEM_IMPL) {
            continue;
        }
        if (impl_is_comptime_template(item)) {
            continue; /* registered in pre-pass */
        }
        if (item->target_type != NULL) {
            AstType *expanded = expand_type(&ctx, item->target_type);
            if (expanded != NULL && expanded->kind == AST_TYPE_NAMED &&
                expanded->as.named.type_arg_count == 0) {
                item->name = expanded->as.named.name;
                if (item->target_lifetime_arg_count == 0 &&
                    expanded->as.named.lifetime_arg_count > 0) {
                    item->target_lifetime_args =
                        expanded->as.named.lifetime_args;
                    item->target_lifetime_arg_spans =
                        expanded->as.named.lifetime_arg_spans;
                    item->target_lifetime_arg_count =
                        expanded->as.named.lifetime_arg_count;
                }
                item->target_type = NULL;
            } else if (expanded != NULL) {
                item->target_type = expanded;
            }
        }
        for (size_t m = 0; m < item->method_count; m++) {
            AstItem *meth = item->methods[m];
            if (fn_is_generic_runtime(meth)) {
                ct_register_method_template(&ctx, item->name, item, meth,
                                            false);
            }
        }
    }

    for (size_t i = 0; i < ast->item_count; i++) {
        AstItem *item = ast->items[i];
        if (item->kind == AST_ITEM_STRUCT ||
            item->kind == AST_ITEM_EXTERN_STRUCT) {
            for (size_t f = 0; f < item->field_count; f++) {
                item->fields[f].type = expand_type(&ctx, item->fields[f].type);
            }
        } else if (item->kind == AST_ITEM_ENUM) {
            for (size_t v = 0; v < item->variant_count; v++) {
                for (size_t p = 0; p < item->variants[v].payload_count; p++) {
                    item->variants[v].payload_types[p] =
                        expand_type(&ctx, item->variants[v].payload_types[p]);
                }
            }
        } else if (item->kind == AST_ITEM_FN && !fn_is_comptime_template(item)) {
            for (size_t p = 0; p < item->param_count; p++) {
                item->params[p].type = expand_type(&ctx, item->params[p].type);
            }
            item->ret_type = expand_type(&ctx, item->ret_type);
            ct_push_scope(&ctx);
            for (size_t p = 0; p < item->param_count; p++) {
                uint32_t ptid =
                    ct_resolve_type_for_infer(&ctx, item->params[p].type);
                (void)ct_define_runtime(&ctx, item->params[p].name, ptid);
            }
            item->body = expand_block(&ctx, item->body);
            ct_pop_scope(&ctx);
        } else if (item->kind == AST_ITEM_EXTERN_FN) {
            for (size_t p = 0; p < item->param_count; p++) {
                item->params[p].type = expand_type(&ctx, item->params[p].type);
            }
            item->ret_type = expand_type(&ctx, item->ret_type);
        } else if (item->kind == AST_ITEM_IMPL &&
                   !impl_is_comptime_template(item)) {
            SymId saved_self_sym = ctx.cur_self_sym;
            uint32_t saved_self_tid = ctx.cur_self_type_id;
            ctx.cur_self_sym = item->name;
            ctx.cur_self_type_id =
                item->target_type != NULL
                    ? ct_resolve_ast_type(&ctx, item->target_type)
                    : ct_find_named_type(&ctx, item->name);
            for (size_t m = 0; m < item->method_count; m++) {
                AstItem *meth = item->methods[m];
                if (!fn_is_comptime_template(meth)) {
                    for (size_t p = 0; p < meth->param_count; p++) {
                        meth->params[p].type =
                            expand_type(&ctx, meth->params[p].type);
                    }
                    meth->ret_type = expand_type(&ctx, meth->ret_type);
                }
            }
            for (size_t m = 0; m < item->method_count; m++) {
                AstItem *meth = item->methods[m];
                if (!fn_is_comptime_template(meth)) {
                    ct_push_scope(&ctx);
                    for (size_t p = 0; p < meth->param_count; p++) {
                        uint32_t ptid = ct_resolve_type_for_infer(
                            &ctx, meth->params[p].type);
                        (void)ct_define_runtime(&ctx, meth->params[p].name,
                                                ptid);
                    }
                    meth->body = expand_block(&ctx, meth->body);
                    ct_pop_scope(&ctx);
                }
            }
            ctx.cur_self_sym = saved_self_sym;
            ctx.cur_self_type_id = saved_self_tid;

            /* Strip unspecialized comptime template methods from impl block */
            size_t w = 0;
            for (size_t m = 0; m < item->method_count; m++) {
                if (!fn_is_comptime_template(item->methods[m])) {
                    item->methods[w++] = item->methods[m];
                }
            }
            item->method_count = w;
        }
    }

    /* Strategy A eager trait impl pass: instantiate every matching generic
     * trait impl template for all concrete types observed during expansion
     * (fixed-point loop so nested types and generated method bodies propagate). */
    if (ctx.impl_template_count > 0) {
        for (uint32_t round = 0; round < 64; round++) {
            size_t prev_types = ctx.type_count;
            size_t prev_gen = ctx.gen_item_count;
            for (uint32_t tid = 1; tid < ctx.type_count; tid++) {
                for (size_t i = 0; i < ctx.impl_template_count; i++) {
                    const AstItem *tmpl = ctx.impl_templates[i];
                    if (tmpl->trait_name == SYM_INVALID) {
                        continue;
                    }
                    if (ct_has_concrete_trait_impl(&ctx, tid,
                                                   tmpl->trait_name)) {
                        continue;
                    }
                    CtVal *bound = ARENA_NEW_ARRAY(ctx.arena, CtVal,
                                                   tmpl->param_count);
                    if (bound == NULL) {
                        continue;
                    }
                    if (ct_unify_impl_target(&ctx, tmpl, tid, bound)) {
                        ct_instantiate_trait_impl(&ctx, tmpl, tid, bound);
                    }
                }
            }
            if (ctx.type_count == prev_types &&
                ctx.gen_item_count == prev_gen) {
                break;
            }
        }
    }

    /* Assemble concrete output module: non-template items + generated items */
    size_t kept = 0;
    for (size_t i = 0; i < ast->item_count; i++) {
        if (!fn_is_comptime_template(ast->items[i]) &&
            !impl_is_comptime_template(ast->items[i])) {
            kept++;
        }
    }
    size_t total = kept + ctx.gen_item_count;
    AstModule *out = ARENA_NEW(arena, AstModule);
    if (out == NULL) {
        return NULL;
    }
    out->file_id = ast->file_id;
    out->item_count = total;
    if (total > 0) {
        out->items = ARENA_NEW_ARRAY(arena, AstItem *, total);
        if (out->items == NULL) {
            return NULL;
        }
        size_t idx = 0;
        for (size_t i = 0; i < ctx.gen_item_count; i++) {
            out->items[idx++] = ctx.gen_items[i];
        }
        for (size_t i = 0; i < ast->item_count; i++) {
            if (!fn_is_comptime_template(ast->items[i]) &&
                !impl_is_comptime_template(ast->items[i])) {
                out->items[idx++] = ast->items[i];
            }
        }
    }
    return out;
}

AstModule *comptime_eval_module_ex(AstModule *ast, Arena *arena,
                                   Interner *interner, DiagBag *diags,
                                   const ComptimeConfig *config,
                                   ComptimeSpecializeFn mono_cb,
                                   void *mono_user) {
    return comptime_eval_module_full(ast, arena, interner, diags, config,
                                     mono_cb, NULL, mono_user);
}

AstModule *comptime_eval_module_with_mono(AstModule *ast, Arena *arena,
                                          Interner *interner, DiagBag *diags,
                                          ComptimeSpecializeFn mono_cb,
                                          void *mono_user) {
    return comptime_eval_module_ex(ast, arena, interner, diags, NULL, mono_cb,
                                   mono_user);
}

AstModule *comptime_eval_module(AstModule *ast, Arena *arena,
                                Interner *interner, DiagBag *diags) {
    return comptime_eval_module_with_mono(ast, arena, interner, diags, NULL,
                                          NULL);
}
