#include "ward/borrowck.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool safe_mul_size(size_t a, size_t b, size_t *out) {
    if (a != 0 && b > SIZE_MAX / a) {
        return false;
    }
    *out = a * b;
    return true;
}

static void report_borrowck_oom(const MirModule *mir, const MirFn *fn,
                                DiagBag *diags) {
    if (diags == NULL) {
        return;
    }
    const char *fname = (mir != NULL && mir->interner != NULL && fn != NULL)
                            ? interner_cstr(mir->interner, fn->name)
                            : NULL;
    diag_error(diags, "E0000", span_make(FILE_ID_INVALID, 0, 0),
               "borrow checker exceeded memory limit for function '%s'",
               fname != NULL ? fname : "<unknown>");
}

/* ---------- Pass 1: Move & Initialization Analysis (CFG Dataflow) ---------- */

enum {
    MS_DEAD = 0,         /* Bottom / unreachable */
    MS_UNINIT = 1,       /* Definitely uninitialized */
    MS_INIT = 2,         /* Definitely initialized and not moved */
    MS_MOVED = 3,        /* Definitely moved */
    MS_MAYBE_MOVE = 4,   /* Moved on at least one path, init on another */
    MS_MAYBE_UNINIT = 5  /* Uninitialized on at least one path */
};

static uint8_t ms_join(uint8_t a, uint8_t b) {
    if (a == MS_DEAD) {
        return b;
    }
    if (b == MS_DEAD) {
        return a;
    }
    if (a == b) {
        return a;
    }
    if (a == MS_UNINIT || b == MS_UNINIT || a == MS_MAYBE_UNINIT ||
        b == MS_MAYBE_UNINIT) {
        return MS_MAYBE_UNINIT;
    }
    return MS_MAYBE_MOVE;
}

static bool place_has_deref(const MirPlace *place) {
    for (size_t i = 0; i < place->proj_count; i++) {
        if (place->projs[i].kind == MIR_PROJ_DEREF) {
            return true;
        }
    }
    return false;
}

static const char *local_display_name(const MirModule *mir, const MirFn *fn,
                                      MirLocalId loc, char *fallback,
                                      size_t fallback_size) {
    if (loc < fn->local_count && fn->locals[loc].name != SYM_INVALID) {
        return interner_cstr(mir->interner, fn->locals[loc].name);
    }
    (void)snprintf(fallback, fallback_size, "_%" PRIu32, loc);
    return fallback;
}

static void check_local_readable(const MirModule *mir, const MirFn *fn,
                                 const uint8_t *st, MirLocalId loc, Span span,
                                 DiagBag *diags) {
    if (loc == 0 || loc >= fn->local_count) {
        return;
    }
    uint8_t s = st[loc];
    if (s == MS_INIT || s == MS_DEAD) {
        return;
    }
    char fb[32];
    const char *name = local_display_name(mir, fn, loc, fb, sizeof(fb));
    if (s == MS_UNINIT) {
        diag_error(diags, "E0401", span,
                   "use of uninitialized variable '%s'", name);
    } else if (s == MS_MAYBE_UNINIT) {
        diag_error(diags, "E0401", span,
                   "use of possibly-uninitialized variable '%s'", name);
    } else if (s == MS_MOVED) {
        diag_error(diags, "E0402", span, "use of moved value '%s'", name);
    } else if (s == MS_MAYBE_MOVE) {
        diag_error(diags, "E0402", span,
                   "use of possibly-moved value '%s'", name);
    }
}

static void move_transfer_operand(const MirModule *mir, const MirFn *fn,
                                  uint8_t *st, size_t local_count,
                                  const MirOperand *op, Span span,
                                  DiagBag *diags) {
    if (op->kind != MIR_OP_COPY && op->kind != MIR_OP_MOVE) {
        return;
    }
    MirLocalId loc = op->as.place.local;
    if (diags != NULL) {
        if (op->kind == MIR_OP_MOVE && place_has_deref(&op->as.place)) {
            char fb[32];
            const char *name = local_display_name(mir, fn, loc, fb, sizeof(fb));
            diag_error(diags, "E0402", span,
                       "cannot move out of borrowed content '*%s'", name);
        } else {
            check_local_readable(mir, fn, st, loc, span, diags);
        }
    }
    if (op->kind == MIR_OP_MOVE && !place_has_deref(&op->as.place) &&
        loc < local_count) {
        st[loc] = MS_MOVED;
    }
}

static void move_transfer_rvalue(const MirModule *mir, const MirFn *fn,
                                 uint8_t *st, size_t local_count,
                                 const MirRvalue *rv, Span span,
                                 DiagBag *diags) {
    switch (rv->kind) {
    case MIR_RVAL_USE:
        move_transfer_operand(mir, fn, st, local_count, &rv->as.use_op, span,
                              diags);
        break;
    case MIR_RVAL_UNARY:
        move_transfer_operand(mir, fn, st, local_count, &rv->as.unary.operand,
                              span, diags);
        break;
    case MIR_RVAL_BINARY:
        move_transfer_operand(mir, fn, st, local_count, &rv->as.binary.lhs,
                              span, diags);
        move_transfer_operand(mir, fn, st, local_count, &rv->as.binary.rhs,
                              span, diags);
        break;
    case MIR_RVAL_REF:
        if (diags != NULL) {
            check_local_readable(mir, fn, st, rv->as.ref.place.local, span,
                                 diags);
        }
        break;
    case MIR_RVAL_AGGREGATE:
        for (size_t i = 0; i < rv->as.aggregate.field_count; i++) {
            move_transfer_operand(mir, fn, st, local_count,
                                  &rv->as.aggregate.fields[i], span, diags);
        }
        break;
    case MIR_RVAL_DISCRIMINANT:
        move_transfer_operand(mir, fn, st, local_count, &rv->as.discr.operand,
                              span, diags);
        break;
    case MIR_RVAL_ARRAY_REPEAT:
        move_transfer_operand(mir, fn, st, local_count,
                              &rv->as.array_repeat.elem, span, diags);
        break;
    case MIR_RVAL_OPTION_TAKE:
        if (diags != NULL) {
            check_local_readable(mir, fn, st, rv->as.opt_take.ref_local, span,
                                 diags);
        }
        break;
    case MIR_RVAL_UNSIZE:
        move_transfer_operand(mir, fn, st, local_count, &rv->as.unsize.src,
                              span, diags);
        break;
    case MIR_RVAL_CAST:
        move_transfer_operand(mir, fn, st, local_count, &rv->as.cast.operand,
                              span, diags);
        break;
    case MIR_RVAL_SLICE_FROM_ARRAY:
        move_transfer_operand(mir, fn, st, local_count,
                              &rv->as.slice_unsize.src, span, diags);
        break;
    case MIR_RVAL_SUBSLICE:
        if (diags != NULL) {
            check_local_readable(mir, fn, st, rv->as.subslice.base.local, span,
                                 diags);
        }
        move_transfer_operand(mir, fn, st, local_count, &rv->as.subslice.start,
                              span, diags);
        if (rv->as.subslice.has_end) {
            move_transfer_operand(mir, fn, st, local_count,
                                  &rv->as.subslice.end, span, diags);
        }
        break;
    case MIR_RVAL_SLICE_LEN:
        move_transfer_operand(mir, fn, st, local_count,
                              &rv->as.slice_len.operand, span, diags);
        break;
    case MIR_RVAL_SLICE_PTR:
        if (diags != NULL) {
            check_local_readable(mir, fn, st, rv->as.slice_ptr.place.local,
                                 span, diags);
        }
        break;
    case MIR_RVAL_PTR_OFFSET:
        move_transfer_operand(mir, fn, st, local_count, &rv->as.ptr_offset.ptr,
                              span, diags);
        move_transfer_operand(mir, fn, st, local_count,
                              &rv->as.ptr_offset.offset, span, diags);
        break;
    case MIR_RVAL_SLICE_FROM_RAW:
        move_transfer_operand(mir, fn, st, local_count,
                              &rv->as.slice_from_raw.ptr, span, diags);
        move_transfer_operand(mir, fn, st, local_count,
                              &rv->as.slice_from_raw.len, span, diags);
        break;
    case MIR_RVAL_PTR_READ:
        move_transfer_operand(mir, fn, st, local_count, &rv->as.ptr_read.ptr,
                              span, diags);
        break;
    }
}

static void move_transfer_stmt(const MirModule *mir, const MirFn *fn,
                               uint8_t *st, size_t local_count,
                               const MirStmt *stmt, DiagBag *diags) {
    switch (stmt->kind) {
    case MIR_STMT_STORAGE_LIVE:
    case MIR_STMT_STORAGE_DEAD:
        if (stmt->drop_local < local_count) {
            st[stmt->drop_local] = MS_UNINIT;
        }
        break;
    case MIR_STMT_SCOPE_DROP:
        break;
    case MIR_STMT_PTR_WRITE:
        move_transfer_operand(mir, fn, st, local_count, &stmt->ptr_write.ptr,
                              stmt->span, diags);
        move_transfer_operand(mir, fn, st, local_count, &stmt->ptr_write.val,
                              stmt->span, diags);
        break;
    case MIR_STMT_DROP_IN_PLACE:
        move_transfer_operand(mir, fn, st, local_count,
                              &stmt->drop_in_place.ptr, stmt->span, diags);
        break;
    case MIR_STMT_ASSIGN:
        move_transfer_rvalue(mir, fn, st, local_count, &stmt->rhs, stmt->span,
                             diags);
        if (stmt->lhs.proj_count == 0) {
            if (stmt->lhs.local < local_count) {
                st[stmt->lhs.local] = MS_INIT;
            }
        } else if (diags != NULL) {
            check_local_readable(mir, fn, st, stmt->lhs.local, stmt->span,
                                 diags);
        }
        break;
    }
}

