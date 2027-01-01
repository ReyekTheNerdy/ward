#include "ward/mir.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct MirScopeEntry {
    MirLocalId local;
    bool has_storage;
    bool needs_drop;
} MirScopeEntry;

typedef struct MirScope {
    struct MirScope *parent;
    MirScopeEntry *entries;
    size_t count;
    size_t cap;
} MirScope;

typedef struct MirLoopTarget {
    struct MirLoopTarget *parent;
    MirBlockId break_bb;
    MirBlockId continue_bb;
    MirScope *outer_scope; /* scope just outside the loop body */
} MirLoopTarget;

typedef struct MirBuilder {
    Arena *arena;
    const SemaModule *sema;
    const Interner *interner;
    MirModule *mod;
    MirFn *fn;
    MirBlockId cur_bb;
    MirScope *scope;
    uint32_t scope_depth;
    uint32_t walk_depth;
    MirLoopTarget *loop;
} MirBuilder;

#define MIR_MAX_DEPTH 512u

static MirPlace make_local_place(MirLocalId local) {
    MirPlace p;
    p.local = local;
    p.projs = NULL;
    p.proj_count = 0;
    return p;
}

static MirPlace place_append_proj(MirBuilder *b, MirPlace base, MirProj proj) {
    MirPlace out;
    out.local = base.local;
    out.proj_count = base.proj_count + 1;
    out.projs = ARENA_NEW_ARRAY(b->arena, MirProj, out.proj_count);
    if (out.projs == NULL) {
        return base;
    }
    if (base.proj_count > 0) {
        memcpy(out.projs, base.projs, base.proj_count * sizeof(MirProj));
    }
    out.projs[base.proj_count] = proj;
    return out;
}

static MirLocalId mir_add_local(MirBuilder *b, TypeId type, SymId name,
                                bool is_mut, bool is_param) {
    MirFn *fn = b->fn;
    if (fn->local_count == fn->local_cap) {
        size_t new_cap = fn->local_cap == 0 ? 16 : fn->local_cap * 2;
        MirLocal *next = ARENA_NEW_ARRAY(b->arena, MirLocal, new_cap);
        if (next == NULL) {
            return 0;
        }
        if (fn->local_count > 0) {
            memcpy(next, fn->locals, fn->local_count * sizeof(MirLocal));
        }
        fn->locals = next;
        fn->local_cap = new_cap;
    }
    MirLocalId id = (MirLocalId)fn->local_count++;
    fn->locals[id].id = id;
    fn->locals[id].type = type;
    fn->locals[id].name = name;
    fn->locals[id].is_mut = is_mut;
    fn->locals[id].is_param = is_param;
    fn->locals[id].scope_depth =
        (id == 0) ? 0u : (is_param ? 1u : UINT32_MAX);
    return id;
}

static MirLocalId mir_alloc_temp(MirBuilder *b, TypeId type) {
    return mir_add_local(b, type, SYM_INVALID, true, false);
}

static MirBlockId mir_new_block(MirBuilder *b) {
    MirFn *fn = b->fn;
    if (fn->block_count == fn->block_cap) {
        size_t new_cap = fn->block_cap == 0 ? 8 : fn->block_cap * 2;
        MirBlock *next = ARENA_NEW_ARRAY(b->arena, MirBlock, new_cap);
        if (next == NULL) {
            return 0;
        }
        if (fn->block_count > 0) {
            memcpy(next, fn->blocks, fn->block_count * sizeof(MirBlock));
        }
        fn->blocks = next;
        fn->block_cap = new_cap;
    }
    MirBlockId id = (MirBlockId)fn->block_count++;
    fn->blocks[id].id = id;
    fn->blocks[id].stmts = NULL;
    fn->blocks[id].stmt_count = 0;
    fn->blocks[id].stmt_cap = 0;
    fn->blocks[id].term.kind = MIR_TERM_UNSET;
    return id;
}

static bool block_is_terminated(const MirBuilder *b, MirBlockId bb) {
    return b->fn->blocks[bb].term.kind != MIR_TERM_UNSET;
}

static void emit_stmt(MirBuilder *b, MirStmt stmt) {
    MirBlock *blk = &b->fn->blocks[b->cur_bb];
    if (blk->term.kind != MIR_TERM_UNSET) {
        return;
    }
    if (blk->stmt_count == blk->stmt_cap) {
        size_t new_cap = blk->stmt_cap == 0 ? 8 : blk->stmt_cap * 2;
        MirStmt *next = ARENA_NEW_ARRAY(b->arena, MirStmt, new_cap);
        if (next == NULL) {
            return;
        }
        if (blk->stmt_count > 0) {
            memcpy(next, blk->stmts, blk->stmt_count * sizeof(MirStmt));
        }
        blk->stmts = next;
        blk->stmt_cap = new_cap;
    }
    blk->stmts[blk->stmt_count++] = stmt;
}

static void emit_assign_place(MirBuilder *b, MirPlace dest, MirRvalue rval,
                              Span span) {
    MirStmt stmt;
    memset(&stmt, 0, sizeof(stmt));
    stmt.kind = MIR_STMT_ASSIGN;
    stmt.span = span;
    stmt.lhs = dest;
    stmt.rhs = rval;
    emit_stmt(b, stmt);
}

static void emit_storage_live(MirBuilder *b, MirLocalId local, Span span) {
    MirStmt stmt;
    memset(&stmt, 0, sizeof(stmt));
    stmt.kind = MIR_STMT_STORAGE_LIVE;
    stmt.span = span;
    stmt.drop_local = local;
    emit_stmt(b, stmt);
}

static void emit_storage_dead(MirBuilder *b, MirLocalId local, Span span) {
    MirStmt stmt;
    memset(&stmt, 0, sizeof(stmt));
    stmt.kind = MIR_STMT_STORAGE_DEAD;
    stmt.span = span;
    stmt.drop_local = local;
    emit_stmt(b, stmt);
}

static void emit_scope_drop(MirBuilder *b, MirLocalId local, Span span) {
    MirStmt stmt;
    memset(&stmt, 0, sizeof(stmt));
    stmt.kind = MIR_STMT_SCOPE_DROP;
    stmt.span = span;
    stmt.drop_local = local;
    emit_stmt(b, stmt);
}

static void scope_push(MirBuilder *b) {
    MirScope *s = ARENA_NEW(b->arena, MirScope);
    if (s == NULL) {
        return;
    }
    s->parent = b->scope;
    b->scope = s;
    b->scope_depth++;
}

static void scope_pop(MirBuilder *b) {
    if (b->scope != NULL) {
        b->scope = b->scope->parent;
        if (b->scope_depth > 0) {
            b->scope_depth--;
        }
    }
}

static void scope_add_entry(MirBuilder *b, MirLocalId local, bool has_storage,
                            bool needs_drop) {
    if (b->scope == NULL) {
        return;
    }
    MirScope *s = b->scope;
    if (s->count == s->cap) {
        size_t new_cap = s->cap == 0 ? 8 : s->cap * 2;
        MirScopeEntry *next =
            ARENA_NEW_ARRAY(b->arena, MirScopeEntry, new_cap);
        if (next == NULL) {
            return;
        }
        if (s->count > 0) {
            memcpy(next, s->entries, s->count * sizeof(MirScopeEntry));
        }
        s->entries = next;
        s->cap = new_cap;
    }
    s->entries[s->count].local = local;
    s->entries[s->count].has_storage = has_storage;
    s->entries[s->count].needs_drop = needs_drop;
    s->count++;
}

static void scope_register_local(MirBuilder *b, MirLocalId local, Span span) {
    if (b->scope == NULL || block_is_terminated(b, b->cur_bb) ||
        local >= b->fn->local_count) {
        return;
    }
    b->fn->locals[local].scope_depth = b->scope_depth;
    bool needs_drop =
        sema_type_needs_drop(b->sema, b->fn->locals[local].type);
    emit_storage_live(b, local, span);
    scope_add_entry(b, local, true, needs_drop);
}

static void scope_register_droppable(MirBuilder *b, MirLocalId local,
                                     Span span) {
    (void)span;
    if (b->scope == NULL || block_is_terminated(b, b->cur_bb) ||
        local >= b->fn->local_count) {
        return;
    }
    if (!sema_type_needs_drop(b->sema, b->fn->locals[local].type)) {
        return;
    }
    scope_add_entry(b, local, false, true);
}

static void emit_drops_for_scope(MirBuilder *b, const MirScope *s, Span span) {
    if (s == NULL || block_is_terminated(b, b->cur_bb)) {
        return;
    }
    for (size_t i = s->count; i > 0; i--) {
        const MirScopeEntry *e = &s->entries[i - 1];
        if (e->needs_drop) {
            emit_scope_drop(b, e->local, span);
        }
        if (e->has_storage) {
            emit_storage_dead(b, e->local, span);
        }
    }
}

static void emit_drops_all_scopes(MirBuilder *b, Span span) {
    if (block_is_terminated(b, b->cur_bb)) {
        return;
    }
    for (const MirScope *s = b->scope; s != NULL; s = s->parent) {
        emit_drops_for_scope(b, s, span);
    }
}

static void emit_drops_until_scope(MirBuilder *b, const MirScope *stop_scope,
                                   Span span) {
    if (block_is_terminated(b, b->cur_bb)) {
        return;
    }
    for (const MirScope *s = b->scope; s != NULL && s != stop_scope;
         s = s->parent) {
        emit_drops_for_scope(b, s, span);
    }
}

static void drop_discarded_temp(MirBuilder *b, MirOperand op, Span span) {
    if (block_is_terminated(b, b->cur_bb)) {
        return;
    }
    if ((op.kind != MIR_OP_MOVE && op.kind != MIR_OP_COPY) ||
        op.as.place.proj_count != 0) {
        return;
    }
    MirLocalId loc = op.as.place.local;
    if (loc == 0 || loc >= b->fn->local_count) {
        return;
    }
    if (b->fn->locals[loc].name != SYM_INVALID) {
        return;
    }
    if (sema_type_needs_drop(b->sema, b->fn->locals[loc].type)) {
        emit_scope_drop(b, loc, span);
    }
    const Type *lt = sema_get_type(b->sema, b->fn->locals[loc].type);
    if (lt != NULL && lt->kind == TY_REF) {
        emit_storage_dead(b, loc, span);
    }
}

static void emit_assign(MirBuilder *b, MirLocalId dest, MirRvalue rval,
                        Span span) {
    emit_assign_place(b, make_local_place(dest), rval, span);
}

static void emit_assign_op(MirBuilder *b, MirLocalId dest, MirOperand op,
                           Span span) {
    MirRvalue rval;
    rval.kind = MIR_RVAL_USE;
    rval.as.use_op = op;
    emit_assign(b, dest, rval, span);
}

static void emit_assign_place_op(MirBuilder *b, MirPlace dest, MirOperand op,
                                 Span span) {
    MirRvalue rval;
    rval.kind = MIR_RVAL_USE;
    rval.as.use_op = op;
    emit_assign_place(b, dest, rval, span);
}

static void set_term_on(MirBuilder *b, MirBlockId bb, MirTerminator term) {
    if (b->fn->blocks[bb].term.kind == MIR_TERM_UNSET) {
        b->fn->blocks[bb].term = term;
    }
}

static void set_term(MirBuilder *b, MirTerminator term) {
    set_term_on(b, b->cur_bb, term);
}

static void emit_goto_on(MirBuilder *b, MirBlockId bb, MirBlockId target,
                         Span span) {
    MirTerminator t;
    t.kind = MIR_TERM_GOTO;
    t.span = span;
    t.as.goto_t.target = target;
    set_term_on(b, bb, t);
}

static void emit_switch_val(MirBuilder *b, MirOperand discr, int64_t match_val,
                            MirBlockId true_bb, MirBlockId false_bb,
                            Span span) {
    MirTerminator t;
    t.kind = MIR_TERM_SWITCH_INT;
    t.span = span;
    t.as.switch_int.discr = discr;
    t.as.switch_int.match_val = match_val;
    t.as.switch_int.true_bb = true_bb;
    t.as.switch_int.false_bb = false_bb;
    set_term(b, t);
}

static void emit_switch(MirBuilder *b, MirOperand discr, MirBlockId true_bb,
                        MirBlockId false_bb, Span span) {
    emit_switch_val(b, discr, 1, true_bb, false_bb, span);
}

static void emit_return(MirBuilder *b, Span span) {
    MirTerminator t;
    t.kind = MIR_TERM_RETURN;
    t.span = span;
    set_term(b, t);
}

static MirOperand make_copy_place_op(MirPlace place) {
    MirOperand op;
    op.kind = MIR_OP_COPY;
    op.as.place = place;
    return op;
}

static MirOperand make_copy_op(MirLocalId local) {
    return make_copy_place_op(make_local_place(local));
}

static MirOperand make_use_place_op(const MirBuilder *b, MirPlace place,
                                    TypeId ty) {
    MirOperand op;
    op.kind = sema_type_is_copy(b->sema, ty) ? MIR_OP_COPY : MIR_OP_MOVE;
    op.as.place = place;
    return op;
}

static MirOperand make_use_op(const MirBuilder *b, MirLocalId local,
                              TypeId ty) {
    return make_use_place_op(b, make_local_place(local), ty);
}

static MirOperand make_unit_const(void) {
    MirOperand op;
    op.kind = MIR_OP_CONST;
    op.as.constant.kind = MIR_CONST_UNIT;
    op.as.constant.type = TYPE_UNIT;
    return op;
}

static MirOperand make_bool_const(bool v) {
    MirOperand op;
    op.kind = MIR_OP_CONST;
    op.as.constant.kind = MIR_CONST_BOOL;
    op.as.constant.type = TYPE_BOOL;
    op.as.constant.as.bool_val = v;
    return op;
}

static MirOperand make_int_const(int64_t v, TypeId ty) {
    MirOperand op;
    op.kind = MIR_OP_CONST;
    op.as.constant.kind = MIR_CONST_INT;
    op.as.constant.type = ty;
    op.as.constant.as.int_val = v;
    return op;
}

static MirOperand make_str_const(SymId sym, TypeId ty) {
    MirOperand op;
    op.kind = MIR_OP_CONST;
    op.as.constant.kind = MIR_CONST_STR;
    op.as.constant.type = ty;
    op.as.constant.as.str_sym = sym;
    return op;
}

static MirOperand make_none_const(TypeId opt_ty) {
    MirOperand op;
    op.kind = MIR_OP_CONST;
    op.as.constant.kind = MIR_CONST_NONE;
    op.as.constant.type = opt_ty;
    return op;
}

static MirBinOp map_bin_op(AstBinOp op) {
    switch (op) {
    case AST_BIN_ADD:
        return MIR_BIN_ADD;
    case AST_BIN_SUB:
        return MIR_BIN_SUB;
    case AST_BIN_MUL:
        return MIR_BIN_MUL;
    case AST_BIN_DIV:
        return MIR_BIN_DIV;
    case AST_BIN_MOD:
        return MIR_BIN_MOD;
    case AST_BIN_BITAND:
        return MIR_BIN_BITAND;
    case AST_BIN_BITOR:
        return MIR_BIN_BITOR;
    case AST_BIN_BITXOR:
        return MIR_BIN_BITXOR;
    case AST_BIN_SHL:
        return MIR_BIN_SHL;
    case AST_BIN_SHR:
        return MIR_BIN_SHR;
    case AST_BIN_EQ:
        return MIR_BIN_EQ;
    case AST_BIN_NE:
        return MIR_BIN_NE;
    case AST_BIN_LT:
        return MIR_BIN_LT;
    case AST_BIN_LE:
        return MIR_BIN_LE;
    case AST_BIN_GT:
        return MIR_BIN_GT;
    case AST_BIN_GE:
        return MIR_BIN_GE;
    default:
        return MIR_BIN_ADD;
    }
}

