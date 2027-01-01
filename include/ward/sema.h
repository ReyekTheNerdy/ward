#ifndef WARD_SEMA_H
#define WARD_SEMA_H

#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/diag.h"
#include "ward/intern.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t TypeId;

#define TYPE_ERROR ((TypeId)0)
#define TYPE_UNIT ((TypeId)1)
#define TYPE_BOOL ((TypeId)2)
#define TYPE_I32 ((TypeId)3)
#define TYPE_U8 ((TypeId)4)
#define TYPE_PTR_CONST_U8 ((TypeId)5)
#define TYPE_PTR_MUT_U8 ((TypeId)6)
#define TYPE_USIZE ((TypeId)7)
#define TYPE_ISIZE ((TypeId)8)
#define TYPE_U32 ((TypeId)9)
#define TYPE_U64 ((TypeId)10)
#define TYPE_I64 ((TypeId)11)
#define TYPE_STR_SLICE ((TypeId)12)
#define TYPE_STR_REF ((TypeId)13)
#define TYPE_I8 ((TypeId)14)
#define TYPE_I16 ((TypeId)15)
#define TYPE_U16 ((TypeId)16)
#define TYPE_F32 ((TypeId)17)
#define TYPE_F64 ((TypeId)18)
#define TYPE_SELF_PLACEHOLDER ((TypeId)19)

typedef enum TypeKind {
    TY_ERROR = 0,
    TY_UNIT,
    TY_BOOL,
    TY_I8,
    TY_I16,
    TY_I32,
    TY_I64,
    TY_ISIZE,
    TY_U8,
    TY_U16,
    TY_U32,
    TY_U64,
    TY_USIZE,
    TY_F32,
    TY_F64,
    TY_PTR,
    TY_REF,
    TY_STRUCT,
    TY_ENUM,
    TY_OPTION,
    TY_RESULT,
    TY_ARRAY,
    TY_SLICE,
    TY_DYN,
    TY_FN_PTR,
    TY_SELF_PARAM
} TypeKind;

typedef struct Type {
    TypeKind kind;
    bool ptr_is_mut;
    TypeId ptr_pointee;
    bool ref_is_mut;
    TypeId ref_inner;
    uint32_t def_id; /* struct_id for TY_STRUCT, enum_id for TY_ENUM */
    TypeId opt_inner;
    TypeId res_ok;
    TypeId res_err;
    TypeId array_elem;
    uint64_t array_len;
    TypeId slice_elem;
    bool fn_is_unsafe;
    TypeId *fn_params;
    size_t fn_param_count;
    TypeId fn_ret;
} Type;

typedef struct SemaField {
    SymId name;
    TypeId type;
    uint32_t index;
    bool is_pub;
} SemaField;

typedef struct SemaStruct {
    uint32_t id;
    TypeId type_id;
    const AstItem *ast;
    SymId name;
    bool is_extern_c;
    bool has_drop;
    uint32_t drop_fn_id;
    uint32_t owner_mod_id;
    SymId *lifetime_params;
    size_t lifetime_param_count;
    SemaField *fields;
    size_t field_count;
} SemaStruct;

typedef struct SemaVariant {
    SymId name;
    uint32_t tag;
    TypeId *payload_types;
    size_t payload_count;
} SemaVariant;

typedef struct SemaEnum {
    uint32_t id;
    TypeId type_id;
    const AstItem *ast;
    SymId name;
    bool has_drop;
    uint32_t drop_fn_id;
    SemaVariant *variants;
    size_t variant_count;
} SemaEnum;

typedef struct SemaTraitMethod {
    SymId name;
    const AstItem *ast;
    size_t param_count;
    bool has_self_ref;
    bool self_is_mut;
    bool is_object_safe;
    TypeId *param_types; /* param 0 is TYPE_ERROR (receiver), params 1..N-1 resolved */
    TypeId ret_type;
} SemaTraitMethod;

typedef struct SemaTrait {
    uint32_t id;
    const AstItem *ast;
    SymId name;
    bool is_object_safe;
    SemaTraitMethod *methods;
    size_t method_count;
} SemaTrait;

typedef struct SemaTraitImpl {
    uint32_t trait_id;
    TypeId target_type;
    uint32_t *method_fn_ids; /* parallel to SemaTrait.methods */
    size_t method_count;
} SemaTraitImpl;

typedef struct SemaConst {
    uint32_t id;
    const AstItem *ast;
    SymId name;
    TypeId type;
    bool is_static;
    bool is_mut;
} SemaConst;

typedef struct SemaFn {
    uint32_t id;
    const AstItem *ast;
    SymId name;
    SymId method_name; /* Unmangled method name for impl methods */
    bool is_extern;
    bool is_unsafe;
    bool is_pub;
    bool is_trait_method;
    uint32_t owner_mod_id;
    TypeId self_type; /* non-zero for impl methods */
    SymId *lifetime_params;
    size_t lifetime_param_count;
    TypeId *param_types;
    uint32_t *param_var_ids;
    bool *param_can_return;
    bool *param_can_write_to; /* param_count * param_count: [dst * N + src] */
    bool *param_is_static_ref;
    size_t param_count;
    TypeId ret_type;
    uint32_t local_count;
    TypeId *local_types;
    SymId *local_names;
    bool *local_is_mut;
    uint32_t local_cap;
} SemaFn;