static void move_transfer_term(const MirModule *mir, const MirFn *fn,
                               uint8_t *st, size_t local_count,
                               const MirTerminator *term, DiagBag *diags) {
    if (term->kind == MIR_TERM_CALL) {
        for (size_t i = 0; i < term->as.call.arg_count; i++) {
            move_transfer_operand(mir, fn, st, local_count,
                                  &term->as.call.args[i], term->span, diags);
        }
        if (term->as.call.dest.proj_count == 0 &&
            term->as.call.dest.local < local_count) {
            st[term->as.call.dest.local] = MS_INIT;
        }
    } else if (term->kind == MIR_TERM_CALL_DYN) {
        move_transfer_operand(mir, fn, st, local_count,
                              &term->as.call_dyn.receiver, term->span, diags);
        for (size_t i = 0; i < term->as.call_dyn.arg_count; i++) {
            move_transfer_operand(mir, fn, st, local_count,
                                  &term->as.call_dyn.args[i], term->span,
                                  diags);
        }
        if (term->as.call_dyn.dest.proj_count == 0 &&
            term->as.call_dyn.dest.local < local_count) {
            st[term->as.call_dyn.dest.local] = MS_INIT;
        }
    } else if (term->kind == MIR_TERM_CALL_INDIRECT) {
        move_transfer_operand(mir, fn, st, local_count,
                              &term->as.call_indirect.callee, term->span,
                              diags);
        for (size_t i = 0; i < term->as.call_indirect.arg_count; i++) {
            move_transfer_operand(mir, fn, st, local_count,
                                  &term->as.call_indirect.args[i], term->span,
                                  diags);
        }
        if (term->as.call_indirect.dest.proj_count == 0 &&
            term->as.call_indirect.dest.local < local_count) {
            st[term->as.call_indirect.dest.local] = MS_INIT;
        }
    } else if (term->kind == MIR_TERM_SWITCH_INT) {
        move_transfer_operand(mir, fn, st, local_count,
                              &term->as.switch_int.discr, term->span, diags);
    }
}

static bool join_move_succ(uint8_t *in_st, bool *reachable, size_t local_count,
                           MirBlockId succ, const uint8_t *src_out) {
    bool changed = false;
    if (!reachable[succ]) {
        reachable[succ] = true;
        changed = true;
    }
    uint8_t *dst = &in_st[(size_t)succ * local_count];
    for (size_t l = 0; l < local_count; l++) {
        uint8_t joined = ms_join(dst[l], src_out[l]);
        if (joined != dst[l]) {
            dst[l] = joined;
            changed = true;
        }
    }
    return changed;
}