static MirOperand lower_expr(MirBuilder *b, const AstExpr *expr);
static void lower_stmt(MirBuilder *b, const AstStmt *stmt);
static void lower_block(MirBuilder *b, const AstBlock *block,
                        bool is_fn_body_block);

static MirPlace make_payload_place(MirBuilder *b, MirLocalId base_local,
                                   uint32_t variant_tag, uint32_t field_idx,
                                   TypeId field_type) {
    MirProj proj;
    memset(&proj, 0, sizeof(proj));
    proj.kind = MIR_PROJ_PAYLOAD;
    proj.variant_tag = variant_tag;
    proj.field_idx = field_idx;
    proj.field_type = field_type;
    return place_append_proj(b, make_local_place(base_local), proj);
}

static MirOperand lower_discriminant(MirBuilder *b, MirLocalId scrut_local,
                                     TypeId scrut_ty, Span span) {
    const Type *st = sema_get_type(b->sema, scrut_ty);
    MirPlace base = make_local_place(scrut_local);
    if (st != NULL && st->kind == TY_REF) {
        MirProj dp;
        memset(&dp, 0, sizeof(dp));
        dp.kind = MIR_PROJ_DEREF;
        dp.field_type = st->ref_inner;
        base = place_append_proj(b, base, dp);
        st = sema_get_type(b->sema, st->ref_inner);
    }
    if (st != NULL && (st->kind == TY_OPTION || st->kind == TY_RESULT ||
                       st->kind == TY_ENUM)) {
        MirLocalId discr = mir_alloc_temp(b, TYPE_I32);
        MirRvalue rv;
        memset(&rv, 0, sizeof(rv));
        rv.kind = MIR_RVAL_DISCRIMINANT;
        rv.as.discr.operand = make_copy_place_op(base);
        emit_assign(b, discr, rv, span);
        return make_copy_op(discr);
    }
    return make_copy_place_op(base);
}

static MirOperand make_float_const(double val, TypeId ty) {
    MirOperand op;
    memset(&op, 0, sizeof(op));
    op.kind = MIR_OP_CONST;
    op.as.constant.kind = MIR_CONST_FLOAT;
    op.as.constant.type = ty;
    op.as.constant.as.float_val = val;
    return op;
}

static int64_t pat_match_val(const SemaModule *sema, const AstPattern *pat) {
    switch (pat->kind) {
    case AST_PAT_BOOL:
        return pat->bool_val ? 1 : 0;
    case AST_PAT_INT:
    case AST_PAT_CHAR:
    case AST_PAT_BYTE:
        return pat->int_val;
    case AST_PAT_NONE:
        return 0;
    case AST_PAT_SOME:
        return 1;
    case AST_PAT_OK:
        return 0;
    case AST_PAT_ERR:
        return 1;
    case AST_PAT_VARIANT: {
        uint32_t tag = 0;
        (void)sema_pat_info(sema, pat, &tag, NULL, NULL);
        return (int64_t)tag;
    }
    case AST_PAT_WILDCARD:
    case AST_PAT_OR:
        return 0;
    }
    return 0;
}

static bool pat_is_irrefutable(const AstPattern *pat) {
    if (pat == NULL) {
        return false;
    }
    if (pat->kind == AST_PAT_WILDCARD) {
        return true;
    }
    if (pat->kind == AST_PAT_OR) {
        for (size_t i = 0; i < pat->alt_count; i++) {
            if (pat_is_irrefutable(pat->alts[i])) {
                return true;
            }
        }
    }
    return false;
}

static void lower_pat_test(MirBuilder *b, const AstPattern *pat,
                           MirOperand discr, MirBlockId match_bb,
                           MirBlockId fail_bb, Span span) {
    if (pat == NULL || pat->kind == AST_PAT_WILDCARD) {
        emit_goto_on(b, b->cur_bb, match_bb, pat != NULL ? pat->span : span);
        return;
    }
    if (pat->kind == AST_PAT_OR) {
        for (size_t i = 0; i < pat->alt_count; i++) {
            if (i + 1 == pat->alt_count) {
                lower_pat_test(b, pat->alts[i], discr, match_bb, fail_bb, span);
            } else {
                MirBlockId next_alt = mir_new_block(b);
                lower_pat_test(b, pat->alts[i], discr, match_bb, next_alt,
                               span);
                b->cur_bb = next_alt;
            }
        }
        return;
    }
    emit_switch_val(b, discr, pat_match_val(b->sema, pat), match_bb, fail_bb,
                    pat->span);
}

static void lower_pat_bindings(MirBuilder *b, const AstPattern *pat,
                               MirLocalId scrut_local, TypeId scrut_ty) {
    uint32_t tag = 0;
    const uint32_t *var_ids = NULL;
    size_t count = 0;
    if (!sema_pat_info(b->sema, pat, &tag, &var_ids, &count) || count == 0 ||
        var_ids == NULL) {
        return;
    }
    const Type *st = sema_get_type(b->sema, scrut_ty);
    if (st == NULL) {
        return;
    }
    bool by_ref = false;
    bool ref_mut = false;
    MirPlace base = make_local_place(scrut_local);
    if (st->kind == TY_REF) {
        by_ref = true;
        ref_mut = st->ref_is_mut;
        MirProj dp;
        memset(&dp, 0, sizeof(dp));
        dp.kind = MIR_PROJ_DEREF;
        dp.field_type = st->ref_inner;
        base = place_append_proj(b, base, dp);
        st = sema_get_type(b->sema, st->ref_inner);
        if (st == NULL) {
            return;
        }
    }

    for (size_t i = 0; i < count; i++) {
        if (var_ids[i] == UINT32_MAX) {
            continue;
        }
        TypeId pty = TYPE_ERROR;
        if (st->kind == TY_OPTION) {
            pty = st->opt_inner;
        } else if (st->kind == TY_RESULT) {
            pty = (tag == 0) ? st->res_ok : st->res_err;
        } else if (st->kind == TY_ENUM) {
            const SemaEnum *e = sema_get_enum(b->sema, st->def_id);
            if (e != NULL && tag < e->variant_count &&
                i < e->variants[tag].payload_count) {
                pty = e->variants[tag].payload_types[i];
            }
        }
        MirProj pp;
        memset(&pp, 0, sizeof(pp));
        pp.kind = MIR_PROJ_PAYLOAD;
        pp.variant_tag = tag;
        pp.field_idx = (uint32_t)i;
        pp.field_type = pty;
        MirPlace payload = place_append_proj(b, base, pp);
        scope_register_local(b, var_ids[i] + 1, pat->span);
        if (by_ref) {
            MirRvalue rv;
            memset(&rv, 0, sizeof(rv));
            rv.kind = MIR_RVAL_REF;
            rv.as.ref.is_mut = ref_mut;
            rv.as.ref.place = payload;
            emit_assign(b, var_ids[i] + 1, rv, pat->span);
        } else {
            emit_assign_op(b, var_ids[i] + 1, make_use_place_op(b, payload, pty),
                           pat->span);
        }
    }
}

static MirOperand lower_match_expr(MirBuilder *b, const AstExpr *expr) {
    TypeId scrut_ty = sema_expr_type(b->sema, expr->as.match_expr.scrutinee);
    TypeId match_ty = sema_expr_type(b->sema, expr);
    bool has_val = (match_ty != TYPE_UNIT && match_ty != TYPE_ERROR);

    MirOperand scrut_op = lower_expr(b, expr->as.match_expr.scrutinee);
    MirLocalId scrut_local = mir_alloc_temp(b, scrut_ty);
    const Type *scrut_t = sema_get_type(b->sema, scrut_ty);
    bool scrut_is_ref = (scrut_t != NULL && scrut_t->kind == TY_REF);

    scope_push(b);
    if (scrut_is_ref) {
        scope_register_local(b, scrut_local, expr->as.match_expr.scrutinee->span);
        emit_assign_op(b, scrut_local, scrut_op,
                       expr->as.match_expr.scrutinee->span);
    } else {
        emit_assign_op(b, scrut_local, scrut_op,
                       expr->as.match_expr.scrutinee->span);
        scope_register_droppable(b, scrut_local,
                                 expr->as.match_expr.scrutinee->span);
    }

    MirOperand discr = lower_discriminant(b, scrut_local, scrut_ty, expr->span);

    MirLocalId res_local = 0;
    if (has_val) {
        res_local = mir_alloc_temp(b, match_ty);
    }

    size_t arm_count = expr->as.match_expr.arm_count;
    if (arm_count == 0) {
        emit_drops_for_scope(b, b->scope, expr->span);
        scope_pop(b);
        return make_unit_const();
    }

    MirBlockId *arm_bbs = ARENA_NEW_ARRAY(b->arena, MirBlockId, arm_count);
    MirBlockId *arm_ends = ARENA_NEW_ARRAY(b->arena, MirBlockId, arm_count);
    bool *arm_open = ARENA_NEW_ARRAY(b->arena, bool, arm_count);

    for (size_t i = 0; i < arm_count; i++) {
        arm_bbs[i] = mir_new_block(b);
    }

    for (size_t i = 0; i < arm_count; i++) {
        const AstMatchArm *arm = &expr->as.match_expr.arms[i];
        if (pat_is_irrefutable(arm->pat) || i + 1 == arm_count) {
            emit_goto_on(b, b->cur_bb, arm_bbs[i], arm->span);
            break;
        }
        MirBlockId next_test = mir_new_block(b);
        lower_pat_test(b, arm->pat, discr, arm_bbs[i], next_test, arm->span);
        b->cur_bb = next_test;
    }

    bool any_open = false;
    for (size_t i = 0; i < arm_count; i++) {
        const AstMatchArm *arm = &expr->as.match_expr.arms[i];
        b->cur_bb = arm_bbs[i];
        scope_push(b);
        lower_pat_bindings(b, arm->pat, scrut_local, scrut_ty);

        if (arm->block_body != NULL) {
            for (size_t s = 0; s < arm->block_body->stmt_count; s++) {
                if (block_is_terminated(b, b->cur_bb)) {
                    break;
                }
                lower_stmt(b, arm->block_body->stmts[s]);
            }
            if (!block_is_terminated(b, b->cur_bb) &&
                arm->block_body->tail_expr != NULL) {
                MirOperand v = lower_expr(b, arm->block_body->tail_expr);
                if (has_val) {
                    emit_assign_op(b, res_local, v,
                                   arm->block_body->tail_expr->span);
                } else {
                    drop_discarded_temp(b, v, arm->block_body->tail_expr->span);
                }
            }
        } else if (arm->expr_body != NULL) {
            MirOperand v = lower_expr(b, arm->expr_body);
            if (!block_is_terminated(b, b->cur_bb)) {
                if (has_val) {
                    emit_assign_op(b, res_local, v, arm->expr_body->span);
                } else {
                    drop_discarded_temp(b, v, arm->expr_body->span);
                }
            }
        }

        if (!block_is_terminated(b, b->cur_bb)) {
            emit_drops_for_scope(b, b->scope, arm->span);
        }
        scope_pop(b);

        if (!block_is_terminated(b, b->cur_bb)) {
            emit_drops_for_scope(b, b->scope, arm->span);
        }

        arm_ends[i] = b->cur_bb;
        arm_open[i] = !block_is_terminated(b, arm_ends[i]);
        if (arm_open[i]) {
            any_open = true;
        }
    }

    scope_pop(b);

    if (any_open) {
        MirBlockId join_bb = mir_new_block(b);
        for (size_t i = 0; i < arm_count; i++) {
            if (arm_open[i]) {
                emit_goto_on(b, arm_ends[i], join_bb, expr->span);
            }
        }
        b->cur_bb = join_bb;
    }

    return has_val ? make_use_op(b, res_local, match_ty) : make_unit_const();
}

static MirOperand lower_try_expr(MirBuilder *b, const AstExpr *expr) {
    TypeId op_ty = sema_expr_type(b->sema, expr->as.try_expr.operand);
    const Type *ot = sema_get_type(b->sema, op_ty);
    if (ot == NULL) {
        return make_unit_const();
    }

    MirOperand val_op = lower_expr(b, expr->as.try_expr.operand);
    MirLocalId try_local = mir_alloc_temp(b, op_ty);
    emit_assign_op(b, try_local, val_op, expr->as.try_expr.operand->span);

    scope_push(b);
    scope_register_droppable(b, try_local, expr->as.try_expr.operand->span);

    MirOperand discr = lower_discriminant(b, try_local, op_ty, expr->span);
    MirBlockId ok_bb = mir_new_block(b);
    MirBlockId err_bb = mir_new_block(b);

    if (ot->kind == TY_OPTION) {
        emit_switch_val(b, discr, 1, ok_bb, err_bb, expr->span);

        b->cur_bb = err_bb;
        emit_assign_op(b, 0, make_none_const(b->fn->ret_type), expr->span);
        emit_drops_all_scopes(b, expr->span);
        emit_return(b, expr->span);

        b->cur_bb = ok_bb;
        if (sema_type_is_zst(b->sema, ot->opt_inner)) {
            emit_drops_for_scope(b, b->scope, expr->span);
            scope_pop(b);
            return make_unit_const();
        }
        MirLocalId res = mir_alloc_temp(b, ot->opt_inner);
        MirPlace payload = make_payload_place(b, try_local, 1, 0, ot->opt_inner);
        emit_assign_op(b, res, make_use_place_op(b, payload, ot->opt_inner),
                       expr->span);
        emit_drops_for_scope(b, b->scope, expr->span);
        scope_pop(b);
        return make_use_op(b, res, ot->opt_inner);
    }

    if (ot->kind == TY_RESULT) {
        emit_switch_val(b, discr, 0, ok_bb, err_bb, expr->span);

        b->cur_bb = err_bb;
        MirOperand *err_args = ARENA_NEW_ARRAY(b->arena, MirOperand, 1);
        MirPlace err_payload =
            make_payload_place(b, try_local, 1, 0, ot->res_err);
        err_args[0] = make_use_place_op(b, err_payload, ot->res_err);

        MirRvalue err_rv;
        memset(&err_rv, 0, sizeof(err_rv));
        err_rv.kind = MIR_RVAL_AGGREGATE;
        err_rv.as.aggregate.kind = MIR_AGGR_RESULT;
        err_rv.as.aggregate.type = b->fn->ret_type;
        err_rv.as.aggregate.tag = 1;
        err_rv.as.aggregate.fields = err_args;
        err_rv.as.aggregate.field_count = 1;
        emit_assign(b, 0, err_rv, expr->span);
        emit_drops_all_scopes(b, expr->span);
        emit_return(b, expr->span);

        b->cur_bb = ok_bb;
        if (sema_type_is_zst(b->sema, ot->res_ok)) {
            emit_drops_for_scope(b, b->scope, expr->span);
            scope_pop(b);
            return make_unit_const();
        }
        MirLocalId res = mir_alloc_temp(b, ot->res_ok);
        MirPlace ok_payload = make_payload_place(b, try_local, 0, 0, ot->res_ok);
        emit_assign_op(b, res, make_use_place_op(b, ok_payload, ot->res_ok),
                       expr->span);
        emit_drops_for_scope(b, b->scope, expr->span);
        scope_pop(b);
        return make_use_op(b, res, ot->res_ok);
    }

    emit_drops_for_scope(b, b->scope, expr->span);
    scope_pop(b);
    return make_unit_const();
}

