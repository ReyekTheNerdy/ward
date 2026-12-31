#ifndef WARD_MIR_H
#define WARD_MIR_H

#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/diag.h"
#include "ward/intern.h"
#include "ward/sema.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t MirLocalId;
typedef uint32_t MirBlockId;

typedef struct MirLocal {
    MirLocalId id;
    TypeId type;
    SymId name;
    bool is_mut;
    bool is_param;
    uint32_t scope_depth; /* 0=_0 return, 1=params, >=2 lexical block depth, UINT32_MAX=ephemeral temp */
} MirLocal;

typedef enum MirProjKind {
    MIR_PROJ_DEREF = 0,
    MIR_PROJ_FIELD,
    MIR_PROJ_PAYLOAD,
    MIR_PROJ_INDEX
} MirProjKind;

typedef struct MirProj {
    MirProjKind kind;
    uint32_t field_idx;
    uint32_t variant_tag;   /* for MIR_PROJ_PAYLOAD */
    MirLocalId index_local; /* for MIR_PROJ_INDEX */
    SymId field_name;
    TypeId field_type;
} MirProj;

typedef struct MirPlace {
    MirLocalId local;
    MirProj *projs;
    size_t proj_count;
} MirPlace;

typedef enum MirConstKind {
    MIR_CONST_UNIT = 0,
    MIR_CONST_BOOL,
    MIR_CONST_INT,
    MIR_CONST_FLOAT,
    MIR_CONST_STR,
    MIR_CONST_NONE,
    MIR_CONST_STATIC_REF,
    MIR_CONST_NAMED_STATIC_VAL,
    MIR_CONST_NAMED_STATIC_REF,
    MIR_CONST_FN_PTR
} MirConstKind;

typedef struct MirConst {
    MirConstKind kind;
    TypeId type;
    union {
        bool bool_val;
        int64_t int_val;
        double float_val;
        SymId str_sym;
        uint32_t rodata_id;
    } as;
} MirConst;

typedef enum MirOperandKind {
    MIR_OP_COPY = 0,
    MIR_OP_MOVE,
    MIR_OP_CONST
} MirOperandKind;

typedef struct MirOperand {
    MirOperandKind kind;
    union {
        MirPlace place;
        MirConst constant;
    } as;
} MirOperand;

typedef enum MirUnaryOp {
    MIR_UN_NEG = 0,
    MIR_UN_NOT,
    MIR_UN_BITNOT
} MirUnaryOp;

typedef enum MirBinOp {
    MIR_BIN_ADD = 0,
    MIR_BIN_SUB,
    MIR_BIN_MUL,
    MIR_BIN_DIV,
    MIR_BIN_MOD,
    MIR_BIN_BITAND,
    MIR_BIN_BITOR,
    MIR_BIN_BITXOR,
    MIR_BIN_SHL,
    MIR_BIN_SHR,
    MIR_BIN_EQ,
    MIR_BIN_NE,
    MIR_BIN_LT,
    MIR_BIN_LE,
    MIR_BIN_GT,
    MIR_BIN_GE
} MirBinOp;

typedef enum MirAggrKind {
    MIR_AGGR_STRUCT = 0,
    MIR_AGGR_ENUM,
    MIR_AGGR_OPTION,
    MIR_AGGR_RESULT,
    MIR_AGGR_ARRAY
} MirAggrKind;

typedef enum MirRvalueKind {
    MIR_RVAL_USE = 0,
    MIR_RVAL_UNARY,
    MIR_RVAL_BINARY,
    MIR_RVAL_REF,
    MIR_RVAL_AGGREGATE,
    MIR_RVAL_DISCRIMINANT,
    MIR_RVAL_ARRAY_REPEAT,
    MIR_RVAL_OPTION_TAKE,
    MIR_RVAL_UNSIZE,
    MIR_RVAL_CAST,
    MIR_RVAL_SLICE_FROM_ARRAY,
    MIR_RVAL_SUBSLICE,
    MIR_RVAL_SLICE_LEN,
    MIR_RVAL_SLICE_PTR,
    MIR_RVAL_PTR_OFFSET,
    MIR_RVAL_SLICE_FROM_RAW,
    MIR_RVAL_PTR_READ
} MirRvalueKind;