static void borrowck_moves_fn(const MirModule *mir, const MirFn *fn,
                              DiagBag *diags) {
    if (fn->is_extern || fn->block_count == 0 || fn->local_count <= 1) {
        return;
    }

    size_t B = fn->block_count;
    size_t L = fn->local_count;
    size_t BL = 0;

    uint8_t *in_st = NULL;
    bool *reachable = NULL;
    uint8_t *cur_st = NULL;
    if (!safe_mul_size(B, L, &BL)) {
        report_borrowck_oom(mir, fn, diags);
        goto cleanup;
    }
    in_st = calloc(BL, sizeof(uint8_t));
    reachable = calloc(B, sizeof(bool));
    cur_st = calloc(L, sizeof(uint8_t));
    if (in_st == NULL || reachable == NULL || cur_st == NULL) {
        report_borrowck_oom(mir, fn, diags);
        goto cleanup;
    }

    /* Entry state at bb0: parameters are Init, all other locals Uninit. */
    reachable[0] = true;
    for (size_t l = 0; l < L; l++) {
        in_st[l] = (l >= 1 && l <= fn->param_count) ? MS_INIT : MS_UNINIT;
    }

    /* 1. Forward CFG fixed-point iteration (silent). */
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t bb = 0; bb < B; bb++) {
            if (!reachable[bb]) {
                continue;
            }
            const MirBlock *blk = &fn->blocks[bb];
            memcpy(cur_st, &in_st[bb * L], L);
            for (size_t s = 0; s < blk->stmt_count; s++) {
                move_transfer_stmt(mir, fn, cur_st, L, &blk->stmts[s], NULL);
            }
            move_transfer_term(mir, fn, cur_st, L, &blk->term, NULL);

            switch (blk->term.kind) {
            case MIR_TERM_GOTO:
                if (join_move_succ(in_st, reachable, L,
                                   blk->term.as.goto_t.target, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_SWITCH_INT:
                if (join_move_succ(in_st, reachable, L,
                                   blk->term.as.switch_int.true_bb, cur_st)) {
                    changed = true;
                }
                if (join_move_succ(in_st, reachable, L,
                                   blk->term.as.switch_int.false_bb, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL:
                if (join_move_succ(in_st, reachable, L,
                                   blk->term.as.call.target, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL_DYN:
                if (join_move_succ(in_st, reachable, L,
                                   blk->term.as.call_dyn.target, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL_INDIRECT:
                if (join_move_succ(in_st, reachable, L,
                                   blk->term.as.call_indirect.target, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_DROP:
                if (join_move_succ(in_st, reachable, L,
                                   blk->term.as.drop.target, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_RETURN:
            case MIR_TERM_UNSET:
                break;
            }
        }
    }

    /* 2. Single verification pass emitting diagnostics at exact spans. */
    for (size_t bb = 0; bb < B; bb++) {
        if (!reachable[bb]) {
            continue;
        }
        const MirBlock *blk = &fn->blocks[bb];
        memcpy(cur_st, &in_st[bb * L], L);
        for (size_t s = 0; s < blk->stmt_count; s++) {
            move_transfer_stmt(mir, fn, cur_st, L, &blk->stmts[s], diags);
        }
        move_transfer_term(mir, fn, cur_st, L, &blk->term, diags);
    }

cleanup:
    free(in_st);
    free(reachable);
    free(cur_st);
}

/* ---------- Pass 2: Lexical Aliasing & Mutability Loan Tracker ---------- */

enum {
    LOAN_NONE = 0,
    LOAN_SHARED = 1,
    LOAN_MUT = 2
};

static uint8_t loan_join(uint8_t a, uint8_t b) {
    return a > b ? a : b;
}

static bool type_contains_ref_rec(const SemaModule *sema, TypeId id,
                                  int depth) {
    if (depth > 32) {
        return false;
    }
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        return false;
    }
    switch (t->kind) {
    case TY_REF:
        return true;
    case TY_OPTION:
        return type_contains_ref_rec(sema, t->opt_inner, depth + 1);
    case TY_RESULT:
        return type_contains_ref_rec(sema, t->res_ok, depth + 1) ||
               type_contains_ref_rec(sema, t->res_err, depth + 1);
    case TY_ARRAY:
        return type_contains_ref_rec(sema, t->array_elem, depth + 1);
    case TY_SLICE:
        return type_contains_ref_rec(sema, t->slice_elem, depth + 1);
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        if (s == NULL) {
            return false;
        }
        for (size_t i = 0; i < s->field_count; i++) {
            if (type_contains_ref_rec(sema, s->fields[i].type, depth + 1)) {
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
        for (size_t v = 0; v < e->variant_count; v++) {
            for (size_t p = 0; p < e->variants[v].payload_count; p++) {
                if (type_contains_ref_rec(sema, e->variants[v].payload_types[p],
                                          depth + 1)) {
                    return true;
                }
            }
        }
        return false;
    }
    default:
        return false;
    }
}

static uint8_t target_loan_state(const uint8_t *loans, size_t L,
                                 MirLocalId target, MirLocalId ignore_holder) {
    uint8_t best = LOAN_NONE;
    if (target >= L) {
        return LOAN_NONE;
    }
    for (size_t h = 0; h < L; h++) {
        if (h == ignore_holder) {
            continue;
        }
        uint8_t v = loans[h * L + target];
        if (v > best) {
            best = v;
        }
    }
    return best;
}

static void check_operand_loans(const MirModule *mir, const MirFn *fn,
                                const uint8_t *loans, size_t L,
                                const MirOperand *op, Span span,
                                DiagBag *diags) {
    if (diags == NULL) {
        return;
    }
    if (op->kind != MIR_OP_COPY && op->kind != MIR_OP_MOVE) {
        return;
    }
    MirLocalId loc = op->as.place.local;
    if (loc == 0 || loc >= L) {
        return;
    }
    uint8_t active = target_loan_state(loans, L, loc, (MirLocalId)L);
    if (active == LOAN_NONE) {
        return;
    }
    char fb[32];
    const char *name = local_display_name(mir, fn, loc, fb, sizeof(fb));
    if (place_has_deref(&op->as.place)) {
        if (active == LOAN_MUT) {
            diag_error(diags, "E0403", span,
                       "cannot use '%s' because it was mutably borrowed", name);
        }
        return;
    }
    if (op->kind == MIR_OP_MOVE) {
        diag_error(diags, "E0404", span,
                   "cannot move out of '%s' because it is borrowed", name);
    } else if (active == LOAN_MUT) {
        diag_error(diags, "E0403", span,
                   "cannot use '%s' because it was mutably borrowed", name);
    }
}

static void release_consumed_operand(uint8_t *loans, size_t L,
                                     const bool *has_storage_dead,
                                     const MirOperand *op,
                                     MirLocalId keep_local) {
    if (op->kind != MIR_OP_COPY && op->kind != MIR_OP_MOVE) {
        return;
    }
    MirLocalId src = op->as.place.local;
    if (src >= L || src == keep_local) {
        return;
    }
    if (op->kind == MIR_OP_MOVE && !place_has_deref(&op->as.place)) {
        memset(&loans[src * L], LOAN_NONE, L);
    } else if (!has_storage_dead[src]) {
        memset(&loans[src * L], LOAN_NONE, L);
    }
}

static bool place_derefs_inner_shared_ref(const MirModule *mir,
                                          const MirFn *fn,
                                          const MirPlace *place) {
    if (place->local >= fn->local_count) {
        return false;
    }
    TypeId cur_ty = fn->locals[place->local].type;
    size_t derefs_seen = 0;
    for (size_t i = 0; i < place->proj_count; i++) {
        const MirProj *pr = &place->projs[i];
        if (pr->kind == MIR_PROJ_DEREF) {
            const Type *t = sema_get_type(mir->sema, cur_ty);
            if (derefs_seen > 0 && t != NULL && t->kind == TY_REF &&
                !t->ref_is_mut) {
                return true;
            }
            derefs_seen++;
        }
        cur_ty = pr->field_type;
    }
    return false;
}

static void loan_transfer_stmt(const MirModule *mir, const MirFn *fn,
                               uint8_t *loans, uint8_t *row_tmp, size_t L,
                               const bool *has_storage_dead,
                               const MirStmt *stmt, DiagBag *diags) {
    switch (stmt->kind) {
    case MIR_STMT_STORAGE_LIVE:
    case MIR_STMT_STORAGE_DEAD:
        if (stmt->drop_local < L) {
            memset(&loans[stmt->drop_local * L], LOAN_NONE, L);
        }
        return;
    case MIR_STMT_SCOPE_DROP:
        return;
    case MIR_STMT_PTR_WRITE:
        check_operand_loans(mir, fn, loans, L, &stmt->ptr_write.ptr, stmt->span,
                            diags);
        check_operand_loans(mir, fn, loans, L, &stmt->ptr_write.val, stmt->span,
                            diags);
        release_consumed_operand(loans, L, has_storage_dead,
                                 &stmt->ptr_write.ptr, UINT32_MAX);
        release_consumed_operand(loans, L, has_storage_dead,
                                 &stmt->ptr_write.val, UINT32_MAX);
        return;
    case MIR_STMT_DROP_IN_PLACE:
        check_operand_loans(mir, fn, loans, L, &stmt->drop_in_place.ptr,
                            stmt->span, diags);
        release_consumed_operand(loans, L, has_storage_dead,
                                 &stmt->drop_in_place.ptr, UINT32_MAX);
        return;
    case MIR_STMT_ASSIGN:
        break;
    }

    const MirRvalue *rv = &stmt->rhs;
    memset(row_tmp, LOAN_NONE, L);

    /* 1. Validate RHS borrows/reads/moves and compute new loans for lhs. */
    switch (rv->kind) {
    case MIR_RVAL_USE:
        check_operand_loans(mir, fn, loans, L, &rv->as.use_op, stmt->span,
                            diags);
        if ((rv->as.use_op.kind == MIR_OP_COPY ||
             rv->as.use_op.kind == MIR_OP_MOVE) &&
            !place_has_deref(&rv->as.use_op.as.place) &&
            rv->as.use_op.as.place.local < L) {
            MirLocalId src = rv->as.use_op.as.place.local;
            memcpy(row_tmp, &loans[src * L], L);
        }
        break;
    case MIR_RVAL_UNARY:
        check_operand_loans(mir, fn, loans, L, &rv->as.unary.operand,
                            stmt->span, diags);
        break;
    case MIR_RVAL_BINARY:
        check_operand_loans(mir, fn, loans, L, &rv->as.binary.lhs, stmt->span,
                            diags);
        check_operand_loans(mir, fn, loans, L, &rv->as.binary.rhs, stmt->span,
                            diags);
        break;
    case MIR_RVAL_DISCRIMINANT:
        check_operand_loans(mir, fn, loans, L, &rv->as.discr.operand,
                            stmt->span, diags);
        break;
    case MIR_RVAL_ARRAY_REPEAT:
        check_operand_loans(mir, fn, loans, L, &rv->as.array_repeat.elem,
                            stmt->span, diags);
        break;
    case MIR_RVAL_OPTION_TAKE:
        break;
    case MIR_RVAL_UNSIZE:
        check_operand_loans(mir, fn, loans, L, &rv->as.unsize.src, stmt->span,
                            diags);
        if ((rv->as.unsize.src.kind == MIR_OP_COPY ||
             rv->as.unsize.src.kind == MIR_OP_MOVE) &&
            !place_has_deref(&rv->as.unsize.src.as.place) &&
            rv->as.unsize.src.as.place.local < L) {
            MirLocalId src = rv->as.unsize.src.as.place.local;
            memcpy(row_tmp, &loans[src * L], L);
        }
        break;
    case MIR_RVAL_CAST:
        check_operand_loans(mir, fn, loans, L, &rv->as.cast.operand, stmt->span,
                            diags);
        break;
    case MIR_RVAL_SLICE_FROM_ARRAY:
        check_operand_loans(mir, fn, loans, L, &rv->as.slice_unsize.src,
                            stmt->span, diags);
        if ((rv->as.slice_unsize.src.kind == MIR_OP_COPY ||
             rv->as.slice_unsize.src.kind == MIR_OP_MOVE) &&
            !place_has_deref(&rv->as.slice_unsize.src.as.place) &&
            rv->as.slice_unsize.src.as.place.local < L) {
            MirLocalId src = rv->as.slice_unsize.src.as.place.local;
            memcpy(row_tmp, &loans[src * L], L);
        }
        break;
    case MIR_RVAL_SUBSLICE: {
        check_operand_loans(mir, fn, loans, L, &rv->as.subslice.start,
                            stmt->span, diags);
        if (rv->as.subslice.has_end) {
            check_operand_loans(mir, fn, loans, L, &rv->as.subslice.end,
                                stmt->span, diags);
        }
        bool is_mut = rv->as.subslice.dst_is_mut;
        uint8_t kind = is_mut ? LOAN_MUT : LOAN_SHARED;
        MirLocalId base = rv->as.subslice.base.local;
        if (base < L) {
            bool is_reborrow =
                rv->as.subslice.base_is_slice ||
                place_has_deref(&rv->as.subslice.base);
            if (!is_reborrow) {
                if (diags != NULL) {
                    uint8_t active =
                        target_loan_state(loans, L, base, (MirLocalId)L);
                    char fb[32];
                    const char *name =
                        local_display_name(mir, fn, base, fb, sizeof(fb));
                    if (is_mut) {
                        if (active == LOAN_MUT) {
                            diag_error(
                                diags, "E0403", stmt->span,
                                "cannot borrow '%s' as mutable more than once "
                                "at a time",
                                name);
                        } else if (active == LOAN_SHARED) {
                            diag_error(
                                diags, "E0403", stmt->span,
                                "cannot borrow '%s' as mutable because it is "
                                "also borrowed as immutable",
                                name);
                        }
                    } else if (active == LOAN_MUT) {
                        diag_error(
                            diags, "E0403", stmt->span,
                            "cannot borrow '%s' as immutable because it is "
                            "also borrowed as mutable",
                            name);
                    }
                }
                row_tmp[base] = kind;
            } else {
                /* Reborrow through slice/ref `base`: check conflict on `base`
                 * AND inherit/check any targets `base` borrows. */
                if (diags != NULL) {
                    uint8_t active =
                        target_loan_state(loans, L, base, (MirLocalId)L);
                    char fb[32];
                    const char *name =
                        local_display_name(mir, fn, base, fb, sizeof(fb));
                    if (is_mut && active != LOAN_NONE) {
                        diag_error(diags, "E0403", stmt->span,
                                   "cannot borrow '%s' as mutable because it "
                                   "is already borrowed",
                                   name);
                    } else if (!is_mut && active == LOAN_MUT) {
                        diag_error(diags, "E0403", stmt->span,
                                   "cannot borrow '%s' as immutable because it "
                                   "is also borrowed as mutable",
                                   name);
                    }
                }
                row_tmp[base] = kind;
                for (size_t t = 0; t < L; t++) {
                    if (loans[base * L + t] != LOAN_NONE) {
                        if (diags != NULL) {
                            uint8_t active = target_loan_state(
                                loans, L, (MirLocalId)t, base);
                            char fb[32];
                            const char *name = local_display_name(
                                mir, fn, (MirLocalId)t, fb, sizeof(fb));
                            if (is_mut && active != LOAN_NONE) {
                                diag_error(
                                    diags, "E0403", stmt->span,
                                    "cannot borrow '%s' as mutable because it "
                                    "is already borrowed",
                                    name);
                            } else if (!is_mut && active == LOAN_MUT) {
                                diag_error(
                                    diags, "E0403", stmt->span,
                                    "cannot borrow '%s' as immutable because "
                                    "it is also borrowed as mutable",
                                    name);
                            }
                        }
                        row_tmp[t] = kind;
                    }
                }
            }
        }
        break;
    }
    case MIR_RVAL_SLICE_LEN:
        check_operand_loans(mir, fn, loans, L, &rv->as.slice_len.operand,
                            stmt->span, diags);
        break;
    case MIR_RVAL_SLICE_PTR:
        break;
    case MIR_RVAL_PTR_OFFSET:
        check_operand_loans(mir, fn, loans, L, &rv->as.ptr_offset.ptr,
                            stmt->span, diags);
        check_operand_loans(mir, fn, loans, L, &rv->as.ptr_offset.offset,
                            stmt->span, diags);
        break;
    case MIR_RVAL_SLICE_FROM_RAW:
        check_operand_loans(mir, fn, loans, L, &rv->as.slice_from_raw.ptr,
                            stmt->span, diags);
        check_operand_loans(mir, fn, loans, L, &rv->as.slice_from_raw.len,
                            stmt->span, diags);
        break;
    case MIR_RVAL_PTR_READ:
        check_operand_loans(mir, fn, loans, L, &rv->as.ptr_read.ptr, stmt->span,
                            diags);
        break;
    case MIR_RVAL_AGGREGATE:
        for (size_t i = 0; i < rv->as.aggregate.field_count; i++) {
            const MirOperand *fop = &rv->as.aggregate.fields[i];
            check_operand_loans(mir, fn, loans, L, fop, stmt->span, diags);
            if ((fop->kind == MIR_OP_COPY || fop->kind == MIR_OP_MOVE) &&
                !place_has_deref(&fop->as.place) && fop->as.place.local < L) {
                MirLocalId src = fop->as.place.local;
                for (size_t t = 0; t < L; t++) {
                    row_tmp[t] = loan_join(row_tmp[t], loans[src * L + t]);
                }
            }
        }
        break;
    case MIR_RVAL_REF: {
        bool is_mut = rv->as.ref.is_mut;
        uint8_t kind = is_mut ? LOAN_MUT : LOAN_SHARED;
        MirLocalId base = rv->as.ref.place.local;
        if (!place_has_deref(&rv->as.ref.place)) {
            if (base < L) {
                if (diags != NULL) {
                    uint8_t active =
                        target_loan_state(loans, L, base, (MirLocalId)L);
                    char fb[32];
                    const char *name =
                        local_display_name(mir, fn, base, fb, sizeof(fb));
                    if (is_mut) {
                        if (active == LOAN_MUT) {
                            diag_error(
                                diags, "E0403", stmt->span,
                                "cannot borrow '%s' as mutable more than once "
                                "at a time",
                                name);
                        } else if (active == LOAN_SHARED) {
                            diag_error(
                                diags, "E0403", stmt->span,
                                "cannot borrow '%s' as mutable because it is "
                                "also borrowed as immutable",
                                name);
                        }
                    } else if (active == LOAN_MUT) {
                        diag_error(
                            diags, "E0403", stmt->span,
                            "cannot borrow '%s' as immutable because it is "
                            "also borrowed as mutable",
                            name);
                    }
                }
                row_tmp[base] = kind;
            }
        } else if (base < L) {
            /* Reborrow through reference `base`: freeze `base` itself (WARD-05)
             * unless the projection dereferences through an inner Copy `&T`
             * (like `&self.slice[i]` where `self.slice: &'a [T]`), AND
             * inherit/check any targets `base` borrows. */
            if (!place_derefs_inner_shared_ref(mir, fn, &rv->as.ref.place)) {
                if (diags != NULL) {
                    uint8_t active =
                        target_loan_state(loans, L, base, (MirLocalId)L);
                    char fb[32];
                    const char *name =
                        local_display_name(mir, fn, base, fb, sizeof(fb));
                    if (is_mut && active != LOAN_NONE) {
                        diag_error(
                            diags, "E0403", stmt->span,
                            "cannot borrow '%s' as mutable because it is "
                            "already borrowed",
                            name);
                    } else if (!is_mut && active == LOAN_MUT) {
                        diag_error(
                            diags, "E0403", stmt->span,
                            "cannot borrow '%s' as immutable because it is "
                            "also borrowed as mutable",
                            name);
                    }
                }
                row_tmp[base] = kind;
            }
            for (size_t t = 0; t < L; t++) {
                if (loans[base * L + t] != LOAN_NONE) {
                    if (diags != NULL) {
                        uint8_t active =
                            target_loan_state(loans, L, (MirLocalId)t, base);
                        char fb[32];
                        const char *name = local_display_name(
                            mir, fn, (MirLocalId)t, fb, sizeof(fb));
                        if (is_mut && active != LOAN_NONE) {
                            diag_error(
                                diags, "E0403", stmt->span,
                                "cannot borrow '%s' as mutable because it is "
                                "already borrowed",
                                name);
                        } else if (!is_mut && active == LOAN_MUT) {
                            diag_error(
                                diags, "E0403", stmt->span,
                                "cannot borrow '%s' as immutable because it is "
                                "also borrowed as mutable",
                                name);
                        }
                    }
                    row_tmp[t] = kind;
                }
            }
        }
        break;
    }
    }

    /* 2. Check LHS mutation against active loans on the target local. */
    if (diags != NULL && stmt->lhs.local >= 1 && stmt->lhs.local < L) {
        uint8_t active =
            target_loan_state(loans, L, stmt->lhs.local, (MirLocalId)L);
        if (active != LOAN_NONE) {
            char fb[32];
            const char *name =
                local_display_name(mir, fn, stmt->lhs.local, fb, sizeof(fb));
            diag_error(diags, "E0404", stmt->span,
                       "cannot assign to '%s' because it is borrowed", name);
        }
    }

    /* 3. Release consumed ephemeral temps / moved holders. */
    MirLocalId keep =
        (stmt->lhs.proj_count == 0) ? stmt->lhs.local : (MirLocalId)L;
    switch (rv->kind) {
    case MIR_RVAL_USE:
        release_consumed_operand(loans, L, has_storage_dead, &rv->as.use_op,
                                 keep);
        break;
    case MIR_RVAL_UNARY:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.unary.operand, keep);
        break;
    case MIR_RVAL_BINARY:
        release_consumed_operand(loans, L, has_storage_dead, &rv->as.binary.lhs,
                                 keep);
        release_consumed_operand(loans, L, has_storage_dead, &rv->as.binary.rhs,
                                 keep);
        break;
    case MIR_RVAL_DISCRIMINANT:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.discr.operand, keep);
        break;
    case MIR_RVAL_ARRAY_REPEAT:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.array_repeat.elem, keep);
        break;
    case MIR_RVAL_OPTION_TAKE:
        if (rv->as.opt_take.ref_local < L &&
            !has_storage_dead[rv->as.opt_take.ref_local] &&
            rv->as.opt_take.ref_local != keep) {
            memset(&loans[rv->as.opt_take.ref_local * L], LOAN_NONE, L);
        }
        break;
    case MIR_RVAL_UNSIZE:
        release_consumed_operand(loans, L, has_storage_dead, &rv->as.unsize.src,
                                 keep);
        break;
    case MIR_RVAL_CAST:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.cast.operand, keep);
        break;
    case MIR_RVAL_SLICE_FROM_ARRAY:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.slice_unsize.src, keep);
        break;
    case MIR_RVAL_SUBSLICE:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.subslice.start, keep);
        if (rv->as.subslice.has_end) {
            release_consumed_operand(loans, L, has_storage_dead,
                                     &rv->as.subslice.end, keep);
        }
        if ((rv->as.subslice.base_is_slice ||
             place_has_deref(&rv->as.subslice.base)) &&
            rv->as.subslice.base.local < L &&
            !has_storage_dead[rv->as.subslice.base.local] &&
            rv->as.subslice.base.local != keep) {
            memset(&loans[rv->as.subslice.base.local * L], LOAN_NONE, L);
        }
        break;
    case MIR_RVAL_SLICE_LEN:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.slice_len.operand, keep);
        break;
    case MIR_RVAL_SLICE_PTR:
        if (rv->as.slice_ptr.place.local < L &&
            !has_storage_dead[rv->as.slice_ptr.place.local] &&
            rv->as.slice_ptr.place.local != keep) {
            memset(&loans[rv->as.slice_ptr.place.local * L], LOAN_NONE, L);
        }
        break;
    case MIR_RVAL_PTR_OFFSET:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.ptr_offset.ptr, keep);
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.ptr_offset.offset, keep);
        break;
    case MIR_RVAL_SLICE_FROM_RAW:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.slice_from_raw.ptr, keep);
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.slice_from_raw.len, keep);
        break;
    case MIR_RVAL_PTR_READ:
        release_consumed_operand(loans, L, has_storage_dead,
                                 &rv->as.ptr_read.ptr, keep);
        break;
    case MIR_RVAL_AGGREGATE:
        for (size_t i = 0; i < rv->as.aggregate.field_count; i++) {
            release_consumed_operand(loans, L, has_storage_dead,
                                     &rv->as.aggregate.fields[i], keep);
        }
        break;
    case MIR_RVAL_REF:
        if (place_has_deref(&rv->as.ref.place) &&
            rv->as.ref.place.local < L &&
            !has_storage_dead[rv->as.ref.place.local] &&
            rv->as.ref.place.local != keep) {
            memset(&loans[rv->as.ref.place.local * L], LOAN_NONE, L);
        }
        break;
    }

    /* 4. Update lhs holder's loan row. */
    if (stmt->lhs.proj_count == 0 && stmt->lhs.local < L) {
        memcpy(&loans[stmt->lhs.local * L], row_tmp, L);
    }
}