static MirPlace lower_place(MirBuilder *b, const AstExpr *expr) {
    if (expr == NULL) {
        return make_local_place(0);
    }

    if (expr->kind == AST_EXPR_IDENT) {
        uint32_t var_id = 0;
        if (sema_expr_var(b->sema, expr, &var_id)) {
            return make_local_place(var_id + 1);
        }
        uint32_t const_id = 0;
        bool is_static = false;
        if (sema_expr_const(b->sema, expr, &const_id, &is_static)) {
            const SemaConst *sc = sema_get_const(b->sema, const_id);
            if (sc != NULL) {
                if (is_static) {
                    TypeId ref_ty =
                        sema_find_ref_type(b->sema, sc->is_mut, sc->type);
                    MirLocalId ref_tmp = mir_alloc_temp(b, ref_ty);
                    MirOperand sref;
                    memset(&sref, 0, sizeof(sref));
                    sref.kind = MIR_OP_CONST;
                    sref.as.constant.kind = MIR_CONST_NAMED_STATIC_REF;
                    sref.as.constant.type = ref_ty;
                    sref.as.constant.as.str_sym = sc->name;
                    emit_assign_op(b, ref_tmp, sref, expr->span);
                    MirPlace p = make_local_place(ref_tmp);
                    MirProj dp;
                    memset(&dp, 0, sizeof(dp));
                    dp.kind = MIR_PROJ_DEREF;
                    dp.field_type = sc->type;
                    return place_append_proj(b, p, dp);
                }
                if (sc->ast != NULL && sc->ast->init_expr != NULL) {
                    MirOperand op = lower_expr(b, sc->ast->init_expr);
                    MirLocalId tmp = mir_alloc_temp(b, sc->type);
                    emit_assign_op(b, tmp, op, expr->span);
                    scope_register_droppable(b, tmp, expr->span);
                    return make_local_place(tmp);
                }
            }
        }
        return make_local_place(0);
    }

    if (expr->kind == AST_EXPR_FIELD) {
        uint32_t struct_id = 0;
        uint32_t field_idx = 0;
        bool auto_deref = false;
        (void)sema_expr_field(b->sema, expr, &struct_id, &field_idx,
                              &auto_deref);

        MirPlace base = lower_place(b, expr->as.field.base);
        if (auto_deref) {
            TypeId base_ty = sema_expr_type(b->sema, expr->as.field.base);
            const Type *bt = sema_get_type(b->sema, base_ty);
            MirProj dp;
            memset(&dp, 0, sizeof(dp));
            dp.kind = MIR_PROJ_DEREF;
            dp.field_type = (bt != NULL && bt->kind == TY_REF) ? bt->ref_inner
                                                               : TYPE_ERROR;
            base = place_append_proj(b, base, dp);
        }

        const SemaStruct *s = sema_get_struct(b->sema, struct_id);
        MirProj fp;
        memset(&fp, 0, sizeof(fp));
        fp.kind = MIR_PROJ_FIELD;
        fp.field_idx = field_idx;
        if (s != NULL && field_idx < s->field_count) {
            fp.field_name = s->fields[field_idx].name;
            fp.field_type = s->fields[field_idx].type;
        }
        return place_append_proj(b, base, fp);
    }

    if (expr->kind == AST_EXPR_INDEX) {
        bool auto_deref = false;
        (void)sema_expr_index(b->sema, expr, &auto_deref);
        MirPlace base = lower_place(b, expr->as.index.base);
        if (auto_deref) {
            TypeId base_ty = sema_expr_type(b->sema, expr->as.index.base);
            const Type *bt = sema_get_type(b->sema, base_ty);
            MirProj dp;
            memset(&dp, 0, sizeof(dp));
            dp.kind = MIR_PROJ_DEREF;
            dp.field_type = (bt != NULL && bt->kind == TY_REF) ? bt->ref_inner
                                                               : TYPE_ERROR;
            base = place_append_proj(b, base, dp);
        }
        MirOperand idx_op = lower_expr(b, expr->as.index.index);
        MirLocalId idx_loc = mir_alloc_temp(b, TYPE_USIZE);
        emit_assign_op(b, idx_loc, idx_op, expr->as.index.index->span);

        MirProj ip;
        memset(&ip, 0, sizeof(ip));
        ip.kind = MIR_PROJ_INDEX;
        ip.index_local = idx_loc;
        ip.field_type = sema_expr_type(b->sema, expr);
        return place_append_proj(b, base, ip);
    }

    if (expr->kind == AST_EXPR_UNARY && expr->as.unary.op == AST_UN_DEREF) {
        MirPlace base = lower_place(b, expr->as.unary.operand);
        MirProj dp;
        memset(&dp, 0, sizeof(dp));
        dp.kind = MIR_PROJ_DEREF;
        dp.field_type = sema_expr_type(b->sema, expr);
        return place_append_proj(b, base, dp);
    }

    /* Rvalue fallback: materialize into a temp local. */
    TypeId ty = sema_expr_type(b->sema, expr);
    MirOperand op = lower_expr(b, expr);
    MirLocalId tmp = mir_alloc_temp(b, ty);
    emit_assign_op(b, tmp, op, expr->span);
    scope_register_droppable(b, tmp, expr->span);
    return make_local_place(tmp);
}

static MirOperand lower_short_circuit(MirBuilder *b, const AstExpr *expr) {
    bool is_and = (expr->as.binary.op == AST_BIN_AND);
    MirOperand lhs = lower_expr(b, expr->as.binary.lhs);

    MirLocalId res = mir_alloc_temp(b, TYPE_BOOL);
    MirBlockId rhs_bb = mir_new_block(b);
    MirBlockId short_bb = mir_new_block(b);
    MirBlockId join_bb = mir_new_block(b);

    if (is_and) {
        emit_switch(b, lhs, rhs_bb, short_bb, expr->span);
    } else {
        emit_switch(b, lhs, short_bb, rhs_bb, expr->span);
    }

    b->cur_bb = rhs_bb;
    MirOperand rhs = lower_expr(b, expr->as.binary.rhs);
    emit_assign_op(b, res, rhs, expr->as.binary.rhs->span);
    emit_goto_on(b, b->cur_bb, join_bb, expr->span);

    b->cur_bb = short_bb;
    emit_assign_op(b, res, make_bool_const(!is_and), expr->span);
    emit_goto_on(b, b->cur_bb, join_bb, expr->span);

    b->cur_bb = join_bb;
    return make_copy_op(res);
}

