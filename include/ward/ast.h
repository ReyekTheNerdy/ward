#ifndef WARD_AST_H
#define WARD_AST_H

#include "ward/arena.h"
#include "ward/diag.h"
#include "ward/intern.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct AstType AstType;
typedef struct AstExpr AstExpr;
typedef struct AstStmt AstStmt;
typedef struct AstBlock AstBlock;
typedef struct AstParam AstParam;
typedef struct AstItem AstItem;
typedef struct AstModule AstModule;

typedef struct AstFieldDef AstFieldDef;
typedef struct AstVariantDef AstVariantDef;
typedef struct AstFieldInit AstFieldInit;
typedef struct AstPattern AstPattern;
typedef struct AstMatchArm AstMatchArm;

typedef enum AstTypeKind {
    AST_TYPE_UNIT = 0,
    AST_TYPE_NAMED,
    AST_TYPE_PTR,
    AST_TYPE_REF,
    AST_TYPE_TYPE, /* `type` metatype */
    AST_TYPE_CALL,  /* e.g. `Pair(i32)` in type position */
    AST_TYPE_ARRAY, /* [T; N] */
    AST_TYPE_SLICE, /* [T] */
    AST_TYPE_DYN,   /* dyn Trait */
    AST_TYPE_FN_PTR /* [unsafe] [extern "C"] fn(T1, T2) -> R */
} AstTypeKind;

struct AstType {
    AstTypeKind kind;
    Span span;
    union {
        struct {
            SymId *mod_path;
            Span *mod_path_spans;
            size_t mod_path_len;
            SymId name;
            SymId *lifetime_args;
            Span *lifetime_arg_spans;
            size_t lifetime_arg_count;
            AstType **type_args;
            size_t type_arg_count;
        } named;
        struct {
            bool is_mut;
            AstType *pointee;
        } ptr;
        struct {
            bool is_mut;
            SymId lifetime; /* SYM_INVALID when elided */
            Span lifetime_span;
            AstType *inner;
        } ref;
        struct {
            SymId *mod_path;
            Span *mod_path_spans;
            size_t mod_path_len;
            SymId callee;
            Span callee_span;
            AstExpr **args;
            size_t arg_count;
            SymId *lifetime_args;
            Span *lifetime_arg_spans;
            size_t lifetime_arg_count;
        } type_call;
        struct {
            AstType *elem;
            AstExpr *len_expr;
        } array;
        AstType *slice_elem;
        struct {
            SymId *mod_path;
            Span *mod_path_spans;
            size_t mod_path_len;
            SymId trait_name;
            Span trait_span;
        } dyn;
        struct {
            bool is_unsafe;
            bool is_extern_c;
            AstType **param_types;
            size_t param_count;
            AstType *ret_type;
        } fn_ptr;
    } as;
};

typedef enum AstUnaryOp {
    AST_UN_NEG = 0, /* - */
    AST_UN_NOT,     /* ! */
    AST_UN_BITNOT,  /* ~ */
    AST_UN_REF,     /* & */
    AST_UN_REF_MUT, /* &mut */
    AST_UN_DEREF    /* * */
} AstUnaryOp;

typedef enum AstBinOp {
    AST_BIN_ADD = 0, /* + */
    AST_BIN_SUB,     /* - */
    AST_BIN_MUL,     /* * */
    AST_BIN_DIV,     /* / */
    AST_BIN_MOD,     /* % */
    AST_BIN_BITAND,  /* & */
    AST_BIN_BITOR,   /* | */
    AST_BIN_BITXOR,  /* ^ */
    AST_BIN_SHL,     /* << */
    AST_BIN_SHR,     /* >> */
    AST_BIN_EQ,      /* == */
    AST_BIN_NE,      /* != */
    AST_BIN_LT,      /* < */
    AST_BIN_LE,      /* <= */
    AST_BIN_GT,      /* > */
    AST_BIN_GE,      /* >= */
    AST_BIN_AND,     /* && */
    AST_BIN_OR       /* || */
} AstBinOp;

typedef enum AstPatKind {
    AST_PAT_WILDCARD = 0,
    AST_PAT_BOOL,
    AST_PAT_INT,
    AST_PAT_CHAR,
    AST_PAT_BYTE,
    AST_PAT_NONE,
    AST_PAT_SOME,
    AST_PAT_OK,
    AST_PAT_ERR,
    AST_PAT_VARIANT,
    AST_PAT_OR
} AstPatKind;

struct AstPattern {
    AstPatKind kind;
    Span span;
    bool bool_val;
    int64_t int_val;
    SymId *mod_path;    /* optional module prefix for AST_PAT_VARIANT */
    Span *mod_path_spans;
    size_t mod_path_len;
    SymId type_name;    /* AST_PAT_VARIANT */
    Span type_span;
    SymId member;       /* AST_PAT_VARIANT */
    Span member_span;
    SymId *bindings;    /* SYM_INVALID for `_` wildcard binding */
    Span *binding_spans;
    size_t binding_count;
    AstPattern **alts;  /* AST_PAT_OR */
    size_t alt_count;
};