static void loan_transfer_term(const MirModule *mir, const MirFn *fn,
                               uint8_t *loans, uint8_t *row_tmp, size_t L,
                               const bool *has_storage_dead,
                               const MirTerminator *term, DiagBag *diags) {
    if (term->kind == MIR_TERM_CALL) {
        const MirFn *callee = &mir->fns[term->as.call.callee_fn_id];
        bool ret_has_ref = type_contains_ref_rec(mir->sema, callee->ret_type, 0);
        memset(row_tmp, LOAN_NONE, L);

        for (size_t i = 0; i < term->as.call.arg_count; i++) {
            const MirOperand *aop = &term->as.call.args[i];
            check_operand_loans(mir, fn, loans, L, aop, term->span, diags);
            if (ret_has_ref &&
                (aop->kind == MIR_OP_COPY || aop->kind == MIR_OP_MOVE) &&
                !place_has_deref(&aop->as.place) && aop->as.place.local < L) {
                MirLocalId src = aop->as.place.local;
                for (size_t t = 0; t < L; t++) {
                    row_tmp[t] = loan_join(row_tmp[t], loans[src * L + t]);
                }
            }
        }
        MirLocalId dest = (term->as.call.dest.proj_count == 0)
                              ? term->as.call.dest.local
                              : (MirLocalId)L;
        for (size_t i = 0; i < term->as.call.arg_count; i++) {
            release_consumed_operand(loans, L, has_storage_dead,
                                     &term->as.call.args[i], dest);
        }
        if (dest < L) {
            memcpy(&loans[dest * L], row_tmp, L);
        }
    } else if (term->kind == MIR_TERM_CALL_DYN) {
        const SemaTrait *tr =
            sema_get_trait(mir->sema, term->as.call_dyn.trait_id);
        TypeId ret_ty =
            (tr != NULL && term->as.call_dyn.method_idx < tr->method_count)
                ? tr->methods[term->as.call_dyn.method_idx].ret_type
                : TYPE_UNIT;
        bool ret_has_ref = type_contains_ref_rec(mir->sema, ret_ty, 0);
        memset(row_tmp, LOAN_NONE, L);

        const MirOperand *rop = &term->as.call_dyn.receiver;
        check_operand_loans(mir, fn, loans, L, rop, term->span, diags);
        if (ret_has_ref &&
            (rop->kind == MIR_OP_COPY || rop->kind == MIR_OP_MOVE) &&
            !place_has_deref(&rop->as.place) && rop->as.place.local < L) {
            MirLocalId src = rop->as.place.local;
            for (size_t t = 0; t < L; t++) {
                row_tmp[t] = loan_join(row_tmp[t], loans[src * L + t]);
            }
        }
        for (size_t i = 0; i < term->as.call_dyn.arg_count; i++) {
            const MirOperand *aop = &term->as.call_dyn.args[i];
            check_operand_loans(mir, fn, loans, L, aop, term->span, diags);
            if (ret_has_ref &&
                (aop->kind == MIR_OP_COPY || aop->kind == MIR_OP_MOVE) &&
                !place_has_deref(&aop->as.place) && aop->as.place.local < L) {
                MirLocalId src = aop->as.place.local;
                for (size_t t = 0; t < L; t++) {
                    row_tmp[t] = loan_join(row_tmp[t], loans[src * L + t]);
                }
            }
        }
        MirLocalId dest = (term->as.call_dyn.dest.proj_count == 0)
                              ? term->as.call_dyn.dest.local
                              : (MirLocalId)L;
        release_consumed_operand(loans, L, has_storage_dead,
                                 &term->as.call_dyn.receiver, dest);
        for (size_t i = 0; i < term->as.call_dyn.arg_count; i++) {
            release_consumed_operand(loans, L, has_storage_dead,
                                     &term->as.call_dyn.args[i], dest);
        }
        if (dest < L) {
            memcpy(&loans[dest * L], row_tmp, L);
        }
    } else if (term->kind == MIR_TERM_CALL_INDIRECT) {
        bool ret_has_ref =
            type_contains_ref_rec(mir->sema, term->as.call_indirect.ret_type, 0);
        memset(row_tmp, LOAN_NONE, L);
        check_operand_loans(mir, fn, loans, L, &term->as.call_indirect.callee,
                            term->span, diags);
        for (size_t i = 0; i < term->as.call_indirect.arg_count; i++) {
            const MirOperand *aop = &term->as.call_indirect.args[i];
            check_operand_loans(mir, fn, loans, L, aop, term->span, diags);
            if (ret_has_ref &&
                (aop->kind == MIR_OP_COPY || aop->kind == MIR_OP_MOVE) &&
                !place_has_deref(&aop->as.place) && aop->as.place.local < L) {
                MirLocalId src = aop->as.place.local;
                for (size_t t = 0; t < L; t++) {
                    row_tmp[t] = loan_join(row_tmp[t], loans[src * L + t]);
                }
            }
        }
        MirLocalId dest = (term->as.call_indirect.dest.proj_count == 0 &&
                           term->as.call_indirect.dest.local < L)
                              ? term->as.call_indirect.dest.local
                              : (MirLocalId)L;
        for (size_t i = 0; i < term->as.call_indirect.arg_count; i++) {
            release_consumed_operand(loans, L, has_storage_dead,
                                     &term->as.call_indirect.args[i], dest);
        }
        if (dest < L) {
            memcpy(&loans[dest * L], row_tmp, L);
        }
    } else if (term->kind == MIR_TERM_SWITCH_INT) {
        check_operand_loans(mir, fn, loans, L, &term->as.switch_int.discr,
                            term->span, diags);
        release_consumed_operand(loans, L, has_storage_dead,
                                 &term->as.switch_int.discr, (MirLocalId)L);
    }
}