static MirOperand lower_expr_inner(MirBuilder *b, const AstExpr *expr) {
    if (expr == NULL) {
        return make_unit_const();
    }

    TypeId ty = sema_expr_type(b->sema, expr);

    switch (expr->kind) {
    case AST_EXPR_INT_LIT:
    case AST_EXPR_CHAR_LIT:
    case AST_EXPR_BYTE_LIT:
        return make_int_const((int64_t)expr->as.int_val, ty);
    case AST_EXPR_FLOAT_LIT:
        return make_float_const(expr->as.float_val, ty);
    case AST_EXPR_BOOL_LIT:
        return make_bool_const(expr->as.bool_val);
    case AST_EXPR_STR_LIT:
        return make_str_const(expr->as.str_sym, ty);
    case AST_EXPR_UNIT_LIT:
        return make_unit_const();
    case AST_EXPR_IDENT: {
        bool is_some = false;
        if (sema_expr_option_ctor(b->sema, expr, &is_some) && !is_some) {
            return make_none_const(ty);
        }
        uint32_t var_id = 0;
        if (sema_expr_var(b->sema, expr, &var_id)) {
            return make_use_op(b, var_id + 1, ty);
        }
        uint32_t const_id = 0;
        bool is_static = false;
        if (sema_expr_const(b->sema, expr, &const_id, &is_static)) {
            const SemaConst *sc = sema_get_const(b->sema, const_id);
            if (sc != NULL) {
                if (is_static) {
                    MirOperand op;
                    memset(&op, 0, sizeof(op));
                    op.kind = MIR_OP_CONST;
                    op.as.constant.kind = MIR_CONST_NAMED_STATIC_VAL;
                    op.as.constant.type = ty;
                    op.as.constant.as.str_sym = sc->name;
                    return op;
                }
                if (sc->ast != NULL && sc->ast->init_expr != NULL) {
                    return lower_expr(b, sc->ast->init_expr);
                }
            }
        }
        uint32_t fn_val_id = 0;
        if (sema_expr_fn_val(b->sema, expr, &fn_val_id)) {
            MirOperand op;
            memset(&op, 0, sizeof(op));
            op.kind = MIR_OP_CONST;
            op.as.constant.kind = MIR_CONST_FN_PTR;
            op.as.constant.type = ty;
            op.as.constant.as.rodata_id = fn_val_id;
            return op;
        }
        return make_unit_const();
    }
    case AST_EXPR_PATH: {
        bool is_some = false;
        if (sema_expr_option_ctor(b->sema, expr, &is_some) && !is_some) {
            return make_none_const(ty);
        }
        uint32_t fn_val_id = 0;
        if (sema_expr_fn_val(b->sema, expr, &fn_val_id)) {
            MirOperand op;
            memset(&op, 0, sizeof(op));
            op.kind = MIR_OP_CONST;
            op.as.constant.kind = MIR_CONST_FN_PTR;
            op.as.constant.type = ty;
            op.as.constant.as.rodata_id = fn_val_id;
            return op;
        }
        uint32_t enum_id = 0;
        uint32_t tag = 0;
        if (!sema_expr_variant(b->sema, expr, &enum_id, &tag)) {
            return make_unit_const();
        }
        MirLocalId tmp = mir_alloc_temp(b, ty);
        MirRvalue rval;
        memset(&rval, 0, sizeof(rval));
        rval.kind = MIR_RVAL_AGGREGATE;
        rval.as.aggregate.kind = MIR_AGGR_ENUM;
        rval.as.aggregate.type = ty;
        rval.as.aggregate.def_id = enum_id;
        rval.as.aggregate.tag = tag;
        rval.as.aggregate.fields = NULL;
        rval.as.aggregate.field_count = 0;
        emit_assign(b, tmp, rval, expr->span);
        return make_use_op(b, tmp, ty);
    }
    case AST_EXPR_STRUCT_LIT: {
        const Type *t = sema_get_type(b->sema, ty);
        if (t == NULL || t->kind != TY_STRUCT) {
            return make_unit_const();
        }
        const SemaStruct *s = sema_get_struct(b->sema, t->def_id);
        MirOperand *fields = NULL;
        if (s->field_count > 0) {
            fields = ARENA_NEW_ARRAY(b->arena, MirOperand, s->field_count);
            for (size_t i = 0; i < expr->as.struct_lit.field_count; i++) {
                const AstFieldInit *fi = &expr->as.struct_lit.fields[i];
                MirOperand val = lower_expr(b, fi->value);
                for (size_t j = 0; j < s->field_count; j++) {
                    if (s->fields[j].name == fi->name) {
                        fields[j] = val;
                        break;
                    }
                }
            }
        }
        MirLocalId tmp = mir_alloc_temp(b, ty);
        MirRvalue rval;
        memset(&rval, 0, sizeof(rval));
        rval.kind = MIR_RVAL_AGGREGATE;
        rval.as.aggregate.kind = MIR_AGGR_STRUCT;
        rval.as.aggregate.type = ty;
        rval.as.aggregate.def_id = s->id;
        rval.as.aggregate.tag = 0;
        rval.as.aggregate.fields = fields;
        rval.as.aggregate.field_count = s->field_count;
        emit_assign(b, tmp, rval, expr->span);
        return make_use_op(b, tmp, ty);
    }
    case AST_EXPR_FIELD: {
        MirPlace p = lower_place(b, expr);
        return make_use_place_op(b, p, ty);
    }
    case AST_EXPR_INDEX: {
        MirPlace p = lower_place(b, expr);
        return make_use_place_op(b, p, ty);
    }
    case AST_EXPR_ARRAY_REPEAT: {
        const Type *at = sema_get_type(b->sema, ty);
        uint64_t len = (at != NULL && at->kind == TY_ARRAY) ? at->array_len : 0;
        TypeId elem_ty =
            (at != NULL && at->kind == TY_ARRAY) ? at->array_elem : TYPE_ERROR;
        MirOperand elem_op = lower_expr(b, expr->as.array_repeat.elem);
        MirLocalId tmp = mir_alloc_temp(b, ty);
        MirRvalue rv;
        memset(&rv, 0, sizeof(rv));
        rv.kind = MIR_RVAL_ARRAY_REPEAT;
        rv.as.array_repeat.elem = elem_op;
        rv.as.array_repeat.len = len;
        rv.as.array_repeat.elem_type = elem_ty;
        emit_assign(b, tmp, rv, expr->span);
        return make_use_op(b, tmp, ty);
    }
    case AST_EXPR_ARRAY_LIT: {
        size_t n = expr->as.array_lit.elem_count;
        MirOperand *elems = NULL;
        if (n > 0) {
            elems = ARENA_NEW_ARRAY(b->arena, MirOperand, n);
            for (size_t i = 0; i < n; i++) {
                elems[i] = lower_expr(b, expr->as.array_lit.elems[i]);
            }
        }
        MirLocalId tmp = mir_alloc_temp(b, ty);
        MirRvalue rval;
        memset(&rval, 0, sizeof(rval));
        rval.kind = MIR_RVAL_AGGREGATE;
        rval.as.aggregate.kind = MIR_AGGR_ARRAY;
        rval.as.aggregate.type = ty;
        rval.as.aggregate.fields = elems;
        rval.as.aggregate.field_count = n;
        emit_assign(b, tmp, rval, expr->span);
        return make_use_op(b, tmp, ty);
    }
    case AST_EXPR_UNARY: {
        if (expr->as.unary.op == AST_UN_NEG &&
            expr->as.unary.operand->kind == AST_EXPR_INT_LIT) {
            if (ty == TYPE_I8 &&
                expr->as.unary.operand->as.int_val == 128ULL) {
                return make_int_const(-128LL, TYPE_I8);
            }
            if (ty == TYPE_I16 &&
                expr->as.unary.operand->as.int_val == 32768ULL) {
                return make_int_const(-32768LL, TYPE_I16);
            }
            if (ty == TYPE_I32 &&
                expr->as.unary.operand->as.int_val == 2147483648ULL) {
                return make_int_const(-2147483648LL, TYPE_I32);
            }
            if ((ty == TYPE_I64 || ty == TYPE_ISIZE) &&
                expr->as.unary.operand->as.int_val == 9223372036854775808ULL) {
                return make_int_const(INT64_MIN, ty);
            }
        }
        if (expr->as.unary.op == AST_UN_NEG &&
            expr->as.unary.operand->kind == AST_EXPR_FLOAT_LIT) {
            return make_float_const(-expr->as.unary.operand->as.float_val, ty);
        }
        if ((expr->as.unary.op == AST_UN_REF ||
             expr->as.unary.op == AST_UN_REF_MUT) &&
            expr->as.unary.operand->kind == AST_EXPR_IDENT) {
            uint32_t const_id = 0;
            bool is_static = false;
            if (sema_expr_const(b->sema, expr->as.unary.operand, &const_id,
                                &is_static) &&
                is_static) {
                const SemaConst *sc = sema_get_const(b->sema, const_id);
                if (sc != NULL) {
                    MirOperand op;
                    memset(&op, 0, sizeof(op));
                    op.kind = MIR_OP_CONST;
                    op.as.constant.kind = MIR_CONST_NAMED_STATIC_REF;
                    op.as.constant.type = ty;
                    op.as.constant.as.str_sym = sc->name;
                    return op;
                }
            }
        }
        if (expr->as.unary.op == AST_UN_REF ||
            expr->as.unary.op == AST_UN_REF_MUT) {
            if (expr->as.unary.operand->kind == AST_EXPR_SLICE) {
                const AstExpr *se = expr->as.unary.operand;
                bool dst_is_mut = false;
                bool base_is_slice = false;
                (void)sema_expr_subslice(b->sema, expr, &dst_is_mut,
                                         &base_is_slice);
                TypeId base_ty = sema_expr_type(b->sema, se->as.slice.base);
                const Type *bt = sema_get_type(b->sema, base_ty);
                MirPlace bp = lower_place(b, se->as.slice.base);
                uint64_t arr_len = 0;
                TypeId elem_ty = TYPE_ERROR;
                if (base_is_slice) {
                    const Type *sin =
                        (bt != NULL && bt->kind == TY_REF)
                            ? sema_get_type(b->sema, bt->ref_inner)
                            : NULL;
                    elem_ty = (sin != NULL) ? sin->slice_elem : TYPE_ERROR;
                } else {
                    const Type *at = bt;
                    if (bt != NULL && bt->kind == TY_REF) {
                        MirProj dp;
                        memset(&dp, 0, sizeof(dp));
                        dp.kind = MIR_PROJ_DEREF;
                        dp.field_type = bt->ref_inner;
                        bp = place_append_proj(b, bp, dp);
                        at = sema_get_type(b->sema, bt->ref_inner);
                    }
                    if (at != NULL && at->kind == TY_ARRAY) {
                        arr_len = at->array_len;
                        elem_ty = at->array_elem;
                    }
                }
                MirOperand start_op =
                    (se->as.slice.start != NULL)
                        ? lower_expr(b, se->as.slice.start)
                        : make_int_const(0, TYPE_USIZE);
                bool has_end = (se->as.slice.end != NULL);
                MirOperand end_op = has_end ? lower_expr(b, se->as.slice.end)
                                            : make_int_const(0, TYPE_USIZE);
                MirLocalId tmp = mir_alloc_temp(b, ty);
                MirRvalue srv;
                memset(&srv, 0, sizeof(srv));
                srv.kind = MIR_RVAL_SUBSLICE;
                srv.as.subslice.base = bp;
                srv.as.subslice.base_is_slice = base_is_slice;
                srv.as.subslice.dst_is_mut = dst_is_mut;
                srv.as.subslice.elem_type = elem_ty;
                srv.as.subslice.array_len = arr_len;
                srv.as.subslice.start = start_op;
                srv.as.subslice.end = end_op;
                srv.as.subslice.has_end = has_end;
                emit_assign(b, tmp, srv, expr->span);
                return make_use_op(b, tmp, ty);
            }
            MirPlace target = lower_place(b, expr->as.unary.operand);
            MirLocalId tmp = mir_alloc_temp(b, ty);
            MirRvalue rval;
            memset(&rval, 0, sizeof(rval));
            rval.kind = MIR_RVAL_REF;
            rval.as.ref.is_mut = (expr->as.unary.op == AST_UN_REF_MUT);
            rval.as.ref.place = target;
            emit_assign(b, tmp, rval, expr->span);
            return make_use_op(b, tmp, ty);
        }
        if (expr->as.unary.op == AST_UN_DEREF) {
            MirPlace p = lower_place(b, expr);
            return make_use_place_op(b, p, ty);
        }
        MirOperand operand = lower_expr(b, expr->as.unary.operand);
        MirLocalId tmp = mir_alloc_temp(b, ty);
        MirRvalue rval;
        rval.kind = MIR_RVAL_UNARY;
        if (expr->as.unary.op == AST_UN_NEG) {
            rval.as.unary.op = MIR_UN_NEG;
        } else if (expr->as.unary.op == AST_UN_BITNOT) {
            rval.as.unary.op = MIR_UN_BITNOT;
        } else {
            rval.as.unary.op = MIR_UN_NOT;
        }
        rval.as.unary.operand = operand;
        emit_assign(b, tmp, rval, expr->span);
        return make_copy_op(tmp);
    }
    case AST_EXPR_BINARY: {
        if (expr->as.binary.op == AST_BIN_AND ||
            expr->as.binary.op == AST_BIN_OR) {
            return lower_short_circuit(b, expr);
        }
        MirOperand lhs = lower_expr(b, expr->as.binary.lhs);
        MirOperand rhs = lower_expr(b, expr->as.binary.rhs);
        MirLocalId tmp = mir_alloc_temp(b, ty);
        MirRvalue rval;
        rval.kind = MIR_RVAL_BINARY;
        rval.as.binary.op = map_bin_op(expr->as.binary.op);
        rval.as.binary.lhs = lhs;
        rval.as.binary.rhs = rhs;
        emit_assign(b, tmp, rval, expr->span);
        return make_copy_op(tmp);
    }
    case AST_EXPR_CALL: {
        bool is_some = false;
        if (sema_expr_option_ctor(b->sema, expr, &is_some)) {
            MirOperand *args = ARENA_NEW_ARRAY(b->arena, MirOperand, 1);
            args[0] = lower_expr(b, expr->as.call.args[0]);
            MirLocalId tmp = mir_alloc_temp(b, ty);
            MirRvalue rval;
            memset(&rval, 0, sizeof(rval));
            rval.kind = MIR_RVAL_AGGREGATE;
            rval.as.aggregate.kind = MIR_AGGR_OPTION;
            rval.as.aggregate.type = ty;
            rval.as.aggregate.tag = is_some ? 1 : 0;
            rval.as.aggregate.fields = args;
            rval.as.aggregate.field_count = 1;
            emit_assign(b, tmp, rval, expr->span);
            return make_use_op(b, tmp, ty);
        }

        bool is_ok = false;
        if (sema_expr_result_ctor(b->sema, expr, &is_ok)) {
            MirOperand *args = ARENA_NEW_ARRAY(b->arena, MirOperand, 1);
            args[0] = lower_expr(b, expr->as.call.args[0]);
            MirLocalId tmp = mir_alloc_temp(b, ty);
            MirRvalue rval;
            memset(&rval, 0, sizeof(rval));
            rval.kind = MIR_RVAL_AGGREGATE;
            rval.as.aggregate.kind = MIR_AGGR_RESULT;
            rval.as.aggregate.type = ty;
            rval.as.aggregate.tag = is_ok ? 0 : 1;
            rval.as.aggregate.fields = args;
            rval.as.aggregate.field_count = 1;
            emit_assign(b, tmp, rval, expr->span);
            return make_use_op(b, tmp, ty);
        }

        uint32_t enum_id = 0;
        uint32_t tag = 0;
        if (sema_expr_variant(b->sema, expr, &enum_id, &tag)) {
            size_t argc = expr->as.call.arg_count;
            MirOperand *args = NULL;
            if (argc > 0) {
                args = ARENA_NEW_ARRAY(b->arena, MirOperand, argc);
                for (size_t i = 0; i < argc; i++) {
                    args[i] = lower_expr(b, expr->as.call.args[i]);
                }
            }
            MirLocalId tmp = mir_alloc_temp(b, ty);
            MirRvalue rval;
            memset(&rval, 0, sizeof(rval));
            rval.kind = MIR_RVAL_AGGREGATE;
            rval.as.aggregate.kind = MIR_AGGR_ENUM;
            rval.as.aggregate.type = ty;
            rval.as.aggregate.def_id = enum_id;
            rval.as.aggregate.tag = tag;
            rval.as.aggregate.fields = args;
            rval.as.aggregate.field_count = argc;
            emit_assign(b, tmp, rval, expr->span);
            return make_use_op(b, tmp, ty);
        }

        bool take_auto_deref = false;
        if (sema_expr_option_take(b->sema, expr, &take_auto_deref)) {
            const AstExpr *base = expr->as.call.callee->as.field.base;
            MirLocalId ref_loc = 0;
            if (take_auto_deref) {
                MirOperand rop = lower_expr(b, base);
                TypeId rty = sema_expr_type(b->sema, base);
                ref_loc = mir_alloc_temp(b, rty);
                emit_assign_op(b, ref_loc, rop, base->span);
            } else {
                MirPlace bp = lower_place(b, base);
                TypeId rty = TYPE_ERROR;
                /* Borrow base mutably so borrowck checks mutability/aliasing */
                for (size_t i = 0; i < b->sema->type_count; i++) {
                    if (b->sema->types[i].kind == TY_REF &&
                        b->sema->types[i].ref_is_mut &&
                        b->sema->types[i].ref_inner == ty) {
                        rty = (TypeId)i;
                        break;
                    }
                }
                if (rty == TYPE_ERROR) {
                    /* Synthesize local type directly via TY_PTR/TY_REF in
                     * codegen using opt_type; store opt_type in ref_local if
                     * needed — wait, always emit `&mut` ref type in codegen! */
                    rty = ty;
                }
                ref_loc = mir_alloc_temp(b, rty);
                MirRvalue rrv;
                memset(&rrv, 0, sizeof(rrv));
                rrv.kind = MIR_RVAL_REF;
                rrv.as.ref.is_mut = true;
                rrv.as.ref.place = bp;
                emit_assign(b, ref_loc, rrv, expr->span);
            }
            MirLocalId dest = mir_alloc_temp(b, ty);
            MirRvalue trv;
            memset(&trv, 0, sizeof(trv));
            trv.kind = MIR_RVAL_OPTION_TAKE;
            trv.as.opt_take.ref_local = ref_loc;
            trv.as.opt_take.opt_type = ty;
            emit_assign(b, dest, trv, expr->span);
            return make_use_op(b, dest, ty);
        }

        uint32_t ptr_op = 0;
        if (sema_expr_ptr_builtin(b->sema, expr, &ptr_op)) {
            const AstExpr *base = expr->as.call.callee->as.field.base;
            TypeId base_ty = sema_expr_type(b->sema, base);
            const Type *bt = sema_get_type(b->sema, base_ty);
            TypeId elem_ty =
                (bt != NULL && bt->kind == TY_PTR) ? bt->ptr_pointee : TYPE_U8;
            MirOperand ptr_val = lower_expr(b, base);
            if (ptr_op == 4) {
                /* ptr.read() -> T */
                MirLocalId tmp = mir_alloc_temp(b, ty);
                MirRvalue rv;
                memset(&rv, 0, sizeof(rv));
                rv.kind = MIR_RVAL_PTR_READ;
                rv.as.ptr_read.ptr = ptr_val;
                rv.as.ptr_read.elem_type = elem_ty;
                emit_assign(b, tmp, rv, expr->span);
                return make_use_op(b, tmp, ty);
            }
            if (ptr_op == 5) {
                /* ptr.write(val) -> () */
                MirOperand val_op = lower_expr(b, expr->as.call.args[0]);
                MirStmt st;
                memset(&st, 0, sizeof(st));
                st.kind = MIR_STMT_PTR_WRITE;
                st.span = expr->span;
                st.ptr_write.ptr = ptr_val;
                st.ptr_write.val = val_op;
                st.ptr_write.elem_type = elem_ty;
                emit_stmt(b, st);
                return make_unit_const();
            }
            if (ptr_op == 6) {
                /* ptr.drop_in_place() -> () */
                MirStmt st;
                memset(&st, 0, sizeof(st));
                st.kind = MIR_STMT_DROP_IN_PLACE;
                st.span = expr->span;
                st.drop_in_place.ptr = ptr_val;
                st.drop_in_place.ptr_type = base_ty;
                st.drop_in_place.elem_type = elem_ty;
                emit_stmt(b, st);
                return make_unit_const();
            }
            MirOperand arg_val = lower_expr(b, expr->as.call.args[0]);
            MirLocalId tmp = mir_alloc_temp(b, ty);
            MirRvalue rv;
            memset(&rv, 0, sizeof(rv));
            if (ptr_op == 0 || ptr_op == 1) {
                rv.kind = MIR_RVAL_PTR_OFFSET;
                rv.as.ptr_offset.ptr = ptr_val;
                rv.as.ptr_offset.offset = arg_val;
                rv.as.ptr_offset.elem_type = elem_ty;
                rv.as.ptr_offset.is_sub = (ptr_op == 1);
            } else {
                rv.kind = MIR_RVAL_SLICE_FROM_RAW;
                rv.as.slice_from_raw.ptr = ptr_val;
                rv.as.slice_from_raw.len = arg_val;
                rv.as.slice_from_raw.elem_type = elem_ty;
                rv.as.slice_from_raw.dst_is_mut = (ptr_op == 3);
            }
            emit_assign(b, tmp, rv, expr->span);
            return make_use_op(b, tmp, ty);
        }

        uint32_t slice_op = 0;
        bool slice_is_slice = false;
        if (sema_expr_slice_builtin(b->sema, expr, &slice_op,
                                    &slice_is_slice)) {
            const AstExpr *base = expr->as.call.callee->as.field.base;
            TypeId base_ty = sema_expr_type(b->sema, base);
            const Type *bt = sema_get_type(b->sema, base_ty);
            if (slice_op == 0 || slice_op == 3) {
                /* .len() or .is_empty() */
                MirOperand len_op;
                if (slice_is_slice) {
                    MirPlace bp = lower_place(b, base);
                    MirLocalId ltmp = mir_alloc_temp(b, TYPE_USIZE);
                    MirRvalue lrv;
                    memset(&lrv, 0, sizeof(lrv));
                    lrv.kind = MIR_RVAL_SLICE_LEN;
                    lrv.as.slice_len.operand = make_copy_place_op(bp);
                    emit_assign(b, ltmp, lrv, expr->span);
                    len_op = make_copy_op(ltmp);
                } else {
                    const Type *at = bt;
                    if (bt != NULL && bt->kind == TY_REF) {
                        at = sema_get_type(b->sema, bt->ref_inner);
                    }
                    uint64_t alen =
                        (at != NULL && at->kind == TY_ARRAY) ? at->array_len : 0;
                    len_op = make_int_const((int64_t)alen, TYPE_USIZE);
                }
                if (slice_op == 0) {
                    return len_op;
                }
                MirLocalId btmp = mir_alloc_temp(b, TYPE_BOOL);
                MirRvalue brv;
                memset(&brv, 0, sizeof(brv));
                brv.kind = MIR_RVAL_BINARY;
                brv.as.binary.op = MIR_BIN_EQ;
                brv.as.binary.lhs = len_op;
                brv.as.binary.rhs = make_int_const(0, TYPE_USIZE);
                emit_assign(b, btmp, brv, expr->span);
                return make_copy_op(btmp);
            }
            /* .as_ptr() or .as_mut_ptr() */
            MirPlace bp = lower_place(b, base);
            TypeId elem_ty = TYPE_ERROR;
            if (slice_is_slice) {
                const Type *sin = (bt != NULL && bt->kind == TY_REF)
                                      ? sema_get_type(b->sema, bt->ref_inner)
                                      : NULL;
                elem_ty = (sin != NULL) ? sin->slice_elem : TYPE_ERROR;
            } else {
                const Type *at = bt;
                if (bt != NULL && bt->kind == TY_REF) {
                    MirProj dp;
                    memset(&dp, 0, sizeof(dp));
                    dp.kind = MIR_PROJ_DEREF;
                    dp.field_type = bt->ref_inner;
                    bp = place_append_proj(b, bp, dp);
                    at = sema_get_type(b->sema, bt->ref_inner);
                }
                elem_ty = (at != NULL && at->kind == TY_ARRAY) ? at->array_elem
                                                               : TYPE_ERROR;
            }
            MirLocalId ptmp = mir_alloc_temp(b, ty);
            MirRvalue prv;
            memset(&prv, 0, sizeof(prv));
            prv.kind = MIR_RVAL_SLICE_PTR;
            prv.as.slice_ptr.place = bp;
            prv.as.slice_ptr.is_slice = slice_is_slice;
            prv.as.slice_ptr.is_mut = (slice_op == 2);
            prv.as.slice_ptr.elem_type = elem_ty;
            emit_assign(b, ptmp, prv, expr->span);
            return make_copy_op(ptmp);
        }

        uint32_t dyn_trait_id = 0;
        uint32_t dyn_method_idx = 0;
        if (sema_expr_dyn_call(b->sema, expr, &dyn_trait_id, &dyn_method_idx)) {
            const SemaTrait *tr = sema_get_trait(b->sema, dyn_trait_id);
            const SemaTraitMethod *tm = &tr->methods[dyn_method_idx];
            const AstExpr *base = expr->as.call.callee->as.field.base;

            /* Reborrow &mut dyn Trait / &dyn Trait receiver without moving it */
            MirOperand recv_op;
            if (base->kind == AST_EXPR_IDENT || base->kind == AST_EXPR_FIELD ||
                base->kind == AST_EXPR_INDEX) {
                MirPlace bp = lower_place(b, base);
                recv_op = make_copy_place_op(bp);
            } else {
                recv_op = lower_expr(b, base);
            }

            size_t argc = expr->as.call.arg_count;
            MirOperand *args = NULL;
            if (argc > 0) {
                args = ARENA_NEW_ARRAY(b->arena, MirOperand, argc);
                for (size_t i = 0; i < argc; i++) {
                    args[i] = lower_expr(b, expr->as.call.args[i]);
                }
            }

            MirLocalId dest = mir_alloc_temp(b, tm->ret_type);
            MirBlockId next_bb = mir_new_block(b);
            MirTerminator t;
            memset(&t, 0, sizeof(t));
            t.kind = MIR_TERM_CALL_DYN;
            t.span = expr->span;
            t.as.call_dyn.trait_id = dyn_trait_id;
            t.as.call_dyn.method_idx = dyn_method_idx;
            t.as.call_dyn.method_name = tm->name;
            t.as.call_dyn.receiver = recv_op;
            t.as.call_dyn.args = args;
            t.as.call_dyn.arg_count = argc;
            t.as.call_dyn.dest = make_local_place(dest);
            t.as.call_dyn.target = next_bb;
            set_term(b, t);

            b->cur_bb = next_bb;
            return make_use_op(b, dest, tm->ret_type);
        }

        uint32_t meth_fn_id = 0;
        uint32_t self_mode = 0;
        if (sema_expr_method_call(b->sema, expr, &meth_fn_id, &self_mode)) {
            const SemaFn *callee_fn = &b->sema->fns[meth_fn_id];
            const AstExpr *base = expr->as.call.callee->as.field.base;
            size_t argc = 1 + expr->as.call.arg_count;
            MirOperand *args = ARENA_NEW_ARRAY(b->arena, MirOperand, argc);

            if (self_mode == 0) {
                const Type *p0 =
                    sema_get_type(b->sema, callee_fn->param_types[0]);
                if (p0 != NULL && p0->kind == TY_REF && p0->ref_is_mut &&
                    (base->kind == AST_EXPR_IDENT ||
                     base->kind == AST_EXPR_FIELD ||
                     base->kind == AST_EXPR_INDEX ||
                     (base->kind == AST_EXPR_UNARY &&
                      base->as.unary.op == AST_UN_DEREF))) {
                    /* Reborrow &mut T receiver as &mut (*base) without moving it */
                    MirPlace bp = lower_place(b, base);
                    MirProj dp;
                    memset(&dp, 0, sizeof(dp));
                    dp.kind = MIR_PROJ_DEREF;
                    dp.field_type = p0->ref_inner;
                    bp = place_append_proj(b, bp, dp);
                    MirLocalId ref_tmp =
                        mir_alloc_temp(b, callee_fn->param_types[0]);
                    MirRvalue rrv;
                    memset(&rrv, 0, sizeof(rrv));
                    rrv.kind = MIR_RVAL_REF;
                    rrv.as.ref.is_mut = true;
                    rrv.as.ref.place = bp;
                    emit_assign(b, ref_tmp, rrv, base->span);
                    args[0] =
                        make_use_op(b, ref_tmp, callee_fn->param_types[0]);
                } else {
                    args[0] = lower_expr(b, base);
                }
            } else if (self_mode == 1 || self_mode == 2) {
                MirPlace bp = lower_place(b, base);
                MirLocalId ref_tmp =
                    mir_alloc_temp(b, callee_fn->param_types[0]);
                MirRvalue rrv;
                memset(&rrv, 0, sizeof(rrv));
                rrv.kind = MIR_RVAL_REF;
                rrv.as.ref.is_mut = (self_mode == 2);
                rrv.as.ref.place = bp;
                emit_assign(b, ref_tmp, rrv, base->span);
                args[0] = make_use_op(b, ref_tmp, callee_fn->param_types[0]);
            } else {
                /* Reborrow &mut T as &T */
                MirPlace bp = lower_place(b, base);
                TypeId base_ty = sema_expr_type(b->sema, base);
                const Type *bt = sema_get_type(b->sema, base_ty);
                MirProj dp;
                memset(&dp, 0, sizeof(dp));
                dp.kind = MIR_PROJ_DEREF;
                dp.field_type = (bt != NULL && bt->kind == TY_REF)
                                    ? bt->ref_inner
                                    : TYPE_ERROR;
                bp = place_append_proj(b, bp, dp);
                MirLocalId ref_tmp =
                    mir_alloc_temp(b, callee_fn->param_types[0]);
                MirRvalue rrv;
                memset(&rrv, 0, sizeof(rrv));
                rrv.kind = MIR_RVAL_REF;
                rrv.as.ref.is_mut = false;
                rrv.as.ref.place = bp;
                emit_assign(b, ref_tmp, rrv, base->span);
                args[0] = make_use_op(b, ref_tmp, callee_fn->param_types[0]);
            }

            for (size_t i = 0; i < expr->as.call.arg_count; i++) {
                args[i + 1] = lower_expr(b, expr->as.call.args[i]);
            }

            MirLocalId dest = mir_alloc_temp(b, callee_fn->ret_type);
            MirBlockId next_bb = mir_new_block(b);
            MirTerminator t;
            t.kind = MIR_TERM_CALL;
            t.span = expr->span;
            t.as.call.callee_fn_id = meth_fn_id;
            t.as.call.callee_name = callee_fn->name;
            t.as.call.args = args;
            t.as.call.arg_count = argc;
            t.as.call.dest = make_local_place(dest);
            t.as.call.target = next_bb;
            set_term(b, t);

            b->cur_bb = next_bb;
            return make_use_op(b, dest, callee_fn->ret_type);
        }

        if (sema_expr_indirect_call(b->sema, expr)) {
            MirOperand callee_op = lower_expr(b, expr->as.call.callee);
            size_t argc = expr->as.call.arg_count;
            MirOperand *args = NULL;
            if (argc > 0) {
                args = ARENA_NEW_ARRAY(b->arena, MirOperand, argc);
                for (size_t i = 0; i < argc; i++) {
                    args[i] = lower_expr(b, expr->as.call.args[i]);
                }
            }
            MirLocalId dest = mir_alloc_temp(b, ty);
            MirBlockId next_bb = mir_new_block(b);
            MirTerminator t;
            memset(&t, 0, sizeof(t));
            t.kind = MIR_TERM_CALL_INDIRECT;
            t.span = expr->span;
            t.as.call_indirect.callee = callee_op;
            t.as.call_indirect.ret_type = ty;
            t.as.call_indirect.args = args;
            t.as.call_indirect.arg_count = argc;
            t.as.call_indirect.dest = make_local_place(dest);
            t.as.call_indirect.target = next_bb;
            set_term(b, t);

            b->cur_bb = next_bb;
            return make_use_op(b, dest, ty);
        }

        uint32_t callee_id = 0;
        (void)sema_expr_fn(b->sema, expr, &callee_id);
        const SemaFn *callee_fn = &b->sema->fns[callee_id];

        size_t argc = expr->as.call.arg_count;
        MirOperand *args = NULL;
        if (argc > 0) {
            args = ARENA_NEW_ARRAY(b->arena, MirOperand, argc);
            for (size_t i = 0; i < argc; i++) {
                args[i] = lower_expr(b, expr->as.call.args[i]);
            }
        }

        MirLocalId dest = mir_alloc_temp(b, callee_fn->ret_type);
        MirBlockId next_bb = mir_new_block(b);

        MirTerminator t;
        t.kind = MIR_TERM_CALL;
        t.span = expr->span;
        t.as.call.callee_fn_id = callee_id;
        t.as.call.callee_name = callee_fn->name;
        t.as.call.args = args;
        t.as.call.arg_count = argc;
        t.as.call.dest = make_local_place(dest);
        t.as.call.target = next_bb;
        set_term(b, t);

        b->cur_bb = next_bb;
        return make_use_op(b, dest, callee_fn->ret_type);
    }
    case AST_EXPR_MATCH:
        return lower_match_expr(b, expr);
    case AST_EXPR_TRY:
        return lower_try_expr(b, expr);
    case AST_EXPR_COMPTIME_BLOCK:
    case AST_EXPR_ANON_STRUCT:
    case AST_EXPR_TYPE_LIT:
        return make_unit_const();
    case AST_EXPR_STATIC_REF: {
        MirOperand val_op = lower_expr(b, expr->as.static_ref.value);
        MirConst init_const;
        memset(&init_const, 0, sizeof(init_const));
        if (val_op.kind == MIR_OP_CONST) {
            init_const = val_op.as.constant;
        } else {
            init_const.kind = MIR_CONST_UNIT;
            init_const.type = TYPE_UNIT;
        }
        TypeId inner_ty = sema_expr_type(b->sema, expr->as.static_ref.value);
        MirModule *mod = b->mod;
        uint32_t sid = expr->as.static_ref.rodata_id;
        bool exists = false;
        for (size_t i = 0; i < mod->static_count; i++) {
            if (mod->statics[i].id == sid) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            if (mod->static_count == mod->static_cap) {
                size_t ncap = mod->static_cap == 0 ? 8 : mod->static_cap * 2;
                MirStatic *next = ARENA_NEW_ARRAY(b->arena, MirStatic, ncap);
                if (next != NULL) {
                    if (mod->static_count > 0) {
                        memcpy(next, mod->statics,
                               mod->static_count * sizeof(MirStatic));
                    }
                    mod->statics = next;
                    mod->static_cap = ncap;
                }
            }
            if (mod->static_count < mod->static_cap) {
                mod->statics[mod->static_count].id = sid;
                mod->statics[mod->static_count].name = SYM_INVALID;
                mod->statics[mod->static_count].type = inner_ty;
                mod->statics[mod->static_count].init = init_const;
                mod->static_count++;
            }
        }
        MirOperand op;
        memset(&op, 0, sizeof(op));
        op.kind = MIR_OP_CONST;
        op.as.constant.kind = MIR_CONST_STATIC_REF;
        op.as.constant.type = ty;
        op.as.constant.as.rodata_id = sid;
        return op;
    }
    case AST_EXPR_SLICE: {
        bool dst_is_mut = false;
        bool base_is_slice = false;
        (void)sema_expr_subslice(b->sema, expr, &dst_is_mut, &base_is_slice);
        TypeId base_ty = sema_expr_type(b->sema, expr->as.slice.base);
        const Type *bt = sema_get_type(b->sema, base_ty);
        MirPlace bp = lower_place(b, expr->as.slice.base);
        uint64_t arr_len = 0;
        TypeId elem_ty = TYPE_ERROR;
        if (base_is_slice) {
            const Type *sin = (bt != NULL && bt->kind == TY_REF)
                                  ? sema_get_type(b->sema, bt->ref_inner)
                                  : NULL;
            elem_ty = (sin != NULL) ? sin->slice_elem : TYPE_ERROR;
        } else {
            const Type *at = bt;
            if (bt != NULL && bt->kind == TY_REF) {
                MirProj dp;
                memset(&dp, 0, sizeof(dp));
                dp.kind = MIR_PROJ_DEREF;
                dp.field_type = bt->ref_inner;
                bp = place_append_proj(b, bp, dp);
                at = sema_get_type(b->sema, bt->ref_inner);
            }
            if (at != NULL && at->kind == TY_ARRAY) {
                arr_len = at->array_len;
                elem_ty = at->array_elem;
            }
        }
        MirOperand start_op =
            (expr->as.slice.start != NULL)
                ? lower_expr(b, expr->as.slice.start)
                : make_int_const(0, TYPE_USIZE);
        bool has_end = (expr->as.slice.end != NULL);
        MirOperand end_op = has_end ? lower_expr(b, expr->as.slice.end)
                                    : make_int_const(0, TYPE_USIZE);
        MirLocalId tmp = mir_alloc_temp(b, ty);
        MirRvalue srv;
        memset(&srv, 0, sizeof(srv));
        srv.kind = MIR_RVAL_SUBSLICE;
        srv.as.subslice.base = bp;
        srv.as.subslice.base_is_slice = base_is_slice;
        srv.as.subslice.dst_is_mut = dst_is_mut;
        srv.as.subslice.elem_type = elem_ty;
        srv.as.subslice.array_len = arr_len;
        srv.as.subslice.start = start_op;
        srv.as.subslice.end = end_op;
        srv.as.subslice.has_end = has_end;
        emit_assign(b, tmp, srv, expr->span);
        return make_use_op(b, tmp, ty);
    }
    case AST_EXPR_CAST: {
        TypeId src_ty = sema_expr_type(b->sema, expr->as.cast.expr);
        MirOperand src_op = lower_expr(b, expr->as.cast.expr);
        MirLocalId tmp = mir_alloc_temp(b, ty);
        MirRvalue rv;
        memset(&rv, 0, sizeof(rv));
        rv.kind = MIR_RVAL_CAST;
        rv.as.cast.operand = src_op;
        rv.as.cast.src_type = src_ty;
        rv.as.cast.dst_type = ty;
        emit_assign(b, tmp, rv, expr->span);
        return make_use_op(b, tmp, ty);
    }
    case AST_EXPR_UNSAFE_BLOCK: {
        const AstBlock *blk = expr->as.unsafe_block;
        if (blk == NULL) {
            return make_unit_const();
        }
        bool has_val = (ty != TYPE_UNIT && ty != TYPE_ERROR);
        MirLocalId res_local = 0;
        scope_push(b);
        for (size_t s = 0; s < blk->stmt_count; s++) {
            if (block_is_terminated(b, b->cur_bb)) {
                break;
            }
            lower_stmt(b, blk->stmts[s]);
        }
        if (!block_is_terminated(b, b->cur_bb) && blk->tail_expr != NULL) {
            MirOperand v = lower_expr(b, blk->tail_expr);
            if (!block_is_terminated(b, b->cur_bb)) {
                if (has_val) {
                    res_local = mir_alloc_temp(b, ty);
                    emit_assign_op(b, res_local, v, blk->tail_expr->span);
                } else {
                    drop_discarded_temp(b, v, blk->tail_expr->span);
                }
            }
        }
        if (!block_is_terminated(b, b->cur_bb)) {
            emit_drops_for_scope(b, b->scope, blk->span);
        }
        scope_pop(b);
        return (has_val && res_local != 0) ? make_use_op(b, res_local, ty)
                                           : make_unit_const();
    }
    }
    return make_unit_const();
}