struct AstMatchArm {
    AstPattern *pat;
    AstBlock *block_body;
    AstExpr *expr_body;
    Span span;
};

typedef enum AstExprKind {
    AST_EXPR_INT_LIT = 0,
    AST_EXPR_FLOAT_LIT,
    AST_EXPR_CHAR_LIT,
    AST_EXPR_BYTE_LIT,
    AST_EXPR_BOOL_LIT,
    AST_EXPR_STR_LIT,
    AST_EXPR_UNIT_LIT,
    AST_EXPR_IDENT,
    AST_EXPR_PATH,
    AST_EXPR_UNARY,
    AST_EXPR_BINARY,
    AST_EXPR_CALL,
    AST_EXPR_FIELD,
    AST_EXPR_STRUCT_LIT,
    AST_EXPR_MATCH,
    AST_EXPR_TRY,
    AST_EXPR_COMPTIME_BLOCK, /* comptime { ... } */
    AST_EXPR_ANON_STRUCT,    /* struct { field: T, ... } */
    AST_EXPR_TYPE_LIT,       /* Option<i32>, Result<T, E>, type in expr pos */
    AST_EXPR_STATIC_REF,     /* Comptime-promoted &'static T in .rodata */
    AST_EXPR_ARRAY_REPEAT,   /* [elem; len] */
    AST_EXPR_ARRAY_LIT,      /* [e1, e2, ...] */
    AST_EXPR_INDEX,          /* base[index] */
    AST_EXPR_SLICE,          /* base[start..end] */
    AST_EXPR_CAST,           /* expr as Type */
    AST_EXPR_UNSAFE_BLOCK    /* unsafe { ... } */
} AstExprKind;

struct AstFieldInit {
    SymId name;
    Span name_span;
    AstExpr *value;
    Span span;
};

struct AstExpr {
    AstExprKind kind;
    Span span;
    union {
        uint64_t int_val;
        double float_val;
        bool bool_val;
        SymId str_sym;
        SymId ident;
        struct {
            AstExpr *type_call; /* optional `TypeCall(args)` base for `TypeCall(args)::member` */
            SymId type_name;
            Span type_span;
            SymId member;
            Span member_span;
            SymId *extra_segs;
            Span *extra_seg_spans;
            size_t extra_seg_count;
        } path;
        struct {
            AstUnaryOp op;
            AstExpr *operand;
        } unary;
        struct {
            AstBinOp op;
            AstExpr *lhs;
            AstExpr *rhs;
        } binary;
        struct {
            AstExpr *callee;
            AstExpr **args;
            size_t arg_count;
        } call;
        struct {
            AstExpr *base;
            SymId field;
            Span field_span;
        } field;
        struct {
            AstExpr *type_call; /* optional `TypeCall(args)` base for `TypeCall(args) { ... }` */
            SymId *mod_path;
            Span *mod_path_spans;
            size_t mod_path_len;
            SymId type_name;
            Span type_span;
            AstFieldInit *fields;
            size_t field_count;
        } struct_lit;
        struct {
            AstExpr *scrutinee;
            AstMatchArm *arms;
            size_t arm_count;
        } match_expr;
        struct {
            AstExpr *operand;
        } try_expr;
        AstBlock *comptime_block;
        AstBlock *unsafe_block;
        struct {
            SymId *lifetime_params;
            Span *lifetime_param_spans;
            size_t lifetime_param_count;
            AstFieldDef *fields;
            size_t field_count;
            AstItem **methods;
            size_t method_count;
            AstItem **trait_impls;
            size_t trait_impl_count;
        } anon_struct;
        AstType *type_lit;
        struct {
            AstExpr *value;
            uint32_t rodata_id;
        } static_ref;
        struct {
            AstExpr *elem;
            AstExpr *len_expr;
        } array_repeat;
        struct {
            AstExpr **elems;
            size_t elem_count;
        } array_lit;
        struct {
            AstExpr *base;
            AstExpr *index;
        } index;
        struct {
            AstExpr *base;
            AstExpr *start; /* NULL means 0 */
            AstExpr *end;   /* NULL means base.len() */
        } slice;
        struct {
            AstExpr *expr;
            AstType *target_type;
        } cast;
    } as;
};

struct AstBlock {
    Span span;
    AstStmt **stmts;
    size_t stmt_count;
    AstExpr *tail_expr; /* optional trailing expression without ';' */
};

typedef enum AstStmtKind {
    AST_STMT_LET = 0,
    AST_STMT_VAR,
    AST_STMT_ASSIGN,
    AST_STMT_IF,
    AST_STMT_IF_LET,
    AST_STMT_WHILE,
    AST_STMT_FOR,
    AST_STMT_BREAK,
    AST_STMT_CONTINUE,
    AST_STMT_RETURN,
    AST_STMT_EXPR,
    AST_STMT_BLOCK,
    AST_STMT_COMPTIME_ASSERT
} AstStmtKind;