static bool join_loan_succ(uint8_t *in_loans, bool *reachable, size_t LL,
                           MirBlockId succ, const uint8_t *src_out) {
    bool changed = false;
    if (!reachable[succ]) {
        reachable[succ] = true;
        changed = true;
    }
    uint8_t *dst = &in_loans[(size_t)succ * LL];
    for (size_t i = 0; i < LL; i++) {
        uint8_t j = loan_join(dst[i], src_out[i]);
        if (j != dst[i]) {
            dst[i] = j;
            changed = true;
        }
    }
    return changed;
}

static void borrowck_loans_fn(const MirModule *mir, const MirFn *fn,
                              DiagBag *diags) {
    if (fn->is_extern || fn->block_count == 0 || fn->local_count <= 1) {
        return;
    }

    size_t B = fn->block_count;
    size_t L = fn->local_count;
    size_t LL = 0;
    size_t BLL = 0;

    uint8_t *in_loans = NULL;
    uint8_t *cur_loans = NULL;
    uint8_t *row_tmp = NULL;
    bool *reachable = NULL;
    bool *has_storage_dead = NULL;
    if (!safe_mul_size(L, L, &LL) || !safe_mul_size(B, LL, &BLL)) {
        report_borrowck_oom(mir, fn, diags);
        goto cleanup;
    }
    in_loans = calloc(BLL, sizeof(uint8_t));
    cur_loans = calloc(LL, sizeof(uint8_t));
    row_tmp = calloc(L, sizeof(uint8_t));
    reachable = calloc(B, sizeof(bool));
    has_storage_dead = calloc(L, sizeof(bool));
    if (in_loans == NULL || cur_loans == NULL || row_tmp == NULL ||
        reachable == NULL || has_storage_dead == NULL) {
        report_borrowck_oom(mir, fn, diags);
        goto cleanup;
    }

    /* Identify locals with explicit lexical StorageDead markers (plus params). */
    for (size_t l = 1; l <= fn->param_count && l < L; l++) {
        has_storage_dead[l] = true;
    }
    for (size_t bb = 0; bb < B; bb++) {
        const MirBlock *blk = &fn->blocks[bb];
        for (size_t s = 0; s < blk->stmt_count; s++) {
            if (blk->stmts[s].kind == MIR_STMT_STORAGE_DEAD &&
                blk->stmts[s].drop_local < L) {
                has_storage_dead[blk->stmts[s].drop_local] = true;
            }
        }
    }

    /* 1. Forward CFG fixed-point iteration (silent). */
    reachable[0] = true;
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t bb = 0; bb < B; bb++) {
            if (!reachable[bb]) {
                continue;
            }
            const MirBlock *blk = &fn->blocks[bb];
            memcpy(cur_loans, &in_loans[bb * LL], LL);
            for (size_t s = 0; s < blk->stmt_count; s++) {
                loan_transfer_stmt(mir, fn, cur_loans, row_tmp, L,
                                   has_storage_dead, &blk->stmts[s], NULL);
            }
            loan_transfer_term(mir, fn, cur_loans, row_tmp, L, has_storage_dead,
                               &blk->term, NULL);

            switch (blk->term.kind) {
            case MIR_TERM_GOTO:
                if (join_loan_succ(in_loans, reachable, LL,
                                   blk->term.as.goto_t.target, cur_loans)) {
                    changed = true;
                }
                break;
            case MIR_TERM_SWITCH_INT:
                if (join_loan_succ(in_loans, reachable, LL,
                                   blk->term.as.switch_int.true_bb,
                                   cur_loans)) {
                    changed = true;
                }
                if (join_loan_succ(in_loans, reachable, LL,
                                   blk->term.as.switch_int.false_bb,
                                   cur_loans)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL:
                if (join_loan_succ(in_loans, reachable, LL,
                                   blk->term.as.call.target, cur_loans)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL_DYN:
                if (join_loan_succ(in_loans, reachable, LL,
                                   blk->term.as.call_dyn.target, cur_loans)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL_INDIRECT:
                if (join_loan_succ(in_loans, reachable, LL,
                                   blk->term.as.call_indirect.target,
                                   cur_loans)) {
                    changed = true;
                }
                break;
            case MIR_TERM_DROP:
                if (join_loan_succ(in_loans, reachable, LL,
                                   blk->term.as.drop.target, cur_loans)) {
                    changed = true;
                }
                break;
            case MIR_TERM_RETURN:
            case MIR_TERM_UNSET:
                break;
            }
        }
    }

    /* 2. Single verification pass emitting aliasing/mutability diagnostics. */
    for (size_t bb = 0; bb < B; bb++) {
        if (!reachable[bb]) {
            continue;
        }
        const MirBlock *blk = &fn->blocks[bb];
        memcpy(cur_loans, &in_loans[bb * LL], LL);
        for (size_t s = 0; s < blk->stmt_count; s++) {
            loan_transfer_stmt(mir, fn, cur_loans, row_tmp, L, has_storage_dead,
                               &blk->stmts[s], diags);
        }
        loan_transfer_term(mir, fn, cur_loans, row_tmp, L, has_storage_dead,
                           &blk->term, diags);
    }

cleanup:
    free(in_loans);
    free(cur_loans);
    free(row_tmp);
    free(reachable);
    free(has_storage_dead);
}

/* ---------- Pass 3: Lexical Lifetimes & Dangling Reference Prevention ---------- */

enum {
    ORIG_NONE = 0,
    ORIG_STACK_ADDR = 1,     /* Points to stack local/param `t` */
    ORIG_PARAM_INCOMPAT = 2, /* Referent from param `t` whose lifetime cannot escape to return */
    ORIG_PARAM_REF = 4,      /* Holds reference derived from param `t` */
    ORIG_EXT_PARAM = 8,      /* Mutable ref reaching caller storage of param `t` */
    ORIG_EXT_STATIC = 16     /* Mutable ref reaching `'static` storage (column 0) */
};

static bool type_contains_mut_ref_rec(const SemaModule *sema, TypeId id,
                                      int depth) {
    if (depth > 32) {
        return false;
    }
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        return false;
    }
    switch (t->kind) {
    case TY_REF:
        return t->ref_is_mut ||
               type_contains_mut_ref_rec(sema, t->ref_inner, depth + 1);
    case TY_OPTION:
        return type_contains_mut_ref_rec(sema, t->opt_inner, depth + 1);
    case TY_RESULT:
        return type_contains_mut_ref_rec(sema, t->res_ok, depth + 1) ||
               type_contains_mut_ref_rec(sema, t->res_err, depth + 1);
    case TY_ARRAY:
        return type_contains_mut_ref_rec(sema, t->array_elem, depth + 1);
    case TY_SLICE:
        return type_contains_mut_ref_rec(sema, t->slice_elem, depth + 1);
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        if (s == NULL) {
            return false;
        }
        for (size_t i = 0; i < s->field_count; i++) {
            if (type_contains_mut_ref_rec(sema, s->fields[i].type, depth + 1)) {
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
        for (size_t v = 0; v < e->variant_count; v++) {
            for (size_t p = 0; p < e->variants[v].payload_count; p++) {
                if (type_contains_mut_ref_rec(sema,
                                              e->variants[v].payload_types[p],
                                              depth + 1)) {
                    return true;
                }
            }
        }
        return false;
    }
    default:
        return false;
    }
}

static bool type_has_mut_ref_to_ref_rec(const SemaModule *sema, TypeId id,
                                        int depth) {
    if (depth > 32) {
        return false;
    }
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        return false;
    }
    switch (t->kind) {
    case TY_REF:
        if (t->ref_is_mut && type_contains_ref_rec(sema, t->ref_inner, 0)) {
            return true;
        }
        return type_has_mut_ref_to_ref_rec(sema, t->ref_inner, depth + 1);
    case TY_OPTION:
        return type_has_mut_ref_to_ref_rec(sema, t->opt_inner, depth + 1);
    case TY_RESULT:
        return type_has_mut_ref_to_ref_rec(sema, t->res_ok, depth + 1) ||
               type_has_mut_ref_to_ref_rec(sema, t->res_err, depth + 1);
    case TY_ARRAY:
        return type_has_mut_ref_to_ref_rec(sema, t->array_elem, depth + 1);
    case TY_SLICE:
        return type_has_mut_ref_to_ref_rec(sema, t->slice_elem, depth + 1);
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        if (s == NULL) {
            return false;
        }
        for (size_t i = 0; i < s->field_count; i++) {
            if (type_has_mut_ref_to_ref_rec(sema, s->fields[i].type,
                                            depth + 1)) {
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
        for (size_t v = 0; v < e->variant_count; v++) {
            for (size_t p = 0; p < e->variants[v].payload_count; p++) {
                if (type_has_mut_ref_to_ref_rec(
                        sema, e->variants[v].payload_types[p], depth + 1)) {
                    return true;
                }
            }
        }
        return false;
    }
    default:
        return false;
    }
}

static size_t type_ref_depth_rec(const SemaModule *sema, TypeId id, int depth) {
    if (depth > 32) {
        return 0;
    }
    const Type *t = sema_get_type(sema, id);
    if (t == NULL) {
        return 0;
    }
    switch (t->kind) {
    case TY_REF:
        return 1 + type_ref_depth_rec(sema, t->ref_inner, depth + 1);
    case TY_OPTION:
        return type_ref_depth_rec(sema, t->opt_inner, depth + 1);
    case TY_RESULT: {
        size_t a = type_ref_depth_rec(sema, t->res_ok, depth + 1);
        size_t b = type_ref_depth_rec(sema, t->res_err, depth + 1);
        return a > b ? a : b;
    }
    case TY_ARRAY:
        return type_ref_depth_rec(sema, t->array_elem, depth + 1);
    case TY_SLICE:
        return type_ref_depth_rec(sema, t->slice_elem, depth + 1);
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        if (s == NULL) {
            return 0;
        }
        size_t best = 0;
        for (size_t i = 0; i < s->field_count; i++) {
            size_t d = type_ref_depth_rec(sema, s->fields[i].type, depth + 1);
            if (d > best) {
                best = d;
            }
        }
        return best;
    }
    case TY_ENUM: {
        const SemaEnum *e = sema_get_enum(sema, t->def_id);
        if (e == NULL) {
            return 0;
        }
        size_t best = 0;
        for (size_t v = 0; v < e->variant_count; v++) {
            for (size_t p = 0; p < e->variants[v].payload_count; p++) {
                size_t d = type_ref_depth_rec(
                    sema, e->variants[v].payload_types[p], depth + 1);
                if (d > best) {
                    best = d;
                }
            }
        }
        return best;
    }
    default:
        return 0;
    }
}