static MirOperand lower_expr(MirBuilder *b, const AstExpr *expr) {
    if (expr == NULL || b->walk_depth >= MIR_MAX_DEPTH) {
        return make_unit_const();
    }
    b->walk_depth++;
    MirOperand op = lower_expr_inner(b, expr);
    b->walk_depth--;
    TypeId dst_ty = TYPE_ERROR;
    uint32_t trait_id = 0;
    TypeId src_inner = TYPE_ERROR;
    if (sema_expr_unsize(b->sema, expr, &dst_ty, &trait_id, &src_inner)) {
        const Type *dt = sema_get_type(b->sema, dst_ty);
        bool dst_is_mut = (dt != NULL && dt->kind == TY_REF && dt->ref_is_mut);
        const Type *din = (dt != NULL && dt->kind == TY_REF)
                              ? sema_get_type(b->sema, dt->ref_inner)
                              : NULL;
        MirLocalId fat = mir_alloc_temp(b, dst_ty);
        if (din != NULL && din->kind == TY_SLICE) {
            const Type *sin = sema_get_type(b->sema, src_inner);
            MirRvalue srv;
            memset(&srv, 0, sizeof(srv));
            srv.kind = MIR_RVAL_SLICE_FROM_ARRAY;
            srv.as.slice_unsize.src = op;
            srv.as.slice_unsize.elem_type = din->slice_elem;
            srv.as.slice_unsize.dst_is_mut = dst_is_mut;
            if (sin != NULL && sin->kind == TY_SLICE) {
                srv.as.slice_unsize.from_slice = true;
                srv.as.slice_unsize.array_len = 0;
            } else {
                srv.as.slice_unsize.from_slice = false;
                srv.as.slice_unsize.array_len =
                    (sin != NULL && sin->kind == TY_ARRAY) ? sin->array_len : 0;
            }
            emit_assign(b, fat, srv, expr->span);
            return make_use_op(b, fat, dst_ty);
        }
        MirRvalue urv;
        memset(&urv, 0, sizeof(urv));
        urv.kind = MIR_RVAL_UNSIZE;
        urv.as.unsize.src = op;
        urv.as.unsize.src_inner = src_inner;
        urv.as.unsize.trait_id = trait_id;
        urv.as.unsize.dst_is_mut = dst_is_mut;
        emit_assign(b, fat, urv, expr->span);
        return make_use_op(b, fat, dst_ty);
    }
    return op;
}