struct AstStmt {
    AstStmtKind kind;
    Span span;
    union {
        struct {
            SymId name;
            Span name_span;
            AstType *type; /* optional (NULL if inferred) */
            AstExpr *init;
        } binding;
        struct {
            AstExpr *target;
            AstExpr *value;
        } assign;
        struct {
            bool is_comptime;
            AstExpr *cond;
            AstBlock *then_block;
            AstStmt *else_if;     /* non-NULL for `else if ...` */
            AstBlock *else_block; /* non-NULL for `else { ... }` */
        } if_stmt;
        struct {
            AstPattern *pat;
            AstExpr *expr;
            AstBlock *then_block;
            AstStmt *else_if;
            AstBlock *else_block;
        } if_let_stmt;
        struct {
            AstExpr *cond;
            AstBlock *body;
        } while_stmt;
        struct {
            SymId var_name;
            Span var_span;
            bool is_range;
            AstExpr *start_expr; /* range start, or iterable expr when !is_range */
            AstExpr *end_expr;   /* range end, or NULL when !is_range */
            AstBlock *body;
        } for_stmt;
        struct {
            AstExpr *value; /* optional (NULL for bare `return;`) */
        } ret_stmt;
        struct {
            AstExpr *expr;
        } expr_stmt;
        AstBlock *block;
        struct {
            AstExpr *cond;
            AstExpr *msg; /* optional */
        } comptime_assert;
    } as;
};

struct AstParam {
    bool is_comptime;
    SymId name;
    Span name_span;
    AstType *type;
    AstType **extra_bounds;   /* additional `+ Trait` bounds for comptime params */
    size_t extra_bound_count;
    Span span;
};

struct AstFieldDef {
    bool is_pub;
    SymId name;
    Span name_span;
    AstType *type;
    Span span;
};

struct AstVariantDef {
    SymId name;
    Span name_span;
    AstType **payload_types;
    size_t payload_count;
    Span span;
};

typedef enum AstItemKind {
    AST_ITEM_FN = 0,
    AST_ITEM_EXTERN_FN,
    AST_ITEM_STRUCT,
    AST_ITEM_EXTERN_STRUCT,
    AST_ITEM_ENUM,
    AST_ITEM_TRAIT,
    AST_ITEM_IMPL,
    AST_ITEM_CONST,
    AST_ITEM_STATIC,
    AST_ITEM_TYPE_ALIAS,
    AST_ITEM_MOD,
    AST_ITEM_USE
} AstItemKind;

struct AstItem {
    AstItemKind kind;
    bool is_pub;
    bool is_unsafe;
    bool is_mut; /* For AST_ITEM_STATIC (`static mut`) */
    uint32_t owner_mod_id; /* 0 = unscoped, 1 = root, >=2 = submodules */
    Span span;
    SymId name;
    Span name_span;
    SymId *target_mod_path; /* optional module prefix for impl target */
    Span *target_mod_path_spans;
    size_t target_mod_path_len;
    AstType *target_type; /* Non-NULL for `impl [Trait for] TypeCall(...)` */
    SymId trait_name; /* Non-SYM_INVALID for `impl Trait for Type` */
    Span trait_name_span;
    SymId *trait_mod_path; /* optional module prefix for impl Trait */
    Span *trait_mod_path_spans;
    size_t trait_mod_path_len;
    SymId abi; /* For AST_ITEM_EXTERN_FN / AST_ITEM_EXTERN_STRUCT */
    SymId *use_path;        /* For AST_ITEM_USE module segments */
    Span *use_path_spans;
    size_t use_path_len;
    SymId *use_names;       /* For AST_ITEM_USE imported item names */
    Span *use_name_spans;
    SymId *use_aliases;     /* Optional `as LocalName` per use_names[k] (SYM_INVALID if none) */
    Span *use_alias_spans;
    size_t use_name_count;
    SymId *lifetime_params;
    Span *lifetime_param_spans;
    size_t lifetime_param_count;
    SymId *target_lifetime_args; /* For impl<'a> View<'a> */
    Span *target_lifetime_arg_spans;
    size_t target_lifetime_arg_count;
    AstParam *params;
    size_t param_count;
    AstType *ret_type; /* fn return type, or declared type for const/static */
    AstExpr *init_expr; /* For AST_ITEM_CONST / AST_ITEM_STATIC */
    AstBlock *body;    /* Non-NULL for AST_ITEM_FN */
    AstFieldDef *fields;
    size_t field_count;
    AstVariantDef *variants;
    size_t variant_count;
    AstItem **methods; /* For AST_ITEM_IMPL */
    size_t method_count;
};

struct AstModule {
    FileId file_id;
    AstItem **items;
    size_t item_count;
};

const char *ast_unary_op_str(AstUnaryOp op);
const char *ast_bin_op_str(AstBinOp op);
size_t ast_dump_module(const AstModule *mod, const Interner *interner,
                       char *buf, size_t buf_size);

/* Deep-clone a function AstItem on `arena`, optionally renaming it and
 * stripping `comptime` parameters. */
AstItem *ast_clone_fn_item(Arena *arena, const AstItem *fn, SymId new_name,
                           bool strip_comptime_params);
AstType *ast_clone_type(Arena *arena, const AstType *ty);

#endif /* WARD_AST_H */