static size_t place_deref_count(const MirPlace *place) {
    size_t n = 0;
    for (size_t i = 0; i < place->proj_count; i++) {
        if (place->projs[i].kind == MIR_PROJ_DEREF) {
            n++;
        }
    }
    return n;
}

typedef struct LtScratch {
    uint8_t *row_tmp;
    uint8_t *cur_set;
    uint8_t *next_set;
    uint8_t *ext_params;
} LtScratch;

static bool lt_collect_arg_origins(const uint8_t *origins, LtScratch *sc,
                                   size_t L, MirLocalId src_local,
                                   size_t extra_derefs, uint8_t *out_row) {
    if (src_local >= L) {
        return false;
    }
    bool any = false;
    if (extra_derefs == 0) {
        for (size_t t = 0; t < L; t++) {
            if (origins[src_local * L + t] != ORIG_NONE) {
                out_row[t] |= origins[src_local * L + t];
                any = true;
            }
        }
        return any;
    }

    memset(sc->cur_set, 0, L);
    sc->cur_set[src_local] = 1;
    for (size_t step = 0; step < extra_derefs; step++) {
        memset(sc->next_set, 0, L);
        for (size_t u = 0; u < L; u++) {
            if (!sc->cur_set[u]) {
                continue;
            }
            for (size_t k = 0; k < L; k++) {
                uint8_t o = origins[u * L + k];
                if ((o & ORIG_STACK_ADDR) != 0) {
                    sc->next_set[k] = 1;
                }
                if ((o & (ORIG_PARAM_REF | ORIG_PARAM_INCOMPAT)) != 0) {
                    out_row[k] |= (uint8_t)(o & (ORIG_PARAM_REF |
                                                 ORIG_PARAM_INCOMPAT));
                    any = true;
                }
            }
        }
        memcpy(sc->cur_set, sc->next_set, L);
    }

    for (size_t u = 0; u < L; u++) {
        if (!sc->cur_set[u]) {
            continue;
        }
        for (size_t t = 0; t < L; t++) {
            if (origins[u * L + t] != ORIG_NONE) {
                out_row[t] |= origins[u * L + t];
                any = true;
            }
        }
    }
    return any;
}

static void lt_write_through_deref(const MirModule *mir, const MirFn *fn,
                                   uint8_t *origins, const uint8_t *val_orig,
                                   size_t L, MirLocalId ptr_local,
                                   size_t deref_count, Span span,
                                   DiagBag *diags, LtScratch *sc) {
    if (ptr_local >= L || deref_count == 0) {
        return;
    }
    bool any_val_orig = false;
    for (size_t t = 0; t < L; t++) {
        if ((val_orig[t] &
             (ORIG_STACK_ADDR | ORIG_PARAM_INCOMPAT | ORIG_PARAM_REF)) != 0) {
            any_val_orig = true;
            break;
        }
    }
    if (!any_val_orig) {
        return;
    }

    memset(sc->cur_set, 0, L);
    memset(sc->ext_params, 0, L);
    sc->cur_set[ptr_local] = 1;
    bool hits_static = false;

    for (size_t step = 0; step < deref_count; step++) {
        memset(sc->next_set, 0, L);
        for (size_t u = 0; u < L; u++) {
            if (!sc->cur_set[u]) {
                continue;
            }
            for (size_t k = 0; k < L; k++) {
                uint8_t o = origins[u * L + k];
                if ((o & ORIG_STACK_ADDR) != 0) {
                    sc->next_set[k] = 1;
                }
                if ((o & ORIG_EXT_PARAM) != 0) {
                    sc->ext_params[k] = 1;
                }
                if ((o & ORIG_EXT_STATIC) != 0) {
                    hits_static = true;
                }
            }
        }
        memcpy(sc->cur_set, sc->next_set, L);
    }

    const SemaFn *sfn = &mir->sema->fns[fn->id];

    /* 1. Writing into `'static` storage (e.g. `static mut`). */
    if (hits_static && diags != NULL) {
        for (size_t t = 0; t < L; t++) {
            if ((val_orig[t] & ORIG_STACK_ADDR) != 0) {
                uint32_t t_depth = fn->locals[t].scope_depth;
                if (t_depth != UINT32_MAX && t_depth > 0) {
                    char fb[32];
                    const char *name = local_display_name(
                        mir, fn, (MirLocalId)t, fb, sizeof(fb));
                    diag_error(diags, "E0405", span,
                               "'%s' does not live long enough", name);
                }
            } else if ((val_orig[t] & ORIG_PARAM_REF) != 0 && t >= 1 &&
                       t <= fn->param_count) {
                if (sfn->param_is_static_ref == NULL ||
                    !sfn->param_is_static_ref[t - 1]) {
                    char fb[32];
                    const char *name = local_display_name(
                        mir, fn, (MirLocalId)t, fb, sizeof(fb));
                    diag_error(diags, "E0405", span,
                               "borrowed data from parameter '%s' cannot "
                               "escape into 'static' storage",
                               name);
                }
            }
        }
    }

    /* 2. Writing into caller storage reached via a `&mut` parameter. */
    for (size_t ep = 1; ep <= fn->param_count && ep < L; ep++) {
        if (!sc->ext_params[ep]) {
            continue;
        }
        if (diags == NULL) {
            continue;
        }
        for (size_t t = 0; t < L; t++) {
            if ((val_orig[t] & ORIG_STACK_ADDR) != 0) {
                uint32_t t_depth = fn->locals[t].scope_depth;
                if (t_depth != UINT32_MAX && t_depth > 0) {
                    char fb[32];
                    const char *name = local_display_name(
                        mir, fn, (MirLocalId)t, fb, sizeof(fb));
                    diag_error(diags, "E0405", span,
                               "'%s' does not live long enough", name);
                }
            } else if ((val_orig[t] & ORIG_PARAM_REF) != 0 && t >= 1 &&
                       t <= fn->param_count) {
                bool allowed =
                    (sfn->param_can_write_to != NULL &&
                     sfn->param_can_write_to[(ep - 1) * fn->param_count +
                                             (t - 1)]);
                if (!allowed) {
                    char fb_src[32];
                    char fb_dst[32];
                    const char *src_name = local_display_name(
                        mir, fn, (MirLocalId)t, fb_src, sizeof(fb_src));
                    const char *dst_name = local_display_name(
                        mir, fn, (MirLocalId)ep, fb_dst, sizeof(fb_dst));
                    diag_error(diags, "E0405", span,
                               "borrowed data from parameter '%s' escapes "
                               "into parameter '%s' with incompatible lifetime",
                               src_name, dst_name);
                }
            }
        }
    }

    /* 3. Writing into local stack slots reached through pointer indirection. */
    for (size_t dst = 0; dst < L; dst++) {
        if (!sc->cur_set[dst]) {
            continue;
        }
        if (!type_contains_ref_rec(mir->sema, fn->locals[dst].type, 0)) {
            continue;
        }
        uint32_t dst_depth = fn->locals[dst].scope_depth;
        for (size_t t = 0; t < L; t++) {
            uint8_t bits = val_orig[t];
            if (bits == ORIG_NONE) {
                continue;
            }
            if ((bits & ORIG_STACK_ADDR) != 0) {
                uint32_t t_depth = fn->locals[t].scope_depth;
                if (t_depth != UINT32_MAX && t_depth > dst_depth) {
                    if (diags != NULL) {
                        char fb[32];
                        const char *name = local_display_name(
                            mir, fn, (MirLocalId)t, fb, sizeof(fb));
                        diag_error(diags, "E0405", span,
                                   "'%s' does not live long enough", name);
                    }
                    bits &= (uint8_t)(~ORIG_STACK_ADDR);
                }
            }
            origins[dst * L + t] |= bits;
        }
    }
}

static TypeId mir_place_type(const MirFn *fn, const MirPlace *place) {
    if (place->proj_count > 0) {
        return place->projs[place->proj_count - 1].field_type;
    }
    if (place->local < fn->local_count) {
        return fn->locals[place->local].type;
    }
    return TYPE_ERROR;
}