static void lower_block(MirBuilder *b, const AstBlock *block,
                        bool is_fn_body_block);

static void lower_stmt(MirBuilder *b, const AstStmt *stmt) {
    if (stmt == NULL || block_is_terminated(b, b->cur_bb)) {
        return;
    }

    switch (stmt->kind) {
    case AST_STMT_LET:
    case AST_STMT_VAR: {
        uint32_t var_id = 0;
        (void)sema_stmt_var(b->sema, stmt, &var_id);
        bool is_wildcard =
            (stmt->as.binding.name != SYM_INVALID &&
             strcmp(interner_cstr(b->interner, stmt->as.binding.name), "_") ==
                 0);
        if (stmt->as.binding.init == NULL) {
            if (is_wildcard) {
                MirLocalId loc = var_id + 1;
                if (loc < b->fn->local_count) {
                    b->fn->locals[loc].scope_depth = b->scope_depth;
                    emit_storage_live(b, loc, stmt->span);
                    emit_storage_dead(b, loc, stmt->span);
                }
            } else {
                scope_register_local(b, var_id + 1, stmt->span);
            }
            break;
        }
        MirOperand init = lower_expr(b, stmt->as.binding.init);
        if (!block_is_terminated(b, b->cur_bb)) {
            if (is_wildcard) {
                MirLocalId loc = var_id + 1;
                if (loc < b->fn->local_count) {
                    b->fn->locals[loc].scope_depth = b->scope_depth;
                    emit_storage_live(b, loc, stmt->span);
                    emit_assign_op(b, loc, init, stmt->span);
                    if (sema_type_needs_drop(b->sema,
                                             b->fn->locals[loc].type)) {
                        emit_scope_drop(b, loc, stmt->span);
                    }
                    emit_storage_dead(b, loc, stmt->span);
                }
            } else {
                scope_register_local(b, var_id + 1, stmt->span);
                emit_assign_op(b, var_id + 1, init, stmt->span);
            }
        }
        break;
    }
    case AST_STMT_ASSIGN: {
        MirPlace lhs = lower_place(b, stmt->as.assign.target);
        MirOperand val = lower_expr(b, stmt->as.assign.value);
        if (!block_is_terminated(b, b->cur_bb)) {
            bool drop_old =
                (lhs.proj_count == 0 && lhs.local < b->fn->local_count &&
                 sema_type_needs_drop(b->sema, b->fn->locals[lhs.local].type));
            if (drop_old) {
                emit_scope_drop(b, lhs.local, stmt->span);
            }
            emit_assign_place_op(b, lhs, val, stmt->span);
        }
        break;
    }
    case AST_STMT_IF: {
        MirOperand cond = lower_expr(b, stmt->as.if_stmt.cond);
        bool has_else = (stmt->as.if_stmt.else_if != NULL ||
                         stmt->as.if_stmt.else_block != NULL);

        MirBlockId then_bb = mir_new_block(b);
        if (has_else) {
            MirBlockId else_bb = mir_new_block(b);
            emit_switch(b, cond, then_bb, else_bb, stmt->span);

            b->cur_bb = then_bb;
            lower_block(b, stmt->as.if_stmt.then_block, false);
            MirBlockId then_end = b->cur_bb;
            bool then_open = !block_is_terminated(b, then_end);

            b->cur_bb = else_bb;
            if (stmt->as.if_stmt.else_if != NULL) {
                lower_stmt(b, stmt->as.if_stmt.else_if);
            } else {
                lower_block(b, stmt->as.if_stmt.else_block, false);
            }
            MirBlockId else_end = b->cur_bb;
            bool else_open = !block_is_terminated(b, else_end);

            if (then_open || else_open) {
                MirBlockId join_bb = mir_new_block(b);
                if (then_open) {
                    emit_goto_on(b, then_end, join_bb, stmt->span);
                }
                if (else_open) {
                    emit_goto_on(b, else_end, join_bb, stmt->span);
                }
                b->cur_bb = join_bb;
            }
        } else {
            MirBlockId join_bb = mir_new_block(b);
            emit_switch(b, cond, then_bb, join_bb, stmt->span);

            b->cur_bb = then_bb;
            lower_block(b, stmt->as.if_stmt.then_block, false);
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_goto_on(b, b->cur_bb, join_bb, stmt->span);
            }
            b->cur_bb = join_bb;
        }
        break;
    }
    case AST_STMT_IF_LET: {
        TypeId scrut_ty = sema_expr_type(b->sema, stmt->as.if_let_stmt.expr);
        MirOperand scrut_op = lower_expr(b, stmt->as.if_let_stmt.expr);
        MirLocalId scrut_local = mir_alloc_temp(b, scrut_ty);
        const Type *scrut_t = sema_get_type(b->sema, scrut_ty);
        bool scrut_is_ref = (scrut_t != NULL && scrut_t->kind == TY_REF);

        scope_push(b);
        if (scrut_is_ref) {
            scope_register_local(b, scrut_local, stmt->as.if_let_stmt.expr->span);
            emit_assign_op(b, scrut_local, scrut_op,
                           stmt->as.if_let_stmt.expr->span);
        } else {
            emit_assign_op(b, scrut_local, scrut_op,
                           stmt->as.if_let_stmt.expr->span);
            scope_register_droppable(b, scrut_local,
                                     stmt->as.if_let_stmt.expr->span);
        }

        bool has_else = (stmt->as.if_let_stmt.else_if != NULL ||
                         stmt->as.if_let_stmt.else_block != NULL);
        bool scrut_cleanup =
            sema_type_needs_drop(b->sema, scrut_ty) || scrut_is_ref;
        MirBlockId then_bb = mir_new_block(b);

        if (has_else) {
            MirBlockId else_bb = mir_new_block(b);
            if (pat_is_irrefutable(stmt->as.if_let_stmt.pat)) {
                emit_goto_on(b, b->cur_bb, then_bb, stmt->span);
            } else {
                MirOperand discr =
                    lower_discriminant(b, scrut_local, scrut_ty, stmt->span);
                lower_pat_test(b, stmt->as.if_let_stmt.pat, discr, then_bb,
                               else_bb, stmt->span);
            }

            b->cur_bb = then_bb;
            scope_push(b);
            lower_pat_bindings(b, stmt->as.if_let_stmt.pat, scrut_local,
                               scrut_ty);
            lower_block(b, stmt->as.if_let_stmt.then_block, false);
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_drops_for_scope(b, b->scope, stmt->span);
            }
            scope_pop(b);
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_drops_for_scope(b, b->scope, stmt->span);
            }
            MirBlockId then_end = b->cur_bb;
            bool then_open = !block_is_terminated(b, then_end);

            b->cur_bb = else_bb;
            if (stmt->as.if_let_stmt.else_if != NULL) {
                lower_stmt(b, stmt->as.if_let_stmt.else_if);
            } else {
                lower_block(b, stmt->as.if_let_stmt.else_block, false);
            }
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_drops_for_scope(b, b->scope, stmt->span);
            }
            MirBlockId else_end = b->cur_bb;
            bool else_open = !block_is_terminated(b, else_end);

            scope_pop(b);

            if (then_open || else_open) {
                MirBlockId join_bb = mir_new_block(b);
                if (then_open) {
                    emit_goto_on(b, then_end, join_bb, stmt->span);
                }
                if (else_open) {
                    emit_goto_on(b, else_end, join_bb, stmt->span);
                }
                b->cur_bb = join_bb;
            }
        } else {
            MirBlockId join_bb = mir_new_block(b);
            MirBlockId false_bb = scrut_cleanup ? mir_new_block(b) : join_bb;
            if (pat_is_irrefutable(stmt->as.if_let_stmt.pat)) {
                emit_goto_on(b, b->cur_bb, then_bb, stmt->span);
            } else {
                MirOperand discr =
                    lower_discriminant(b, scrut_local, scrut_ty, stmt->span);
                lower_pat_test(b, stmt->as.if_let_stmt.pat, discr, then_bb,
                               false_bb, stmt->span);
            }

            b->cur_bb = then_bb;
            scope_push(b);
            lower_pat_bindings(b, stmt->as.if_let_stmt.pat, scrut_local,
                               scrut_ty);
            lower_block(b, stmt->as.if_let_stmt.then_block, false);
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_drops_for_scope(b, b->scope, stmt->span);
            }
            scope_pop(b);
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_drops_for_scope(b, b->scope, stmt->span);
                emit_goto_on(b, b->cur_bb, join_bb, stmt->span);
            }

            if (scrut_cleanup) {
                b->cur_bb = false_bb;
                emit_drops_for_scope(b, b->scope, stmt->span);
                emit_goto_on(b, b->cur_bb, join_bb, stmt->span);
            }

            scope_pop(b);
            b->cur_bb = join_bb;
        }
        break;
    }
    case AST_STMT_WHILE: {
        MirBlockId header_bb = mir_new_block(b);
        MirBlockId body_bb = mir_new_block(b);
        MirBlockId exit_bb = mir_new_block(b);

        emit_goto_on(b, b->cur_bb, header_bb, stmt->span);

        b->cur_bb = header_bb;
        MirOperand cond = lower_expr(b, stmt->as.while_stmt.cond);
        emit_switch(b, cond, body_bb, exit_bb, stmt->span);

        b->cur_bb = body_bb;
        MirLoopTarget lt;
        lt.parent = b->loop;
        lt.break_bb = exit_bb;
        lt.continue_bb = header_bb;
        lt.outer_scope = b->scope;
        b->loop = &lt;

        lower_block(b, stmt->as.while_stmt.body, false);

        b->loop = lt.parent;
        if (!block_is_terminated(b, b->cur_bb)) {
            emit_goto_on(b, b->cur_bb, header_bb, stmt->span);
        }

        b->cur_bb = exit_bb;
        break;
    }
    case AST_STMT_FOR: {
        uint32_t var_id = 0;
        (void)sema_stmt_var(b->sema, stmt, &var_id);
        MirLocalId var_local = var_id + 1;

        if (stmt->as.for_stmt.is_range) {
            TypeId elem_ty =
                sema_expr_type(b->sema, stmt->as.for_stmt.start_expr);
            MirOperand start_op = lower_expr(b, stmt->as.for_stmt.start_expr);
            MirOperand end_op = lower_expr(b, stmt->as.for_stmt.end_expr);
            if (block_is_terminated(b, b->cur_bb)) {
                break;
            }

            MirLocalId idx_local = mir_alloc_temp(b, elem_ty);
            MirLocalId end_local = mir_alloc_temp(b, elem_ty);
            emit_assign_op(b, idx_local, start_op,
                           stmt->as.for_stmt.start_expr->span);
            emit_assign_op(b, end_local, end_op,
                           stmt->as.for_stmt.end_expr->span);

            MirBlockId header_bb = mir_new_block(b);
            MirBlockId body_bb = mir_new_block(b);
            MirBlockId step_bb = mir_new_block(b);
            MirBlockId exit_bb = mir_new_block(b);

            emit_goto_on(b, b->cur_bb, header_bb, stmt->span);

            b->cur_bb = header_bb;
            MirLocalId cond_local = mir_alloc_temp(b, TYPE_BOOL);
            MirRvalue cmp_rv;
            memset(&cmp_rv, 0, sizeof(cmp_rv));
            cmp_rv.kind = MIR_RVAL_BINARY;
            cmp_rv.as.binary.op = MIR_BIN_LT;
            cmp_rv.as.binary.lhs = make_copy_op(idx_local);
            cmp_rv.as.binary.rhs = make_copy_op(end_local);
            emit_assign(b, cond_local, cmp_rv, stmt->span);
            emit_switch(b, make_copy_op(cond_local), body_bb, exit_bb,
                        stmt->span);

            b->cur_bb = body_bb;
            MirLoopTarget lt;
            lt.parent = b->loop;
            lt.break_bb = exit_bb;
            lt.continue_bb = step_bb;
            lt.outer_scope = b->scope;
            b->loop = &lt;

            scope_push(b);
            scope_register_local(b, var_local, stmt->as.for_stmt.var_span);
            emit_assign_op(b, var_local, make_copy_op(idx_local),
                           stmt->as.for_stmt.var_span);
            lower_block(b, stmt->as.for_stmt.body, false);
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_drops_for_scope(b, b->scope, stmt->span);
            }
            scope_pop(b);

            b->loop = lt.parent;
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_goto_on(b, b->cur_bb, step_bb, stmt->span);
            }

            b->cur_bb = step_bb;
            MirRvalue inc_rv;
            memset(&inc_rv, 0, sizeof(inc_rv));
            inc_rv.kind = MIR_RVAL_BINARY;
            inc_rv.as.binary.op = MIR_BIN_ADD;
            inc_rv.as.binary.lhs = make_copy_op(idx_local);
            inc_rv.as.binary.rhs = make_int_const(1, elem_ty);
            emit_assign(b, idx_local, inc_rv, stmt->span);
            emit_goto_on(b, b->cur_bb, header_bb, stmt->span);

            b->cur_bb = exit_bb;
        } else {
            TypeId iter_ty =
                sema_expr_type(b->sema, stmt->as.for_stmt.start_expr);
            const Type *it = sema_get_type(b->sema, iter_ty);
            bool iter_is_ref = (it != NULL && it->kind == TY_REF);
            bool iter_is_mut = iter_is_ref && it->ref_is_mut;
            const Type *inner_t =
                iter_is_ref ? sema_get_type(b->sema, it->ref_inner) : it;
            bool iter_is_slice = (inner_t != NULL && inner_t->kind == TY_SLICE);
            uint64_t arr_len =
                (inner_t != NULL && inner_t->kind == TY_ARRAY)
                    ? inner_t->array_len
                    : 0;
            TypeId elem_ty = TYPE_ERROR;
            if (iter_is_slice) {
                elem_ty = inner_t->slice_elem;
            } else if (inner_t != NULL && inner_t->kind == TY_ARRAY) {
                elem_ty = inner_t->array_elem;
            }
            bool bind_as_ref =
                iter_is_slice
                    ? (iter_is_mut || !sema_type_is_copy(b->sema, elem_ty))
                    : iter_is_ref;

            MirOperand iter_op = lower_expr(b, stmt->as.for_stmt.start_expr);
            if (block_is_terminated(b, b->cur_bb)) {
                break;
            }
            MirLocalId iter_local = mir_alloc_temp(b, iter_ty);

            scope_push(b);
            if (iter_is_ref) {
                scope_register_local(b, iter_local,
                                     stmt->as.for_stmt.start_expr->span);
                emit_assign_op(b, iter_local, iter_op,
                               stmt->as.for_stmt.start_expr->span);
            } else {
                emit_assign_op(b, iter_local, iter_op,
                               stmt->as.for_stmt.start_expr->span);
                scope_register_droppable(b, iter_local,
                                         stmt->as.for_stmt.start_expr->span);
            }

            MirOperand len_op;
            if (iter_is_slice) {
                MirLocalId len_local = mir_alloc_temp(b, TYPE_USIZE);
                MirRvalue lrv;
                memset(&lrv, 0, sizeof(lrv));
                lrv.kind = MIR_RVAL_SLICE_LEN;
                lrv.as.slice_len.operand = make_copy_op(iter_local);
                emit_assign(b, len_local, lrv, stmt->span);
                len_op = make_copy_op(len_local);
            } else {
                len_op = make_int_const((int64_t)arr_len, TYPE_USIZE);
            }

            MirLocalId idx_local = mir_alloc_temp(b, TYPE_USIZE);
            emit_assign_op(b, idx_local, make_int_const(0, TYPE_USIZE),
                           stmt->span);

            MirBlockId header_bb = mir_new_block(b);
            MirBlockId body_bb = mir_new_block(b);
            MirBlockId step_bb = mir_new_block(b);
            MirBlockId exit_bb = mir_new_block(b);

            emit_goto_on(b, b->cur_bb, header_bb, stmt->span);

            b->cur_bb = header_bb;
            MirLocalId cond_local = mir_alloc_temp(b, TYPE_BOOL);
            MirRvalue cmp_rv;
            memset(&cmp_rv, 0, sizeof(cmp_rv));
            cmp_rv.kind = MIR_RVAL_BINARY;
            cmp_rv.as.binary.op = MIR_BIN_LT;
            cmp_rv.as.binary.lhs = make_copy_op(idx_local);
            cmp_rv.as.binary.rhs = len_op;
            emit_assign(b, cond_local, cmp_rv, stmt->span);
            emit_switch(b, make_copy_op(cond_local), body_bb, exit_bb,
                        stmt->span);

            b->cur_bb = body_bb;
            MirLoopTarget lt;
            lt.parent = b->loop;
            lt.break_bb = exit_bb;
            lt.continue_bb = step_bb;
            lt.outer_scope = b->scope;
            b->loop = &lt;

            scope_push(b);
            scope_register_local(b, var_local, stmt->as.for_stmt.var_span);
            MirPlace elem_place = make_local_place(iter_local);
            if (iter_is_ref) {
                MirProj dp;
                memset(&dp, 0, sizeof(dp));
                dp.kind = MIR_PROJ_DEREF;
                dp.field_type = it->ref_inner;
                elem_place = place_append_proj(b, elem_place, dp);
            }
            MirProj ip;
            memset(&ip, 0, sizeof(ip));
            ip.kind = MIR_PROJ_INDEX;
            ip.index_local = idx_local;
            ip.field_type = elem_ty;
            elem_place = place_append_proj(b, elem_place, ip);

            if (bind_as_ref) {
                MirRvalue rrv;
                memset(&rrv, 0, sizeof(rrv));
                rrv.kind = MIR_RVAL_REF;
                rrv.as.ref.is_mut = iter_is_mut;
                rrv.as.ref.place = elem_place;
                emit_assign(b, var_local, rrv, stmt->as.for_stmt.var_span);
            } else {
                emit_assign_op(b, var_local,
                               make_use_place_op(b, elem_place, elem_ty),
                               stmt->as.for_stmt.var_span);
            }

            lower_block(b, stmt->as.for_stmt.body, false);
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_drops_for_scope(b, b->scope, stmt->span);
            }
            scope_pop(b);

            b->loop = lt.parent;
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_goto_on(b, b->cur_bb, step_bb, stmt->span);
            }

            b->cur_bb = step_bb;
            MirRvalue inc_rv;
            memset(&inc_rv, 0, sizeof(inc_rv));
            inc_rv.kind = MIR_RVAL_BINARY;
            inc_rv.as.binary.op = MIR_BIN_ADD;
            inc_rv.as.binary.lhs = make_copy_op(idx_local);
            inc_rv.as.binary.rhs = make_int_const(1, TYPE_USIZE);
            emit_assign(b, idx_local, inc_rv, stmt->span);
            emit_goto_on(b, b->cur_bb, header_bb, stmt->span);

            b->cur_bb = exit_bb;
            emit_drops_for_scope(b, b->scope, stmt->span);
            scope_pop(b);
        }
        break;
    }
    case AST_STMT_BREAK:
        if (b->loop != NULL) {
            emit_drops_until_scope(b, b->loop->outer_scope, stmt->span);
            emit_goto_on(b, b->cur_bb, b->loop->break_bb, stmt->span);
        }
        break;
    case AST_STMT_CONTINUE:
        if (b->loop != NULL) {
            emit_drops_until_scope(b, b->loop->outer_scope, stmt->span);
            emit_goto_on(b, b->cur_bb, b->loop->continue_bb, stmt->span);
        }
        break;
    case AST_STMT_RETURN: {
        if (stmt->as.ret_stmt.value != NULL) {
            MirOperand val = lower_expr(b, stmt->as.ret_stmt.value);
            if (!block_is_terminated(b, b->cur_bb)) {
                emit_assign_op(b, 0, val, stmt->span);
            }
        } else {
            emit_assign_op(b, 0, make_unit_const(), stmt->span);
        }
        if (!block_is_terminated(b, b->cur_bb)) {
            emit_drops_all_scopes(b, stmt->span);
            emit_return(b, stmt->span);
        }
        break;
    }
    case AST_STMT_EXPR: {
        MirOperand op = lower_expr(b, stmt->as.expr_stmt.expr);
        drop_discarded_temp(b, op, stmt->span);
        break;
    }
    case AST_STMT_BLOCK:
        lower_block(b, stmt->as.block, false);
        break;
    case AST_STMT_COMPTIME_ASSERT:
        break;
    }
}