typedef struct MirRvalue {
    MirRvalueKind kind;
    union {
        MirOperand use_op;
        struct {
            MirUnaryOp op;
            MirOperand operand;
        } unary;
        struct {
            MirBinOp op;
            MirOperand lhs;
            MirOperand rhs;
        } binary;
        struct {
            bool is_mut;
            MirPlace place;
        } ref;
        struct {
            MirAggrKind kind;
            TypeId type;
            uint32_t def_id;
            uint32_t tag;
            MirOperand *fields;
            size_t field_count;
        } aggregate;
        struct {
            MirOperand operand;
        } discr;
        struct {
            MirOperand elem;
            uint64_t len;
            TypeId elem_type;
        } array_repeat;
        struct {
            MirLocalId ref_local;
            TypeId opt_type;
        } opt_take;
        struct {
            MirOperand src;
            TypeId src_inner;
            uint32_t trait_id;
            bool dst_is_mut;
        } unsize;
        struct {
            MirOperand operand;
            TypeId src_type;
            TypeId dst_type;
        } cast;
        struct {
            MirOperand src;
            TypeId elem_type;
            uint64_t array_len;
            bool from_slice;
            bool dst_is_mut;
        } slice_unsize;
        struct {
            MirPlace base;
            bool base_is_slice;
            bool dst_is_mut;
            TypeId elem_type;
            uint64_t array_len;
            MirOperand start;
            MirOperand end;
            bool has_end;
        } subslice;
        struct {
            MirOperand operand;
        } slice_len;
        struct {
            MirPlace place;
            bool is_slice;
            bool is_mut;
            TypeId elem_type;
        } slice_ptr;
        struct {
            MirOperand ptr;
            MirOperand offset;
            TypeId elem_type;
            bool is_sub;
        } ptr_offset;
        struct {
            MirOperand ptr;
            MirOperand len;
            TypeId elem_type;
            bool dst_is_mut;
        } slice_from_raw;
        struct {
            MirOperand ptr;
            TypeId elem_type;
        } ptr_read;
    } as;
} MirRvalue;

typedef enum MirStmtKind {
    MIR_STMT_ASSIGN = 0,
    MIR_STMT_STORAGE_LIVE, /* Marks a local's lexical storage start */
    MIR_STMT_STORAGE_DEAD, /* Marks a local's lexical storage end */
    MIR_STMT_SCOPE_DROP,   /* Drop elaboration marker for scope exit / early return */
    MIR_STMT_PTR_WRITE,    /* Raw pointer write without dropping prior slot contents */
    MIR_STMT_DROP_IN_PLACE /* Explicit in-place destructor call through `*mut T` */
} MirStmtKind;

typedef struct MirStmt {
    MirStmtKind kind;
    Span span;
    MirPlace lhs;
    MirRvalue rhs;
    MirLocalId drop_local; /* For MIR_STMT_STORAGE_LIVE / MIR_STMT_SCOPE_DROP */
    struct {
        MirOperand ptr;
        MirOperand val;
        TypeId elem_type;
    } ptr_write;
    struct {
        MirOperand ptr;
        TypeId ptr_type;
        TypeId elem_type;
    } drop_in_place;
} MirStmt;

typedef enum MirTermKind {
    MIR_TERM_UNSET = 0,
    MIR_TERM_GOTO,
    MIR_TERM_SWITCH_INT,
    MIR_TERM_CALL,
    MIR_TERM_CALL_DYN,
    MIR_TERM_CALL_INDIRECT,
    MIR_TERM_DROP,
    MIR_TERM_RETURN
} MirTermKind;

typedef struct MirTerminator {
    MirTermKind kind;
    Span span;
    union {
        struct {
            MirBlockId target;
        } goto_t;
        struct {
            MirOperand discr;
            int64_t match_val;
            MirBlockId true_bb;
            MirBlockId false_bb;
        } switch_int;
        struct {
            uint32_t callee_fn_id;
            SymId callee_name;
            MirOperand *args;
            size_t arg_count;
            MirPlace dest;
            MirBlockId target;
        } call;
        struct {
            uint32_t trait_id;
            uint32_t method_idx;
            SymId method_name;
            MirOperand receiver;
            MirOperand *args;
            size_t arg_count;
            MirPlace dest;
            MirBlockId target;
        } call_dyn;
        struct {
            MirOperand callee;
            TypeId ret_type;
            MirOperand *args;
            size_t arg_count;
            MirPlace dest;
            MirBlockId target;
        } call_indirect;
        struct {
            MirPlace place;
            uint32_t drop_fn_id;
            MirBlockId target;
        } drop;
    } as;
} MirTerminator;

typedef struct MirBlock {
    MirBlockId id;
    MirStmt *stmts;
    size_t stmt_count;
    size_t stmt_cap;
    MirTerminator term;
} MirBlock;

typedef struct MirFn {
    uint32_t id;
    SymId name;
    bool is_extern;
    size_t param_count;
    TypeId ret_type;
    TypeId *param_types;

    MirLocal *locals;
    size_t local_count;
    size_t local_cap;

    MirBlock *blocks;
    size_t block_count;
    size_t block_cap;
} MirFn;

typedef struct MirStatic {
    uint32_t id;
    SymId name; /* SYM_INVALID for comptime .rodata, non-invalid for `static` */
    TypeId type;
    bool is_mut;
    MirConst init;
    const AstExpr *init_expr; /* For named `static` / `static mut` items */
} MirStatic;

typedef struct MirModule {
    Arena *arena;
    const SemaModule *sema;
    const Interner *interner;
    MirFn *fns;
    size_t fn_count;
    MirStatic *statics;
    size_t static_count;
    size_t static_cap;
} MirModule;

MirModule *mir_lower_module(const SemaModule *sema, Arena *arena,
                            const Interner *interner);

size_t mir_dump_module(const MirModule *mir, char *buf, size_t buf_size);

#endif /* WARD_MIR_H */