static void lt_transfer_stmt(const MirModule *mir, const MirFn *fn,
                             uint8_t *origins, LtScratch *sc, size_t L,
                             const bool *has_storage_dead, const MirStmt *stmt,
                             DiagBag *diags) {
    if (stmt->kind == MIR_STMT_STORAGE_LIVE) {
        if (stmt->drop_local < L) {
            memset(&origins[stmt->drop_local * L], ORIG_NONE, L);
        }
        return;
    }
    if (stmt->kind == MIR_STMT_STORAGE_DEAD) {
        MirLocalId dead_loc = stmt->drop_local;
        if (dead_loc < L) {
            if (diags != NULL && dead_loc >= 1) {
                uint32_t dead_depth = fn->locals[dead_loc].scope_depth;
                for (size_t h = 1; h < L; h++) {
                    if (h == dead_loc || !has_storage_dead[h]) {
                        continue;
                    }
                    if ((origins[h * L + dead_loc] & ORIG_STACK_ADDR) != 0 &&
                        fn->locals[h].scope_depth <= dead_depth) {
                        char fb[32];
                        const char *name = local_display_name(
                            mir, fn, dead_loc, fb, sizeof(fb));
                        diag_error(diags, "E0405", stmt->span,
                                   "'%s' does not live long enough", name);
                    }
                }
            }
            memset(&origins[dead_loc * L], ORIG_NONE, L);
        }
        return;
    }
    if (stmt->kind != MIR_STMT_ASSIGN) {
        return;
    }

    uint8_t *row_tmp = sc->row_tmp;
    const MirRvalue *rv = &stmt->rhs;
    memset(row_tmp, ORIG_NONE, L);

    switch (rv->kind) {
    case MIR_RVAL_REF: {
        MirLocalId base = rv->as.ref.place.local;
        if (base < L) {
            if (!place_has_deref(&rv->as.ref.place)) {
                row_tmp[base] |= ORIG_STACK_ADDR;
            } else {
                memcpy(row_tmp, &origins[base * L], L);
            }
        }
        break;
    }
    case MIR_RVAL_USE:
        if ((rv->as.use_op.kind == MIR_OP_COPY ||
             rv->as.use_op.kind == MIR_OP_MOVE) &&
            rv->as.use_op.as.place.local < L) {
            TypeId pty = mir_place_type(fn, &rv->as.use_op.as.place);
            if (type_contains_ref_rec(mir->sema, pty, 0)) {
                MirLocalId src = rv->as.use_op.as.place.local;
                memcpy(row_tmp, &origins[src * L], L);
            }
        } else if (rv->as.use_op.kind == MIR_OP_CONST &&
                   rv->as.use_op.as.constant.kind ==
                       MIR_CONST_NAMED_STATIC_REF &&
                   type_contains_mut_ref_rec(mir->sema,
                                             rv->as.use_op.as.constant.type,
                                             0)) {
            row_tmp[0] |= ORIG_EXT_STATIC;
        }
        break;
    case MIR_RVAL_UNSIZE:
        if ((rv->as.unsize.src.kind == MIR_OP_COPY ||
             rv->as.unsize.src.kind == MIR_OP_MOVE) &&
            rv->as.unsize.src.as.place.local < L) {
            MirLocalId src = rv->as.unsize.src.as.place.local;
            memcpy(row_tmp, &origins[src * L], L);
        }
        break;
    case MIR_RVAL_SLICE_FROM_ARRAY:
        if ((rv->as.slice_unsize.src.kind == MIR_OP_COPY ||
             rv->as.slice_unsize.src.kind == MIR_OP_MOVE) &&
            rv->as.slice_unsize.src.as.place.local < L) {
            MirLocalId src = rv->as.slice_unsize.src.as.place.local;
            memcpy(row_tmp, &origins[src * L], L);
        }
        break;
    case MIR_RVAL_SUBSLICE: {
        MirLocalId base = rv->as.subslice.base.local;
        if (base < L) {
            if (!rv->as.subslice.base_is_slice &&
                !place_has_deref(&rv->as.subslice.base)) {
                row_tmp[base] |= ORIG_STACK_ADDR;
            } else {
                memcpy(row_tmp, &origins[base * L], L);
            }
        }
        break;
    }
    case MIR_RVAL_AGGREGATE:
        for (size_t i = 0; i < rv->as.aggregate.field_count; i++) {
            const MirOperand *fop = &rv->as.aggregate.fields[i];
            if ((fop->kind == MIR_OP_COPY || fop->kind == MIR_OP_MOVE) &&
                fop->as.place.local < L) {
                TypeId pty = mir_place_type(fn, &fop->as.place);
                if (type_contains_ref_rec(mir->sema, pty, 0)) {
                    MirLocalId src = fop->as.place.local;
                    for (size_t t = 0; t < L; t++) {
                        row_tmp[t] |= origins[src * L + t];
                    }
                }
            }
        }
        break;
    case MIR_RVAL_ARRAY_REPEAT: {
        const MirOperand *eop = &rv->as.array_repeat.elem;
        if ((eop->kind == MIR_OP_COPY || eop->kind == MIR_OP_MOVE) &&
            eop->as.place.local < L) {
            TypeId pty = mir_place_type(fn, &eop->as.place);
            if (type_contains_ref_rec(mir->sema, pty, 0)) {
                MirLocalId src = eop->as.place.local;
                memcpy(row_tmp, &origins[src * L], L);
            }
        }
        break;
    }
    case MIR_RVAL_OPTION_TAKE:
        (void)lt_collect_arg_origins(origins, sc, L, rv->as.opt_take.ref_local,
                                     1, row_tmp);
        break;
    default:
        break;
    }

    size_t lhs_derefs = place_deref_count(&stmt->lhs);
    if (lhs_derefs > 0) {
        lt_write_through_deref(mir, fn, origins, row_tmp, L, stmt->lhs.local,
                               lhs_derefs, stmt->span, diags, sc);
        return;
    }

    MirLocalId dst = stmt->lhs.local;
    if (dst < L) {
        uint32_t dst_depth = fn->locals[dst].scope_depth;
        for (size_t t = 0; t < L; t++) {
            if (row_tmp[t] == ORIG_NONE) {
                continue;
            }
            if ((row_tmp[t] & ORIG_STACK_ADDR) != 0) {
                uint32_t t_depth = fn->locals[t].scope_depth;
                if (t_depth != UINT32_MAX && t_depth > dst_depth) {
                    if (diags != NULL) {
                        char fb[32];
                        const char *name = local_display_name(
                            mir, fn, (MirLocalId)t, fb, sizeof(fb));
                        if (dst == 0) {
                            if (t >= 1 && t <= fn->param_count) {
                                diag_error(diags, "E0405", stmt->span,
                                           "cannot return reference to "
                                           "function parameter '%s'",
                                           name);
                            } else {
                                diag_error(diags, "E0405", stmt->span,
                                           "cannot return reference to local "
                                           "variable '%s'",
                                           name);
                            }
                        } else {
                            diag_error(diags, "E0405", stmt->span,
                                       "'%s' does not live long enough", name);
                        }
                    }
                    /* Clear already-reported escape bit to avoid duplicate StorageDead error. */
                    row_tmp[t] &= (uint8_t)(~ORIG_STACK_ADDR);
                }
            }
            if ((row_tmp[t] & ORIG_PARAM_INCOMPAT) != 0 && dst == 0) {
                if (diags != NULL) {
                    char fb[32];
                    const char *name = local_display_name(
                        mir, fn, (MirLocalId)t, fb, sizeof(fb));
                    diag_error(diags, "E0405", stmt->span,
                               "borrowed data from parameter '%s' escapes "
                               "outside of function with incompatible lifetime",
                               name);
                }
            }
        }

        if (stmt->lhs.proj_count == 0) {
            memcpy(&origins[dst * L], row_tmp, L);
        } else {
            for (size_t t = 0; t < L; t++) {
                origins[dst * L + t] |= row_tmp[t];
            }
        }
    }
}

static void lt_propagate_call_outparams(const MirModule *mir, const MirFn *fn,
                                        uint8_t *origins, LtScratch *sc,
                                        size_t L, const MirOperand *args,
                                        size_t arg_count,
                                        const bool *param_can_write_to,
                                        size_t matrix_n, Span span,
                                        DiagBag *diags) {
    for (size_t i = 0; i < arg_count; i++) {
        const MirOperand *ai = &args[i];
        if ((ai->kind != MIR_OP_COPY && ai->kind != MIR_OP_MOVE) ||
            ai->as.place.local >= L) {
            continue;
        }
        TypeId pty_i = mir_place_type(fn, &ai->as.place);
        if (!type_has_mut_ref_to_ref_rec(mir->sema, pty_i, 0)) {
            continue;
        }
        size_t dst_ref_depth = type_ref_depth_rec(mir->sema, pty_i, 0);
        size_t dst_inner_depth = dst_ref_depth > 0 ? dst_ref_depth - 1 : 0;

        memset(sc->row_tmp, ORIG_NONE, L);
        bool any = false;
        for (size_t j = 0; j < arg_count; j++) {
            if (j == i) {
                continue;
            }
            if (param_can_write_to != NULL && i < matrix_n && j < matrix_n &&
                !param_can_write_to[i * matrix_n + j]) {
                continue;
            }
            const MirOperand *aj = &args[j];
            if ((aj->kind != MIR_OP_COPY && aj->kind != MIR_OP_MOVE) ||
                aj->as.place.local >= L) {
                continue;
            }
            TypeId pty_j = mir_place_type(fn, &aj->as.place);
            if (!type_contains_ref_rec(mir->sema, pty_j, 0)) {
                continue;
            }
            size_t src_ref_depth = type_ref_depth_rec(mir->sema, pty_j, 0);
            size_t extra_derefs =
                (src_ref_depth > dst_inner_depth)
                    ? (src_ref_depth - dst_inner_depth)
                    : 0;
            if (lt_collect_arg_origins(origins, sc, L, aj->as.place.local,
                                       extra_derefs +
                                           place_deref_count(&aj->as.place),
                                       sc->row_tmp)) {
                any = true;
            }
        }
        if (any) {
            lt_write_through_deref(mir, fn, origins, sc->row_tmp, L,
                                   ai->as.place.local,
                                   1 + place_deref_count(&ai->as.place), span,
                                   diags, sc);
        }
    }
}