static void lower_block(MirBuilder *b, const AstBlock *block,
                        bool is_fn_body_block) {
    if (block == NULL) {
        return;
    }
    scope_push(b);
    for (size_t i = 0; i < block->stmt_count; i++) {
        if (block_is_terminated(b, b->cur_bb)) {
            break;
        }
        lower_stmt(b, block->stmts[i]);
    }
    if (!block_is_terminated(b, b->cur_bb) && block->tail_expr != NULL) {
        MirOperand val = lower_expr(b, block->tail_expr);
        if (!block_is_terminated(b, b->cur_bb)) {
            if (is_fn_body_block) {
                emit_assign_op(b, 0, val, block->tail_expr->span);
                emit_drops_all_scopes(b, block->tail_expr->span);
                emit_return(b, block->tail_expr->span);
            } else {
                drop_discarded_temp(b, val, block->tail_expr->span);
            }
        }
    }
    if (!block_is_terminated(b, b->cur_bb)) {
        emit_drops_for_scope(b, b->scope, block->span);
    }
    scope_pop(b);
}

MirModule *mir_lower_module(const SemaModule *sema, Arena *arena,
                            const Interner *interner) {
    if (sema == NULL || arena == NULL || interner == NULL) {
        return NULL;
    }

    MirModule *mod = ARENA_NEW(arena, MirModule);
    if (mod == NULL) {
        return NULL;
    }
    mod->arena = arena;
    mod->sema = sema;
    mod->interner = interner;
    mod->fn_count = sema->fn_count;
    if (sema->fn_count > 0) {
        mod->fns = ARENA_NEW_ARRAY(arena, MirFn, sema->fn_count);
        if (mod->fns == NULL) {
            return NULL;
        }
    }

    /* Emit named top-level `static` declarations into mod->statics. */
    for (size_t i = 0; i < sema->const_count; i++) {
        const SemaConst *sc = &sema->consts[i];
        if (!sc->is_static || sc->ast == NULL || sc->ast->init_expr == NULL) {
            continue;
        }
        MirConst init_c;
        memset(&init_c, 0, sizeof(init_c));
        init_c.type = sc->type;
        const AstExpr *ie = sc->ast->init_expr;
        if (ie->kind == AST_EXPR_INT_LIT || ie->kind == AST_EXPR_CHAR_LIT ||
            ie->kind == AST_EXPR_BYTE_LIT) {
            init_c.kind = MIR_CONST_INT;
            init_c.as.int_val = (int64_t)ie->as.int_val;
        } else if (ie->kind == AST_EXPR_FLOAT_LIT) {
            init_c.kind = MIR_CONST_FLOAT;
            init_c.as.float_val = ie->as.float_val;
        } else if (ie->kind == AST_EXPR_UNARY &&
                   ie->as.unary.op == AST_UN_NEG &&
                   ie->as.unary.operand != NULL &&
                   ie->as.unary.operand->kind == AST_EXPR_INT_LIT) {
            init_c.kind = MIR_CONST_INT;
            init_c.as.int_val =
                (int64_t)(0ULL - ie->as.unary.operand->as.int_val);
        } else if (ie->kind == AST_EXPR_UNARY &&
                   ie->as.unary.op == AST_UN_NEG &&
                   ie->as.unary.operand != NULL &&
                   ie->as.unary.operand->kind == AST_EXPR_FLOAT_LIT) {
            init_c.kind = MIR_CONST_FLOAT;
            init_c.as.float_val = -ie->as.unary.operand->as.float_val;
        } else if (ie->kind == AST_EXPR_BOOL_LIT) {
            init_c.kind = MIR_CONST_BOOL;
            init_c.as.bool_val = ie->as.bool_val;
        } else if (ie->kind == AST_EXPR_STR_LIT) {
            init_c.kind = MIR_CONST_STR;
            init_c.as.str_sym = ie->as.str_sym;
        } else {
            init_c.kind = MIR_CONST_UNIT;
        }
        if (mod->static_count == mod->static_cap) {
            size_t ncap = mod->static_cap == 0 ? 8 : mod->static_cap * 2;
            MirStatic *next = ARENA_NEW_ARRAY(arena, MirStatic, ncap);
            if (next != NULL) {
                if (mod->static_count > 0) {
                    memcpy(next, mod->statics,
                           mod->static_count * sizeof(MirStatic));
                }
                mod->statics = next;
                mod->static_cap = ncap;
            }
        }
        if (mod->static_count < mod->static_cap) {
            mod->statics[mod->static_count].id = sc->id;
            mod->statics[mod->static_count].name = sc->name;
            mod->statics[mod->static_count].type = sc->type;
            mod->statics[mod->static_count].is_mut = sc->is_mut;
            mod->statics[mod->static_count].init = init_c;
            mod->statics[mod->static_count].init_expr = sc->ast->init_expr;
            mod->static_count++;
        }
    }

    for (size_t i = 0; i < sema->fn_count; i++) {
        const SemaFn *sfn = &sema->fns[i];
        MirFn *mfn = &mod->fns[i];
        mfn->id = sfn->id;
        mfn->name = sfn->name;
        mfn->is_extern = sfn->is_extern;
        mfn->param_count = sfn->param_count;
        mfn->ret_type = sfn->ret_type;
        mfn->param_types = sfn->param_types;

        if (sfn->is_extern) {
            continue;
        }

        MirBuilder b;
        b.arena = arena;
        b.sema = sema;
        b.interner = interner;
        b.mod = mod;
        b.fn = mfn;
        b.scope = NULL;
        b.scope_depth = 0;
        b.walk_depth = 0;
        b.loop = NULL;

        /* _0: return place */
        (void)mir_add_local(&b, sfn->ret_type, SYM_INVALID, true, false);

        /* _1.._N: user parameters and locals (1-based offset from Sema var_id) */
        for (uint32_t v = 0; v < sfn->local_count; v++) {
            bool is_param = (v < sfn->param_count);
            (void)mir_add_local(&b, sfn->local_types[v], sfn->local_names[v],
                                sfn->local_is_mut[v], is_param);
        }

        b.cur_bb = mir_new_block(&b);
        scope_push(&b);
        for (uint32_t v = 0; v < sfn->param_count; v++) {
            scope_register_droppable(&b, v + 1, sfn->ast->span);
        }
        lower_block(&b, sfn->ast->body, true);

        if (!block_is_terminated(&b, b.cur_bb)) {
            emit_drops_for_scope(&b, b.scope, sfn->ast->span);
            emit_return(&b, sfn->ast->span);
        }
        scope_pop(&b);
    }

    return mod;
}

/* ---------- MIR Dumper ---------- */

typedef struct MirWriter {
    char *buf;
    size_t cap;
    size_t len;
    const MirModule *mod;
} MirWriter;

static void mw_init(MirWriter *w, const MirModule *mod, char *buf, size_t cap) {
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->mod = mod;
    if (buf != NULL && cap > 0) {
        buf[0] = '\0';
    }
}

static void mw_putc(MirWriter *w, char c) {
    if (w->buf != NULL && w->cap > 0 && w->len + 1 < w->cap) {
        w->buf[w->len] = c;
    }
    w->len++;
}