typedef struct SemaExprEntry {
    const AstExpr *key;
    TypeId type;
    uint32_t ref_id;   /* local var id, fn id, struct id, enum id, or trait id */
    uint32_t extra_id; /* field index, variant tag, self_mode, or trait method idx */
    uint8_t ref_kind;  /* 0=none, 1=var, 2=fn, 3=field, 4=variant, 5=struct_lit, 6=opt_ctor, 7=res_ctor, 8=opt_take, 9=method, 10=index, 11=dyn_call, 12=const, 13=static, 14=subslice, 15=slice_builtin, 16=ptr_builtin */
    bool auto_deref;   /* true if field/index access derefs a &T / &mut T */
    TypeId unsize_to;        /* non-zero if implicitly coerced to &dyn / &mut dyn */
    uint32_t unsize_trait_id;
    TypeId unsize_src_inner; /* concrete T in &T -> &dyn Trait */
} SemaExprEntry;

typedef struct SemaStmtEntry {
    const AstStmt *key;
    uint32_t var_id;
} SemaStmtEntry;

typedef struct SemaPatEntry {
    const AstPattern *key;
    uint32_t tag;
    uint32_t *binding_var_ids;
    size_t binding_count;
} SemaPatEntry;

typedef struct SemaModule {
    Arena *arena;
    const Interner *interner;
    const AstModule *ast;

    Type *types;
    size_t type_count;
    size_t type_cap;

    SemaFn *fns;
    size_t fn_count;

    SemaStruct *structs;
    size_t struct_count;

    SemaEnum *enums;
    size_t enum_count;

    SemaTrait *traits;
    size_t trait_count;

    SemaTraitImpl *trait_impls;
    size_t trait_impl_count;

    SemaConst *consts;
    size_t const_count;

    SemaExprEntry *expr_map;
    size_t expr_map_cap;
    size_t expr_map_count;

    SemaStmtEntry *stmt_map;
    size_t stmt_map_cap;
    size_t stmt_map_count;

    SemaPatEntry *pat_map;
    size_t pat_map_cap;
    size_t pat_map_count;
} SemaModule;

SemaModule *sema_check_module(const AstModule *mod, Arena *arena,
                              Interner *interner, DiagBag *diags);

const Type *sema_get_type(const SemaModule *sema, TypeId id);
const SemaStruct *sema_get_struct(const SemaModule *sema, uint32_t id);
const SemaEnum *sema_get_enum(const SemaModule *sema, uint32_t id);
const SemaTrait *sema_get_trait(const SemaModule *sema, uint32_t id);
const SemaConst *sema_get_const(const SemaModule *sema, uint32_t id);
const SemaTraitImpl *sema_find_trait_impl(const SemaModule *sema,
                                          uint32_t trait_id,
                                          TypeId target_type);
bool sema_type_is_zst(const SemaModule *sema, TypeId id);
bool sema_type_is_npo_option(const SemaModule *sema, TypeId id);
bool sema_type_needs_drop(const SemaModule *sema, TypeId id);
bool sema_type_is_copy(const SemaModule *sema, TypeId id);
const char *sema_type_name(const SemaModule *sema, TypeId id, char *buf,
                           size_t buf_size);

TypeId sema_find_ref_type(const SemaModule *sema, bool is_mut, TypeId inner);

TypeId sema_expr_type(const SemaModule *sema, const AstExpr *expr);
bool sema_expr_var(const SemaModule *sema, const AstExpr *expr,
                   uint32_t *out_var_id);
bool sema_expr_fn(const SemaModule *sema, const AstExpr *expr,
                  uint32_t *out_fn_id);
bool sema_expr_field(const SemaModule *sema, const AstExpr *expr,
                     uint32_t *out_struct_id, uint32_t *out_field_idx,
                     bool *out_auto_deref);
bool sema_expr_variant(const SemaModule *sema, const AstExpr *expr,
                       uint32_t *out_enum_id, uint32_t *out_tag);
bool sema_expr_option_ctor(const SemaModule *sema, const AstExpr *expr,
                           bool *out_is_some);
bool sema_expr_result_ctor(const SemaModule *sema, const AstExpr *expr,
                           bool *out_is_ok);
bool sema_expr_option_take(const SemaModule *sema, const AstExpr *expr,
                           bool *out_auto_deref);
bool sema_expr_method_call(const SemaModule *sema, const AstExpr *expr,
                           uint32_t *out_fn_id, uint32_t *out_self_mode);
bool sema_expr_index(const SemaModule *sema, const AstExpr *expr,
                     bool *out_auto_deref);
bool sema_expr_unsize(const SemaModule *sema, const AstExpr *expr,
                      TypeId *out_dst_ty, uint32_t *out_trait_id,
                      TypeId *out_src_inner);
bool sema_expr_dyn_call(const SemaModule *sema, const AstExpr *expr,
                        uint32_t *out_trait_id, uint32_t *out_method_idx);
bool sema_expr_const(const SemaModule *sema, const AstExpr *expr,
                     uint32_t *out_const_id, bool *out_is_static);
bool sema_expr_subslice(const SemaModule *sema, const AstExpr *expr,
                        bool *out_dst_is_mut, bool *out_base_is_slice);
bool sema_expr_slice_builtin(const SemaModule *sema, const AstExpr *expr,
                             uint32_t *out_op, bool *out_is_slice);
bool sema_expr_ptr_builtin(const SemaModule *sema, const AstExpr *expr,
                           uint32_t *out_op);
bool sema_expr_fn_val(const SemaModule *sema, const AstExpr *expr,
                      uint32_t *out_fn_id);
bool sema_expr_indirect_call(const SemaModule *sema, const AstExpr *expr);
bool sema_stmt_var(const SemaModule *sema, const AstStmt *stmt,
                   uint32_t *out_var_id);
bool sema_pat_info(const SemaModule *sema, const AstPattern *pat,
                   uint32_t *out_tag, const uint32_t **out_var_ids,
                   size_t *out_count);

#endif /* WARD_SEMA_H */