static void lt_transfer_term(const MirModule *mir, const MirFn *fn,
                             uint8_t *origins, LtScratch *sc, size_t L,
                             const MirTerminator *term, DiagBag *diags) {
    uint8_t *row_tmp = sc->row_tmp;
    if (term->kind == MIR_TERM_CALL_DYN) {
        lt_propagate_call_outparams(mir, fn, origins, sc, L,
                                    term->as.call_dyn.args,
                                    term->as.call_dyn.arg_count, NULL, 0,
                                    term->span, diags);
        /* Receiver `&dyn`/`&mut dyn` may also flow references into `&mut` out-params. */
        const MirOperand *rop_out = &term->as.call_dyn.receiver;
        if ((rop_out->kind == MIR_OP_COPY || rop_out->kind == MIR_OP_MOVE) &&
            rop_out->as.place.local < L) {
            for (size_t i = 0; i < term->as.call_dyn.arg_count; i++) {
                const MirOperand *ai = &term->as.call_dyn.args[i];
                if ((ai->kind != MIR_OP_COPY && ai->kind != MIR_OP_MOVE) ||
                    ai->as.place.local >= L) {
                    continue;
                }
                TypeId pty_i = mir_place_type(fn, &ai->as.place);
                if (!type_has_mut_ref_to_ref_rec(mir->sema, pty_i, 0)) {
                    continue;
                }
                memset(sc->row_tmp, ORIG_NONE, L);
                if (lt_collect_arg_origins(
                        origins, sc, L, rop_out->as.place.local,
                        place_deref_count(&rop_out->as.place), sc->row_tmp)) {
                    lt_write_through_deref(
                        mir, fn, origins, sc->row_tmp, L, ai->as.place.local,
                        1 + place_deref_count(&ai->as.place), term->span, diags,
                        sc);
                }
            }
        }
        const SemaTrait *tr =
            sema_get_trait(mir->sema, term->as.call_dyn.trait_id);
        TypeId ret_ty =
            (tr != NULL && term->as.call_dyn.method_idx < tr->method_count)
                ? tr->methods[term->as.call_dyn.method_idx].ret_type
                : TYPE_UNIT;
        memset(row_tmp, ORIG_NONE, L);
        if (type_contains_ref_rec(mir->sema, ret_ty, 0)) {
            const MirOperand *rop = &term->as.call_dyn.receiver;
            if ((rop->kind == MIR_OP_COPY || rop->kind == MIR_OP_MOVE) &&
                rop->as.place.local < L) {
                MirLocalId src = rop->as.place.local;
                for (size_t t = 0; t < L; t++) {
                    row_tmp[t] |= origins[src * L + t];
                }
            }
        }
        if (term->as.call_dyn.dest.proj_count == 0 &&
            term->as.call_dyn.dest.local < L) {
            memcpy(&origins[term->as.call_dyn.dest.local * L], row_tmp, L);
        }
        return;
    }
    if (term->kind == MIR_TERM_CALL_INDIRECT) {
        lt_propagate_call_outparams(mir, fn, origins, sc, L,
                                    term->as.call_indirect.args,
                                    term->as.call_indirect.arg_count, NULL, 0,
                                    term->span, diags);
        memset(row_tmp, ORIG_NONE, L);
        if (type_contains_ref_rec(mir->sema, term->as.call_indirect.ret_type,
                                  0)) {
            for (size_t i = 0; i < term->as.call_indirect.arg_count; i++) {
                const MirOperand *aop = &term->as.call_indirect.args[i];
                if ((aop->kind == MIR_OP_COPY || aop->kind == MIR_OP_MOVE) &&
                    aop->as.place.local < L) {
                    MirLocalId src = aop->as.place.local;
                    for (size_t t = 0; t < L; t++) {
                        row_tmp[t] |= origins[src * L + t];
                    }
                }
            }
        }
        if (term->as.call_indirect.dest.proj_count == 0 &&
            term->as.call_indirect.dest.local < L) {
            memcpy(&origins[term->as.call_indirect.dest.local * L], row_tmp, L);
        }
        return;
    }
    if (term->kind != MIR_TERM_CALL) {
        return;
    }
    const MirFn *callee = &mir->fns[term->as.call.callee_fn_id];
    const SemaFn *callee_sfn = &mir->sema->fns[term->as.call.callee_fn_id];

    const bool *write_matrix =
        callee->is_extern ? NULL : callee_sfn->param_can_write_to;
    size_t matrix_n = callee->is_extern ? 0 : callee_sfn->param_count;
    lt_propagate_call_outparams(mir, fn, origins, sc, L, term->as.call.args,
                                term->as.call.arg_count, write_matrix, matrix_n,
                                term->span, diags);

    bool ret_has_ref = type_contains_ref_rec(mir->sema, callee->ret_type, 0);
    memset(row_tmp, ORIG_NONE, L);

    if (ret_has_ref) {
        for (size_t i = 0; i < term->as.call.arg_count; i++) {
            if (!callee->is_extern && callee_sfn->param_can_return != NULL &&
                !callee_sfn->param_can_return[i]) {
                continue;
            }
            const MirOperand *aop = &term->as.call.args[i];
            if ((aop->kind == MIR_OP_COPY || aop->kind == MIR_OP_MOVE) &&
                aop->as.place.local < L) {
                TypeId pty = mir_place_type(fn, &aop->as.place);
                if (type_contains_ref_rec(mir->sema, pty, 0)) {
                    MirLocalId src = aop->as.place.local;
                    for (size_t t = 0; t < L; t++) {
                        row_tmp[t] |= origins[src * L + t];
                    }
                }
            }
        }
    }

    if (term->as.call.dest.proj_count == 0 && term->as.call.dest.local < L) {
        memcpy(&origins[term->as.call.dest.local * L], row_tmp, L);
    }
}

static bool join_lt_succ(uint8_t *in_orig, bool *reachable, size_t LL,
                         MirBlockId succ, const uint8_t *src_out) {
    bool changed = false;
    if (!reachable[succ]) {
        reachable[succ] = true;
        changed = true;
    }
    uint8_t *dst = &in_orig[(size_t)succ * LL];
    for (size_t i = 0; i < LL; i++) {
        uint8_t j = (uint8_t)(dst[i] | src_out[i]);
        if (j != dst[i]) {
            dst[i] = j;
            changed = true;
        }
    }
    return changed;
}

static void borrowck_lifetimes_fn(const MirModule *mir, const MirFn *fn,
                                  DiagBag *diags) {
    if (fn->is_extern || fn->block_count == 0 || fn->local_count <= 1) {
        return;
    }

    size_t B = fn->block_count;
    size_t L = fn->local_count;
    size_t LL = 0;
    size_t BLL = 0;

    uint8_t *in_orig = NULL;
    uint8_t *cur_orig = NULL;
    uint8_t *row_tmp = NULL;
    uint8_t *cur_set = NULL;
    uint8_t *next_set = NULL;
    uint8_t *ext_params = NULL;
    bool *reachable = NULL;
    bool *has_storage_dead = NULL;
    if (!safe_mul_size(L, L, &LL) || !safe_mul_size(B, LL, &BLL)) {
        report_borrowck_oom(mir, fn, diags);
        goto cleanup;
    }
    in_orig = calloc(BLL, sizeof(uint8_t));
    cur_orig = calloc(LL, sizeof(uint8_t));
    row_tmp = calloc(L, sizeof(uint8_t));
    cur_set = calloc(L, sizeof(uint8_t));
    next_set = calloc(L, sizeof(uint8_t));
    ext_params = calloc(L, sizeof(uint8_t));
    reachable = calloc(B, sizeof(bool));
    has_storage_dead = calloc(L, sizeof(bool));
    if (in_orig == NULL || cur_orig == NULL || row_tmp == NULL ||
        cur_set == NULL || next_set == NULL || ext_params == NULL ||
        reachable == NULL || has_storage_dead == NULL) {
        report_borrowck_oom(mir, fn, diags);
        goto cleanup;
    }

    LtScratch sc = {row_tmp, cur_set, next_set, ext_params};

    for (size_t l = 1; l <= fn->param_count && l < L; l++) {
        has_storage_dead[l] = true;
    }
    for (size_t bb = 0; bb < B; bb++) {
        const MirBlock *blk = &fn->blocks[bb];
        for (size_t s = 0; s < blk->stmt_count; s++) {
            if (blk->stmts[s].kind == MIR_STMT_STORAGE_DEAD &&
                blk->stmts[s].drop_local < L) {
                has_storage_dead[blk->stmts[s].drop_local] = true;
            }
        }
    }

    /* Initialize parameter reference & out-parameter origins at bb0 entry. */
    const SemaFn *sfn = &mir->sema->fns[fn->id];
    reachable[0] = true;
    for (size_t p = 1; p <= fn->param_count && p < L; p++) {
        TypeId pty = fn->locals[p].type;
        if (type_contains_ref_rec(mir->sema, pty, 0)) {
            in_orig[p * L + p] |= ORIG_PARAM_REF;
            if (sfn->param_can_return != NULL && !sfn->param_can_return[p - 1]) {
                in_orig[p * L + p] |= ORIG_PARAM_INCOMPAT;
            }
        }
        if (type_contains_mut_ref_rec(mir->sema, pty, 0)) {
            in_orig[p * L + p] |= ORIG_EXT_PARAM;
        }
    }

    /* 1. Forward CFG fixed-point iteration (silent). */
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t bb = 0; bb < B; bb++) {
            if (!reachable[bb]) {
                continue;
            }
            const MirBlock *blk = &fn->blocks[bb];
            memcpy(cur_orig, &in_orig[bb * LL], LL);
            for (size_t s = 0; s < blk->stmt_count; s++) {
                lt_transfer_stmt(mir, fn, cur_orig, &sc, L, has_storage_dead,
                                 &blk->stmts[s], NULL);
            }
            lt_transfer_term(mir, fn, cur_orig, &sc, L, &blk->term, NULL);

            switch (blk->term.kind) {
            case MIR_TERM_GOTO:
                if (join_lt_succ(in_orig, reachable, LL,
                                 blk->term.as.goto_t.target, cur_orig)) {
                    changed = true;
                }
                break;
            case MIR_TERM_SWITCH_INT:
                if (join_lt_succ(in_orig, reachable, LL,
                                 blk->term.as.switch_int.true_bb, cur_orig)) {
                    changed = true;
                }
                if (join_lt_succ(in_orig, reachable, LL,
                                 blk->term.as.switch_int.false_bb, cur_orig)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL:
                if (join_lt_succ(in_orig, reachable, LL,
                                 blk->term.as.call.target, cur_orig)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL_DYN:
                if (join_lt_succ(in_orig, reachable, LL,
                                 blk->term.as.call_dyn.target, cur_orig)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL_INDIRECT:
                if (join_lt_succ(in_orig, reachable, LL,
                                 blk->term.as.call_indirect.target, cur_orig)) {
                    changed = true;
                }
                break;
            case MIR_TERM_DROP:
                if (join_lt_succ(in_orig, reachable, LL,
                                 blk->term.as.drop.target, cur_orig)) {
                    changed = true;
                }
                break;
            case MIR_TERM_RETURN:
            case MIR_TERM_UNSET:
                break;
            }
        }
    }

    /* 2. Single verification pass emitting E0405 dangling/escape diagnostics. */
    for (size_t bb = 0; bb < B; bb++) {
        if (!reachable[bb]) {
            continue;
        }
        const MirBlock *blk = &fn->blocks[bb];
        memcpy(cur_orig, &in_orig[bb * LL], LL);
        for (size_t s = 0; s < blk->stmt_count; s++) {
            lt_transfer_stmt(mir, fn, cur_orig, &sc, L, has_storage_dead,
                             &blk->stmts[s], diags);
        }
        lt_transfer_term(mir, fn, cur_orig, &sc, L, &blk->term, diags);
    }

cleanup:
    free(in_orig);
    free(cur_orig);
    free(row_tmp);
    free(cur_set);
    free(next_set);
    free(ext_params);
    free(reachable);
    free(has_storage_dead);
}

bool borrowck_check_module(const MirModule *mir, DiagBag *diags) {
    if (mir == NULL || diags == NULL) {
        return false;
    }
    size_t errors_before = diags->error_count;
    for (size_t i = 0; i < mir->fn_count; i++) {
        borrowck_moves_fn(mir, &mir->fns[i], diags);
        borrowck_loans_fn(mir, &mir->fns[i], diags);
        borrowck_lifetimes_fn(mir, &mir->fns[i], diags);
    }
    return diags->error_count == errors_before;
}