static void mw_puts(MirWriter *w, const char *s) {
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

static void mw_printf(MirWriter *w, const char *fmt, ...) {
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

static void mw_type(MirWriter *w, TypeId ty) {
    char tbuf[64];
    mw_puts(w, sema_type_name(w->mod->sema, ty, tbuf, sizeof(tbuf)));
}

static void mw_escaped_str(MirWriter *w, SymId sym) {
    size_t slen = 0;
    const char *s = interner_get(w->mod->interner, sym, &slen);
    mw_putc(w, '"');
    if (s != NULL) {
        for (size_t i = 0; i < slen; i++) {
            char c = s[i];
            switch (c) {
            case '\n':
                mw_puts(w, "\\n");
                break;
            case '\t':
                mw_puts(w, "\\t");
                break;
            case '\r':
                mw_puts(w, "\\r");
                break;
            case '\\':
                mw_puts(w, "\\\\");
                break;
            case '"':
                mw_puts(w, "\\\"");
                break;
            case '\0':
                mw_puts(w, "\\0");
                break;
            default:
                mw_putc(w, c);
                break;
            }
        }
    }
    mw_putc(w, '"');
}

static const char *mir_un_op_name(MirUnaryOp op) {
    switch (op) {
    case MIR_UN_NEG:
        return "Neg";
    case MIR_UN_NOT:
        return "Not";
    case MIR_UN_BITNOT:
        return "BitNot";
    }
    return "?";
}

static const char *mir_bin_op_name(MirBinOp op) {
    switch (op) {
    case MIR_BIN_ADD:
        return "Add";
    case MIR_BIN_SUB:
        return "Sub";
    case MIR_BIN_MUL:
        return "Mul";
    case MIR_BIN_DIV:
        return "Div";
    case MIR_BIN_MOD:
        return "Mod";
    case MIR_BIN_BITAND:
        return "BitAnd";
    case MIR_BIN_BITOR:
        return "BitOr";
    case MIR_BIN_BITXOR:
        return "BitXor";
    case MIR_BIN_SHL:
        return "Shl";
    case MIR_BIN_SHR:
        return "Shr";
    case MIR_BIN_EQ:
        return "Eq";
    case MIR_BIN_NE:
        return "Ne";
    case MIR_BIN_LT:
        return "Lt";
    case MIR_BIN_LE:
        return "Le";
    case MIR_BIN_GT:
        return "Gt";
    case MIR_BIN_GE:
        return "Ge";
    }
    return "?";
}

static void dump_place_prefix(MirWriter *w, const MirPlace *place,
                              size_t count) {
    if (count == 0) {
        mw_printf(w, "_%" PRIu32, place->local);
        return;
    }
    const MirProj *p = &place->projs[count - 1];
    if (p->kind == MIR_PROJ_DEREF) {
        mw_puts(w, "(*");
        dump_place_prefix(w, place, count - 1);
        mw_putc(w, ')');
    } else if (p->kind == MIR_PROJ_PAYLOAD) {
        mw_putc(w, '(');
        dump_place_prefix(w, place, count - 1);
        mw_printf(w, " as v%" PRIu32 ").%" PRIu32, p->variant_tag, p->field_idx);
    } else if (p->kind == MIR_PROJ_INDEX) {
        dump_place_prefix(w, place, count - 1);
        mw_printf(w, "[_%" PRIu32 "]", p->index_local);
    } else {
        dump_place_prefix(w, place, count - 1);
        mw_putc(w, '.');
        mw_puts(w, interner_cstr(w->mod->interner, p->field_name));
    }
}

static void dump_place(MirWriter *w, const MirPlace *place) {
    dump_place_prefix(w, place, place->proj_count);
}

static void dump_operand(MirWriter *w, const MirOperand *op) {
    switch (op->kind) {
    case MIR_OP_COPY:
        mw_puts(w, "copy ");
        dump_place(w, &op->as.place);
        break;
    case MIR_OP_MOVE:
        mw_puts(w, "move ");
        dump_place(w, &op->as.place);
        break;
    case MIR_OP_CONST:
        mw_puts(w, "const ");
        switch (op->as.constant.kind) {
        case MIR_CONST_UNIT:
            mw_puts(w, "()");
            break;
        case MIR_CONST_BOOL:
            mw_puts(w, op->as.constant.as.bool_val ? "true" : "false");
            break;
        case MIR_CONST_INT:
            mw_printf(w, "%" PRId64, op->as.constant.as.int_val);
            break;
        case MIR_CONST_FLOAT:
            mw_printf(w, "%.17g", op->as.constant.as.float_val);
            break;
        case MIR_CONST_STR:
            mw_escaped_str(w, op->as.constant.as.str_sym);
            break;
        case MIR_CONST_NONE:
            mw_puts(w, "None");
            break;
        case MIR_CONST_STATIC_REF:
            mw_printf(w, "&rodata_%" PRIu32, op->as.constant.as.rodata_id);
            break;
        case MIR_CONST_NAMED_STATIC_VAL:
            mw_printf(w, "static_%s",
                      interner_cstr(w->mod->interner,
                                    op->as.constant.as.str_sym));
            break;
        case MIR_CONST_NAMED_STATIC_REF:
            mw_printf(w, "&static_%s",
                      interner_cstr(w->mod->interner,
                                    op->as.constant.as.str_sym));
            break;
        case MIR_CONST_FN_PTR: {
            const MirFn *f = &w->mod->fns[op->as.constant.as.rodata_id];
            mw_printf(w, "fn(%s)", interner_cstr(w->mod->interner, f->name));
            break;
        }
        }
        break;
    }
}

static void dump_rvalue(MirWriter *w, const MirRvalue *rval) {
    switch (rval->kind) {
    case MIR_RVAL_USE:
        dump_operand(w, &rval->as.use_op);
        break;
    case MIR_RVAL_UNARY:
        mw_puts(w, mir_un_op_name(rval->as.unary.op));
        mw_putc(w, '(');
        dump_operand(w, &rval->as.unary.operand);
        mw_putc(w, ')');
        break;
    case MIR_RVAL_BINARY:
        mw_puts(w, mir_bin_op_name(rval->as.binary.op));
        mw_putc(w, '(');
        dump_operand(w, &rval->as.binary.lhs);
        mw_puts(w, ", ");
        dump_operand(w, &rval->as.binary.rhs);
        mw_putc(w, ')');
        break;
    case MIR_RVAL_REF:
        mw_puts(w, rval->as.ref.is_mut ? "&mut " : "&");
        dump_place(w, &rval->as.ref.place);
        break;
    case MIR_RVAL_AGGREGATE:
        if (rval->as.aggregate.kind == MIR_AGGR_STRUCT) {
            const SemaStruct *s =
                sema_get_struct(w->mod->sema, rval->as.aggregate.def_id);
            mw_puts(w, s != NULL ? interner_cstr(w->mod->interner, s->name)
                                 : "<struct>");
            mw_puts(w, " { ");
            for (size_t i = 0; i < rval->as.aggregate.field_count; i++) {
                if (i > 0) {
                    mw_puts(w, ", ");
                }
                if (s != NULL && i < s->field_count) {
                    mw_puts(w,
                            interner_cstr(w->mod->interner, s->fields[i].name));
                    mw_puts(w, ": ");
                }
                dump_operand(w, &rval->as.aggregate.fields[i]);
            }
            mw_puts(w, " }");
        } else if (rval->as.aggregate.kind == MIR_AGGR_OPTION) {
            if (rval->as.aggregate.tag == 0) {
                mw_puts(w, "Option::None");
            } else {
                mw_puts(w, "Option::Some(");
                if (rval->as.aggregate.field_count > 0) {
                    dump_operand(w, &rval->as.aggregate.fields[0]);
                }
                mw_putc(w, ')');
            }
        } else if (rval->as.aggregate.kind == MIR_AGGR_RESULT) {
            mw_puts(w, rval->as.aggregate.tag == 0 ? "Result::Ok("
                                                   : "Result::Err(");
            if (rval->as.aggregate.field_count > 0) {
                dump_operand(w, &rval->as.aggregate.fields[0]);
            }
            mw_putc(w, ')');
        } else if (rval->as.aggregate.kind == MIR_AGGR_ARRAY) {
            mw_putc(w, '[');
            for (size_t i = 0; i < rval->as.aggregate.field_count; i++) {
                if (i > 0) {
                    mw_puts(w, ", ");
                }
                dump_operand(w, &rval->as.aggregate.fields[i]);
            }
            mw_putc(w, ']');
        } else {
            const SemaEnum *e =
                sema_get_enum(w->mod->sema, rval->as.aggregate.def_id);
            mw_puts(w, e != NULL ? interner_cstr(w->mod->interner, e->name)
                                 : "<enum>");
            mw_puts(w, "::");
            if (e != NULL && rval->as.aggregate.tag < e->variant_count) {
                mw_puts(w, interner_cstr(
                               w->mod->interner,
                               e->variants[rval->as.aggregate.tag].name));
            }
            if (rval->as.aggregate.field_count > 0) {
                mw_putc(w, '(');
                for (size_t i = 0; i < rval->as.aggregate.field_count; i++) {
                    if (i > 0) {
                        mw_puts(w, ", ");
                    }
                    dump_operand(w, &rval->as.aggregate.fields[i]);
                }
                mw_putc(w, ')');
            }
        }
        break;
    case MIR_RVAL_DISCRIMINANT:
        mw_puts(w, "discriminant(");
        dump_operand(w, &rval->as.discr.operand);
        mw_putc(w, ')');
        break;
    case MIR_RVAL_ARRAY_REPEAT:
        mw_putc(w, '[');
        dump_operand(w, &rval->as.array_repeat.elem);
        mw_printf(w, "; %" PRIu64 "]", rval->as.array_repeat.len);
        break;
    case MIR_RVAL_OPTION_TAKE:
        mw_printf(w, "take(_%" PRIu32 ")", rval->as.opt_take.ref_local);
        break;
    case MIR_RVAL_UNSIZE: {
        const SemaTrait *tr =
            sema_get_trait(w->mod->sema, rval->as.unsize.trait_id);
        mw_puts(w, "unsize(");
        dump_operand(w, &rval->as.unsize.src);
        mw_printf(w, " as %sdyn %s)",
                  rval->as.unsize.dst_is_mut ? "&mut " : "&",
                  tr != NULL ? interner_cstr(w->mod->interner, tr->name)
                             : "<trait>");
        break;
    }
    case MIR_RVAL_CAST:
        dump_operand(w, &rval->as.cast.operand);
        mw_puts(w, " as ");
        mw_type(w, rval->as.cast.dst_type);
        break;
    case MIR_RVAL_SLICE_FROM_ARRAY:
        mw_puts(w, "slice(");
        dump_operand(w, &rval->as.slice_unsize.src);
        mw_putc(w, ')');
        break;
    case MIR_RVAL_SUBSLICE:
        mw_puts(w, rval->as.subslice.dst_is_mut ? "&mut " : "&");
        dump_place(w, &rval->as.subslice.base);
        mw_putc(w, '[');
        dump_operand(w, &rval->as.subslice.start);
        mw_puts(w, "..");
        if (rval->as.subslice.has_end) {
            dump_operand(w, &rval->as.subslice.end);
        }
        mw_putc(w, ']');
        break;
    case MIR_RVAL_SLICE_LEN:
        mw_puts(w, "len(");
        dump_operand(w, &rval->as.slice_len.operand);
        mw_putc(w, ')');
        break;
    case MIR_RVAL_SLICE_PTR:
        mw_puts(w, rval->as.slice_ptr.is_mut ? "as_mut_ptr(" : "as_ptr(");
        dump_place(w, &rval->as.slice_ptr.place);
        mw_putc(w, ')');
        break;
    case MIR_RVAL_PTR_OFFSET:
        mw_puts(w, rval->as.ptr_offset.is_sub ? "ptr_sub(" : "ptr_add(");
        dump_operand(w, &rval->as.ptr_offset.ptr);
        mw_puts(w, ", ");
        dump_operand(w, &rval->as.ptr_offset.offset);
        mw_putc(w, ')');
        break;
    case MIR_RVAL_SLICE_FROM_RAW:
        mw_puts(w, rval->as.slice_from_raw.dst_is_mut ? "slice_from_raw_mut("
                                                      : "slice_from_raw(");
        dump_operand(w, &rval->as.slice_from_raw.ptr);
        mw_puts(w, ", ");
        dump_operand(w, &rval->as.slice_from_raw.len);
        mw_putc(w, ')');
        break;
    case MIR_RVAL_PTR_READ:
        mw_puts(w, "ptr_read(");
        dump_operand(w, &rval->as.ptr_read.ptr);
        mw_putc(w, ')');
        break;
    }
}

static void dump_terminator(MirWriter *w, const MirTerminator *term) {
    switch (term->kind) {
    case MIR_TERM_UNSET:
        mw_puts(w, "<unset>;");
        break;
    case MIR_TERM_GOTO:
        mw_printf(w, "goto -> bb%" PRIu32 ";", term->as.goto_t.target);
        break;
    case MIR_TERM_SWITCH_INT:
        mw_puts(w, "switchInt(");
        dump_operand(w, &term->as.switch_int.discr);
        mw_printf(w, ") -> [%" PRId64 ": bb%" PRIu32 ", otherwise: bb%" PRIu32
                     "];",
                  term->as.switch_int.match_val, term->as.switch_int.true_bb,
                  term->as.switch_int.false_bb);
        break;
    case MIR_TERM_CALL:
        dump_place(w, &term->as.call.dest);
        mw_printf(w, " = %s(",
                  interner_cstr(w->mod->interner, term->as.call.callee_name));
        for (size_t i = 0; i < term->as.call.arg_count; i++) {
            if (i > 0) {
                mw_puts(w, ", ");
            }
            dump_operand(w, &term->as.call.args[i]);
        }
        mw_printf(w, ") -> bb%" PRIu32 ";", term->as.call.target);
        break;
    case MIR_TERM_CALL_DYN:
        dump_place(w, &term->as.call_dyn.dest);
        mw_printf(w, " = dyn.%s(",
                  interner_cstr(w->mod->interner, term->as.call_dyn.method_name));
        dump_operand(w, &term->as.call_dyn.receiver);
        for (size_t i = 0; i < term->as.call_dyn.arg_count; i++) {
            mw_puts(w, ", ");
            dump_operand(w, &term->as.call_dyn.args[i]);
        }
        mw_printf(w, ") -> bb%" PRIu32 ";", term->as.call_dyn.target);
        break;
    case MIR_TERM_CALL_INDIRECT:
        dump_place(w, &term->as.call_indirect.dest);
        mw_puts(w, " = call_indirect(");
        dump_operand(w, &term->as.call_indirect.callee);
        for (size_t i = 0; i < term->as.call_indirect.arg_count; i++) {
            mw_puts(w, ", ");
            dump_operand(w, &term->as.call_indirect.args[i]);
        }
        mw_printf(w, ") -> bb%" PRIu32 ";", term->as.call_indirect.target);
        break;
    case MIR_TERM_DROP:
        mw_puts(w, "drop(");
        dump_place(w, &term->as.drop.place);
        mw_printf(w, ") -> bb%" PRIu32 ";", term->as.drop.target);
        break;
    case MIR_TERM_RETURN:
        mw_puts(w, "return;");
        break;
    }
}

static void dump_fn(MirWriter *w, const MirFn *fn) {
    const char *fname = interner_cstr(w->mod->interner, fn->name);
    if (fn->is_extern) {
        mw_printf(w, "extern \"C\" fn %s(", fname);
        for (size_t i = 0; i < fn->param_count; i++) {
            if (i > 0) {
                mw_puts(w, ", ");
            }
            mw_printf(w, "_%zu: ", i + 1);
            mw_type(w, fn->param_types[i]);
        }
        mw_puts(w, ") -> ");
        mw_type(w, fn->ret_type);
        mw_puts(w, ";\n");
        return;
    }

    mw_printf(w, "fn %s(", fname);
    for (size_t i = 0; i < fn->param_count; i++) {
        if (i > 0) {
            mw_puts(w, ", ");
        }
        mw_printf(w, "_%zu: ", i + 1);
        mw_type(w, fn->param_types[i]);
    }
    mw_puts(w, ") -> ");
    mw_type(w, fn->ret_type);
    mw_puts(w, " {\n");

    for (size_t i = 0; i < fn->local_count; i++) {
        const MirLocal *loc = &fn->locals[i];
        mw_printf(w, "    let %s_%" PRIu32 ": ", loc->is_mut ? "mut " : "",
                  loc->id);
        mw_type(w, loc->type);
        mw_putc(w, ';');
        if (loc->name != SYM_INVALID) {
            mw_printf(w, " // %s", interner_cstr(w->mod->interner, loc->name));
        }
        mw_putc(w, '\n');
    }

    for (size_t i = 0; i < fn->block_count; i++) {
        const MirBlock *blk = &fn->blocks[i];
        mw_printf(w, "\n    bb%" PRIu32 ": {\n", blk->id);
        for (size_t s = 0; s < blk->stmt_count; s++) {
            mw_puts(w, "        ");
            if (blk->stmts[s].kind == MIR_STMT_STORAGE_LIVE) {
                mw_printf(w, "StorageLive(_%" PRIu32 ");\n",
                          blk->stmts[s].drop_local);
            } else if (blk->stmts[s].kind == MIR_STMT_STORAGE_DEAD) {
                mw_printf(w, "StorageDead(_%" PRIu32 ");\n",
                          blk->stmts[s].drop_local);
            } else if (blk->stmts[s].kind == MIR_STMT_SCOPE_DROP) {
                mw_printf(w, "ScopeDrop(_%" PRIu32 ");\n",
                          blk->stmts[s].drop_local);
            } else if (blk->stmts[s].kind == MIR_STMT_PTR_WRITE) {
                mw_puts(w, "ptr_write(");
                dump_operand(w, &blk->stmts[s].ptr_write.ptr);
                mw_puts(w, ", ");
                dump_operand(w, &blk->stmts[s].ptr_write.val);
                mw_puts(w, ");\n");
            } else if (blk->stmts[s].kind == MIR_STMT_DROP_IN_PLACE) {
                mw_puts(w, "drop_in_place(");
                dump_operand(w, &blk->stmts[s].drop_in_place.ptr);
                mw_puts(w, ");\n");
            } else {
                dump_place(w, &blk->stmts[s].lhs);
                mw_puts(w, " = ");
                dump_rvalue(w, &blk->stmts[s].rhs);
                mw_puts(w, ";\n");
            }
        }
        mw_puts(w, "        ");
        dump_terminator(w, &blk->term);
        mw_puts(w, "\n    }\n");
    }

    mw_puts(w, "}\n");
}

size_t mir_dump_module(const MirModule *mir, char *buf, size_t buf_size) {
    MirWriter w;
    mw_init(&w, mir, buf, buf_size);
    if (mir != NULL) {
        for (size_t i = 0; i < mir->fn_count; i++) {
            if (i > 0) {
                mw_putc(&w, '\n');
            }
            dump_fn(&w, &mir->fns[i]);
        }
    }
    if (w.buf != NULL && w.cap > 0) {
        size_t end = w.len < w.cap - 1 ? w.len : w.cap - 1;
        w.buf[end] = '\0';
    }
    return w.len;
}
