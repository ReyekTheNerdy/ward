#include "ward/mir_drop.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DS_UNINIT = 0,
    DS_INIT = 1,
    DS_MOVED = 2,
    DS_MAYBE = 3
};

static uint8_t ds_join(uint8_t a, uint8_t b) {
    if (a == DS_UNINIT) {
        return b;
    }
    if (b == DS_UNINIT) {
        return a;
    }
    if (a == b) {
        return a;
    }
    return DS_MAYBE;
}

static MirPlace drop_local_place(MirLocalId local) {
    MirPlace p;
    p.local = local;
    p.projs = NULL;
    p.proj_count = 0;
    return p;
}

static MirPlace drop_append_proj(Arena *arena, MirPlace base, MirProj proj) {
    MirPlace out;
    out.local = base.local;
    out.proj_count = base.proj_count + 1;
    out.projs = ARENA_NEW_ARRAY(arena, MirProj, out.proj_count);
    if (out.projs == NULL) {
        return base;
    }
    if (base.proj_count > 0) {
        memcpy(out.projs, base.projs, base.proj_count * sizeof(MirProj));
    }
    out.projs[base.proj_count] = proj;
    return out;
}

static MirLocalId drop_add_local(Arena *arena, MirFn *fn, TypeId type,
                                 SymId name, bool is_mut) {
    if (fn->local_count == fn->local_cap) {
        size_t new_cap = fn->local_cap == 0 ? 16 : fn->local_cap * 2;
        MirLocal *next = ARENA_NEW_ARRAY(arena, MirLocal, new_cap);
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
    fn->locals[id].is_param = false;
    return id;
}

static MirBlockId drop_new_block(Arena *arena, MirFn *fn) {
    if (fn->block_count == fn->block_cap) {
        size_t new_cap = fn->block_cap == 0 ? 8 : fn->block_cap * 2;
        MirBlock *next = ARENA_NEW_ARRAY(arena, MirBlock, new_cap);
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

static void drop_push_stmt(Arena *arena, MirFn *fn, MirBlockId bb,
                           MirStmt stmt) {
    MirBlock *blk = &fn->blocks[bb];
    if (blk->stmt_count == blk->stmt_cap) {
        size_t new_cap = blk->stmt_cap == 0 ? 8 : blk->stmt_cap * 2;
        MirStmt *next = ARENA_NEW_ARRAY(arena, MirStmt, new_cap);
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

static void drop_emit_bool_assign(Arena *arena, MirFn *fn, MirBlockId bb,
                                  MirLocalId dest, bool val, Span span) {
    MirStmt stmt;
    memset(&stmt, 0, sizeof(stmt));
    stmt.kind = MIR_STMT_ASSIGN;
    stmt.span = span;
    stmt.lhs = drop_local_place(dest);
    stmt.rhs.kind = MIR_RVAL_USE;
    stmt.rhs.as.use_op.kind = MIR_OP_CONST;
    stmt.rhs.as.use_op.as.constant.kind = MIR_CONST_BOOL;
    stmt.rhs.as.use_op.as.constant.type = TYPE_BOOL;
    stmt.rhs.as.use_op.as.constant.as.bool_val = val;
    drop_push_stmt(arena, fn, bb, stmt);
}

static void drop_emit_goto(MirFn *fn, MirBlockId bb, MirBlockId target,
                           Span span) {
    MirTerminator t;
    memset(&t, 0, sizeof(t));
    t.kind = MIR_TERM_GOTO;
    t.span = span;
    t.as.goto_t.target = target;
    fn->blocks[bb].term = t;
}

static void drop_emit_switch(MirFn *fn, MirBlockId bb, MirLocalId discr_local,
                             int64_t match_val, MirBlockId true_bb,
                             MirBlockId false_bb, Span span) {
    MirTerminator t;
    memset(&t, 0, sizeof(t));
    t.kind = MIR_TERM_SWITCH_INT;
    t.span = span;
    t.as.switch_int.discr.kind = MIR_OP_COPY;
    t.as.switch_int.discr.as.place = drop_local_place(discr_local);
    t.as.switch_int.match_val = match_val;
    t.as.switch_int.true_bb = true_bb;
    t.as.switch_int.false_bb = false_bb;
    fn->blocks[bb].term = t;
}

static MirLocalId drop_emit_discr(Arena *arena, MirFn *fn, MirBlockId bb,
                                  MirPlace place, Span span) {
    MirLocalId tag_local = drop_add_local(arena, fn, TYPE_I32, SYM_INVALID, true);
    MirStmt stmt;
    memset(&stmt, 0, sizeof(stmt));
    stmt.kind = MIR_STMT_ASSIGN;
    stmt.span = span;
    stmt.lhs = drop_local_place(tag_local);
    stmt.rhs.kind = MIR_RVAL_DISCRIMINANT;
    stmt.rhs.as.discr.operand.kind = MIR_OP_COPY;
    stmt.rhs.as.discr.operand.as.place = place;
    drop_push_stmt(arena, fn, bb, stmt);
    return tag_local;
}

static void elaborate_drop_place(MirModule *mir, MirFn *fn, MirBlockId start_bb,
                                 MirPlace place, TypeId ty, MirBlockId next_bb,
                                 Span span) {
    const SemaModule *sema = mir->sema;
    Arena *arena = mir->arena;

    if (!sema_type_needs_drop(sema, ty)) {
        drop_emit_goto(fn, start_bb, next_bb, span);
        return;
    }

    const Type *t = sema_get_type(sema, ty);
    if (t == NULL) {
        drop_emit_goto(fn, start_bb, next_bb, span);
        return;
    }

    switch (t->kind) {
    case TY_STRUCT: {
        const SemaStruct *s = sema_get_struct(sema, t->def_id);
        if (s == NULL) {
            drop_emit_goto(fn, start_bb, next_bb, span);
            return;
        }
        size_t drop_field_count = 0;
        for (size_t i = 0; i < s->field_count; i++) {
            if (!sema_type_is_zst(sema, s->fields[i].type) &&
                sema_type_needs_drop(sema, s->fields[i].type)) {
                drop_field_count++;
            }
        }

        MirBlockId cur_bb = start_bb;
        if (s->has_drop) {
            MirBlockId after_self = (drop_field_count > 0)
                                        ? drop_new_block(arena, fn)
                                        : next_bb;
            MirTerminator dt;
            memset(&dt, 0, sizeof(dt));
            dt.kind = MIR_TERM_DROP;
            dt.span = span;
            dt.as.drop.place = place;
            dt.as.drop.drop_fn_id = s->drop_fn_id;
            dt.as.drop.target = after_self;
            fn->blocks[cur_bb].term = dt;
            cur_bb = after_self;
        }

        size_t emitted = 0;
        for (size_t i = 0; i < s->field_count; i++) {
            TypeId fty = s->fields[i].type;
            if (sema_type_is_zst(sema, fty) ||
                !sema_type_needs_drop(sema, fty)) {
                continue;
            }
            emitted++;
            MirBlockId after_field = (emitted < drop_field_count)
                                         ? drop_new_block(arena, fn)
                                         : next_bb;
            MirProj fp;
            memset(&fp, 0, sizeof(fp));
            fp.kind = MIR_PROJ_FIELD;
            fp.field_idx = (uint32_t)i;
            fp.field_name = s->fields[i].name;
            fp.field_type = fty;
            MirPlace field_place = drop_append_proj(arena, place, fp);
            elaborate_drop_place(mir, fn, cur_bb, field_place, fty, after_field,
                                 span);
            cur_bb = after_field;
        }

        if (!s->has_drop && drop_field_count == 0) {
            drop_emit_goto(fn, cur_bb, next_bb, span);
        }
        return;
    }
    case TY_OPTION: {
        if (sema_type_is_npo_option(sema, ty) ||
            !sema_type_needs_drop(sema, t->opt_inner)) {
            drop_emit_goto(fn, start_bb, next_bb, span);
            return;
        }
        MirLocalId tag_loc = drop_emit_discr(arena, fn, start_bb, place, span);
        MirBlockId some_bb = drop_new_block(arena, fn);
        drop_emit_switch(fn, start_bb, tag_loc, 1, some_bb, next_bb, span);

        MirProj pp;
        memset(&pp, 0, sizeof(pp));
        pp.kind = MIR_PROJ_PAYLOAD;
        pp.variant_tag = 1;
        pp.field_idx = 0;
        pp.field_type = t->opt_inner;
        MirPlace payload_place = drop_append_proj(arena, place, pp);
        elaborate_drop_place(mir, fn, some_bb, payload_place, t->opt_inner,
                             next_bb, span);
        return;
    }
    case TY_RESULT: {
        bool ok_drops = sema_type_needs_drop(sema, t->res_ok);
        bool err_drops = sema_type_needs_drop(sema, t->res_err);
        if (!ok_drops && !err_drops) {
            drop_emit_goto(fn, start_bb, next_bb, span);
            return;
        }
        MirLocalId tag_loc = drop_emit_discr(arena, fn, start_bb, place, span);
        MirBlockId ok_bb = ok_drops ? drop_new_block(arena, fn) : next_bb;
        MirBlockId err_bb = err_drops ? drop_new_block(arena, fn) : next_bb;
        drop_emit_switch(fn, start_bb, tag_loc, 0, ok_bb, err_bb, span);

        if (ok_drops) {
            MirProj pp;
            memset(&pp, 0, sizeof(pp));
            pp.kind = MIR_PROJ_PAYLOAD;
            pp.variant_tag = 0;
            pp.field_idx = 0;
            pp.field_type = t->res_ok;
            MirPlace ok_place = drop_append_proj(arena, place, pp);
            elaborate_drop_place(mir, fn, ok_bb, ok_place, t->res_ok, next_bb,
                                 span);
        }
        if (err_drops) {
            MirProj pp;
            memset(&pp, 0, sizeof(pp));
            pp.kind = MIR_PROJ_PAYLOAD;
            pp.variant_tag = 1;
            pp.field_idx = 0;
            pp.field_type = t->res_err;
            MirPlace err_place = drop_append_proj(arena, place, pp);
            elaborate_drop_place(mir, fn, err_bb, err_place, t->res_err,
                                 next_bb, span);
        }
        return;
    }
    case TY_ARRAY: {
        if (t->array_len == 0 || !sema_type_needs_drop(sema, t->array_elem)) {
            drop_emit_goto(fn, start_bb, next_bb, span);
            return;
        }
        MirLocalId idx_loc =
            drop_add_local(arena, fn, TYPE_USIZE, SYM_INVALID, true);
        MirLocalId cmp_loc =
            drop_add_local(arena, fn, TYPE_BOOL, SYM_INVALID, true);

        MirStmt init_s;
        memset(&init_s, 0, sizeof(init_s));
        init_s.kind = MIR_STMT_ASSIGN;
        init_s.span = span;
        init_s.lhs = drop_local_place(idx_loc);
        init_s.rhs.kind = MIR_RVAL_USE;
        init_s.rhs.as.use_op.kind = MIR_OP_CONST;
        init_s.rhs.as.use_op.as.constant.kind = MIR_CONST_INT;
        init_s.rhs.as.use_op.as.constant.type = TYPE_USIZE;
        init_s.rhs.as.use_op.as.constant.as.int_val = 0;
        drop_push_stmt(arena, fn, start_bb, init_s);

        MirBlockId cond_bb = drop_new_block(arena, fn);
        MirBlockId body_bb = drop_new_block(arena, fn);
        MirBlockId inc_bb = drop_new_block(arena, fn);
        drop_emit_goto(fn, start_bb, cond_bb, span);

        MirStmt cmp_s;
        memset(&cmp_s, 0, sizeof(cmp_s));
        cmp_s.kind = MIR_STMT_ASSIGN;
        cmp_s.span = span;
        cmp_s.lhs = drop_local_place(cmp_loc);
        cmp_s.rhs.kind = MIR_RVAL_BINARY;
        cmp_s.rhs.as.binary.op = MIR_BIN_LT;
        cmp_s.rhs.as.binary.lhs.kind = MIR_OP_COPY;
        cmp_s.rhs.as.binary.lhs.as.place = drop_local_place(idx_loc);
        cmp_s.rhs.as.binary.rhs.kind = MIR_OP_CONST;
        cmp_s.rhs.as.binary.rhs.as.constant.kind = MIR_CONST_INT;
        cmp_s.rhs.as.binary.rhs.as.constant.type = TYPE_USIZE;
        cmp_s.rhs.as.binary.rhs.as.constant.as.int_val = (int64_t)t->array_len;
        drop_push_stmt(arena, fn, cond_bb, cmp_s);
        drop_emit_switch(fn, cond_bb, cmp_loc, 1, body_bb, next_bb, span);

        MirProj ip;
        memset(&ip, 0, sizeof(ip));
        ip.kind = MIR_PROJ_INDEX;
        ip.index_local = idx_loc;
        ip.field_type = t->array_elem;
        MirPlace elem_place = drop_append_proj(arena, place, ip);
        elaborate_drop_place(mir, fn, body_bb, elem_place, t->array_elem,
                             inc_bb, span);

        MirStmt inc_s;
        memset(&inc_s, 0, sizeof(inc_s));
        inc_s.kind = MIR_STMT_ASSIGN;
        inc_s.span = span;
        inc_s.lhs = drop_local_place(idx_loc);
        inc_s.rhs.kind = MIR_RVAL_BINARY;
        inc_s.rhs.as.binary.op = MIR_BIN_ADD;
        inc_s.rhs.as.binary.lhs.kind = MIR_OP_COPY;
        inc_s.rhs.as.binary.lhs.as.place = drop_local_place(idx_loc);
        inc_s.rhs.as.binary.rhs.kind = MIR_OP_CONST;
        inc_s.rhs.as.binary.rhs.as.constant.kind = MIR_CONST_INT;
        inc_s.rhs.as.binary.rhs.as.constant.type = TYPE_USIZE;
        inc_s.rhs.as.binary.rhs.as.constant.as.int_val = 1;
        drop_push_stmt(arena, fn, inc_bb, inc_s);
        drop_emit_goto(fn, inc_bb, cond_bb, span);
        return;
    }
    case TY_ENUM: {
        const SemaEnum *e = sema_get_enum(sema, t->def_id);
        if (e == NULL) {
            drop_emit_goto(fn, start_bb, next_bb, span);
            return;
        }
        size_t drop_var_count = 0;
        for (size_t v = 0; v < e->variant_count; v++) {
            for (size_t p = 0; p < e->variants[v].payload_count; p++) {
                if (sema_type_needs_drop(sema, e->variants[v].payload_types[p])) {
                    drop_var_count++;
                    break;
                }
            }
        }
        MirBlockId cur_enum_bb = start_bb;
        if (e->has_drop) {
            MirBlockId after_self = (drop_var_count > 0)
                                        ? drop_new_block(arena, fn)
                                        : next_bb;
            MirTerminator dt;
            memset(&dt, 0, sizeof(dt));
            dt.kind = MIR_TERM_DROP;
            dt.span = span;
            dt.as.drop.place = place;
            dt.as.drop.drop_fn_id = e->drop_fn_id;
            dt.as.drop.target = after_self;
            fn->blocks[cur_enum_bb].term = dt;
            cur_enum_bb = after_self;
        }
        if (drop_var_count == 0) {
            if (!e->has_drop) {
                drop_emit_goto(fn, cur_enum_bb, next_bb, span);
            }
            return;
        }

        MirLocalId tag_loc = drop_emit_discr(arena, fn, cur_enum_bb, place, span);
        MirBlockId test_bb = cur_enum_bb;
        size_t seen_vars = 0;

        for (size_t v = 0; v < e->variant_count; v++) {
            const SemaVariant *var = &e->variants[v];
            size_t drop_p_count = 0;
            for (size_t p = 0; p < var->payload_count; p++) {
                if (sema_type_needs_drop(sema, var->payload_types[p])) {
                    drop_p_count++;
                }
            }
            if (drop_p_count == 0) {
                continue;
            }
            seen_vars++;
            MirBlockId var_bb = drop_new_block(arena, fn);
            MirBlockId next_test =
                (seen_vars < drop_var_count) ? drop_new_block(arena, fn) : next_bb;
            drop_emit_switch(fn, test_bb, tag_loc, (int64_t)var->tag, var_bb,
                             next_test, span);

            MirBlockId cur_bb = var_bb;
            size_t emitted_p = 0;
            for (size_t p = 0; p < var->payload_count; p++) {
                TypeId pty = var->payload_types[p];
                if (!sema_type_needs_drop(sema, pty)) {
                    continue;
                }
                emitted_p++;
                MirBlockId after_p =
                    (emitted_p < drop_p_count) ? drop_new_block(arena, fn) : next_bb;
                MirProj pp;
                memset(&pp, 0, sizeof(pp));
                pp.kind = MIR_PROJ_PAYLOAD;
                pp.variant_tag = var->tag;
                pp.field_idx = (uint32_t)p;
                pp.field_type = pty;
                MirPlace p_place = drop_append_proj(arena, place, pp);
                elaborate_drop_place(mir, fn, cur_bb, p_place, pty, after_p,
                                     span);
                cur_bb = after_p;
            }
            test_bb = next_test;
        }
        return;
    }
    default:
        drop_emit_goto(fn, start_bb, next_bb, span);
        return;
    }
}

static void transfer_operand(uint8_t *st, size_t local_count,
                             const MirOperand *op) {
    if (op->kind == MIR_OP_MOVE && op->as.place.local < local_count) {
        st[op->as.place.local] = DS_MOVED;
    }
}

static void transfer_rvalue(uint8_t *st, size_t local_count,
                            const MirRvalue *rv) {
    switch (rv->kind) {
    case MIR_RVAL_USE:
        transfer_operand(st, local_count, &rv->as.use_op);
        break;
    case MIR_RVAL_UNARY:
        transfer_operand(st, local_count, &rv->as.unary.operand);
        break;
    case MIR_RVAL_BINARY:
        transfer_operand(st, local_count, &rv->as.binary.lhs);
        transfer_operand(st, local_count, &rv->as.binary.rhs);
        break;
    case MIR_RVAL_REF:
        break;
    case MIR_RVAL_AGGREGATE:
        for (size_t i = 0; i < rv->as.aggregate.field_count; i++) {
            transfer_operand(st, local_count, &rv->as.aggregate.fields[i]);
        }
        break;
    case MIR_RVAL_DISCRIMINANT:
        transfer_operand(st, local_count, &rv->as.discr.operand);
        break;
    case MIR_RVAL_ARRAY_REPEAT:
        transfer_operand(st, local_count, &rv->as.array_repeat.elem);
        break;
    case MIR_RVAL_OPTION_TAKE:
        break;
    case MIR_RVAL_UNSIZE:
        transfer_operand(st, local_count, &rv->as.unsize.src);
        break;
    case MIR_RVAL_CAST:
        transfer_operand(st, local_count, &rv->as.cast.operand);
        break;
    case MIR_RVAL_SLICE_FROM_ARRAY:
        transfer_operand(st, local_count, &rv->as.slice_unsize.src);
        break;
    case MIR_RVAL_SUBSLICE:
        transfer_operand(st, local_count, &rv->as.subslice.start);
        if (rv->as.subslice.has_end) {
            transfer_operand(st, local_count, &rv->as.subslice.end);
        }
        break;
    case MIR_RVAL_SLICE_LEN:
        transfer_operand(st, local_count, &rv->as.slice_len.operand);
        break;
    case MIR_RVAL_SLICE_PTR:
        break;
    case MIR_RVAL_PTR_OFFSET:
        transfer_operand(st, local_count, &rv->as.ptr_offset.ptr);
        transfer_operand(st, local_count, &rv->as.ptr_offset.offset);
        break;
    case MIR_RVAL_SLICE_FROM_RAW:
        transfer_operand(st, local_count, &rv->as.slice_from_raw.ptr);
        transfer_operand(st, local_count, &rv->as.slice_from_raw.len);
        break;
    case MIR_RVAL_PTR_READ:
        transfer_operand(st, local_count, &rv->as.ptr_read.ptr);
        break;
    }
}

static void transfer_stmt(uint8_t *st, size_t local_count,
                          const MirStmt *stmt) {
    switch (stmt->kind) {
    case MIR_STMT_STORAGE_LIVE:
        break;
    case MIR_STMT_STORAGE_DEAD:
    case MIR_STMT_SCOPE_DROP:
        if (stmt->drop_local < local_count) {
            st[stmt->drop_local] = DS_MOVED;
        }
        break;
    case MIR_STMT_PTR_WRITE:
        transfer_operand(st, local_count, &stmt->ptr_write.ptr);
        transfer_operand(st, local_count, &stmt->ptr_write.val);
        break;
    case MIR_STMT_DROP_IN_PLACE:
        transfer_operand(st, local_count, &stmt->drop_in_place.ptr);
        break;
    case MIR_STMT_ASSIGN:
        transfer_rvalue(st, local_count, &stmt->rhs);
        if (stmt->lhs.proj_count == 0 && stmt->lhs.local < local_count) {
            st[stmt->lhs.local] = DS_INIT;
        }
        break;
    }
}

static void transfer_term(uint8_t *st, size_t local_count,
                          const MirTerminator *term) {
    if (term->kind == MIR_TERM_CALL) {
        for (size_t i = 0; i < term->as.call.arg_count; i++) {
            transfer_operand(st, local_count, &term->as.call.args[i]);
        }
        if (term->as.call.dest.proj_count == 0 &&
            term->as.call.dest.local < local_count) {
            st[term->as.call.dest.local] = DS_INIT;
        }
    } else if (term->kind == MIR_TERM_CALL_DYN) {
        transfer_operand(st, local_count, &term->as.call_dyn.receiver);
        for (size_t i = 0; i < term->as.call_dyn.arg_count; i++) {
            transfer_operand(st, local_count, &term->as.call_dyn.args[i]);
        }
        if (term->as.call_dyn.dest.proj_count == 0 &&
            term->as.call_dyn.dest.local < local_count) {
            st[term->as.call_dyn.dest.local] = DS_INIT;
        }
    } else if (term->kind == MIR_TERM_CALL_INDIRECT) {
        transfer_operand(st, local_count, &term->as.call_indirect.callee);
        for (size_t i = 0; i < term->as.call_indirect.arg_count; i++) {
            transfer_operand(st, local_count, &term->as.call_indirect.args[i]);
        }
        if (term->as.call_indirect.dest.proj_count == 0 &&
            term->as.call_indirect.dest.local < local_count) {
            st[term->as.call_indirect.dest.local] = DS_INIT;
        }
    } else if (term->kind == MIR_TERM_SWITCH_INT) {
        transfer_operand(st, local_count, &term->as.switch_int.discr);
    }
}

static void clear_flag_for_operand(Arena *arena, MirFn *fn, MirBlockId bb,
                                   const MirLocalId *flag_local,
                                   size_t orig_local_count,
                                   const MirOperand *op, Span span) {
    if (op->kind == MIR_OP_MOVE && op->as.place.local < orig_local_count) {
        MirLocalId fl = flag_local[op->as.place.local];
        if (fl != 0) {
            drop_emit_bool_assign(arena, fn, bb, fl, false, span);
        }
    }
}

static void clear_flags_for_rvalue(Arena *arena, MirFn *fn, MirBlockId bb,
                                   const MirLocalId *flag_local,
                                   size_t orig_local_count,
                                   const MirRvalue *rv, Span span) {
    switch (rv->kind) {
    case MIR_RVAL_USE:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.use_op, span);
        break;
    case MIR_RVAL_UNARY:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.unary.operand, span);
        break;
    case MIR_RVAL_BINARY:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.binary.lhs, span);
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.binary.rhs, span);
        break;
    case MIR_RVAL_REF:
        break;
    case MIR_RVAL_AGGREGATE:
        for (size_t i = 0; i < rv->as.aggregate.field_count; i++) {
            clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                                   &rv->as.aggregate.fields[i], span);
        }
        break;
    case MIR_RVAL_DISCRIMINANT:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.discr.operand, span);
        break;
    case MIR_RVAL_ARRAY_REPEAT:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.array_repeat.elem, span);
        break;
    case MIR_RVAL_OPTION_TAKE:
        break;
    case MIR_RVAL_UNSIZE:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.unsize.src, span);
        break;
    case MIR_RVAL_CAST:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.cast.operand, span);
        break;
    case MIR_RVAL_SLICE_FROM_ARRAY:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.slice_unsize.src, span);
        break;
    case MIR_RVAL_SUBSLICE:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.subslice.start, span);
        if (rv->as.subslice.has_end) {
            clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                                   &rv->as.subslice.end, span);
        }
        break;
    case MIR_RVAL_SLICE_LEN:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.slice_len.operand, span);
        break;
    case MIR_RVAL_SLICE_PTR:
        break;
    case MIR_RVAL_PTR_OFFSET:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.ptr_offset.ptr, span);
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.ptr_offset.offset, span);
        break;
    case MIR_RVAL_SLICE_FROM_RAW:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.slice_from_raw.ptr, span);
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.slice_from_raw.len, span);
        break;
    case MIR_RVAL_PTR_READ:
        clear_flag_for_operand(arena, fn, bb, flag_local, orig_local_count,
                               &rv->as.ptr_read.ptr, span);
        break;
    }
}

static bool join_into_succ(uint8_t *in_st, bool *reachable, size_t local_count,
                           MirBlockId succ, const uint8_t *src_out) {
    bool changed = false;
    if (!reachable[succ]) {
        reachable[succ] = true;
        changed = true;
    }
    uint8_t *dst = &in_st[(size_t)succ * local_count];
    for (size_t l = 0; l < local_count; l++) {
        uint8_t joined = ds_join(dst[l], src_out[l]);
        if (joined != dst[l]) {
            dst[l] = joined;
            changed = true;
        }
    }
    return changed;
}

static void elaborate_fn(MirModule *mir, MirFn *fn, Interner *interner) {
    if (fn->is_extern || fn->block_count == 0 || fn->local_count <= 1) {
        return;
    }

    bool any_droppable = false;
    for (size_t i = 1; i < fn->local_count; i++) {
        if (sema_type_needs_drop(mir->sema, fn->locals[i].type)) {
            any_droppable = true;
            break;
        }
    }
    if (!any_droppable) {
        for (size_t bb = 0; bb < fn->block_count && !any_droppable; bb++) {
            const MirBlock *blk = &fn->blocks[bb];
            for (size_t s = 0; s < blk->stmt_count; s++) {
                if (blk->stmts[s].kind == MIR_STMT_DROP_IN_PLACE) {
                    any_droppable = true;
                    break;
                }
            }
        }
    }
    if (!any_droppable) {
        return;
    }

    size_t orig_blocks = fn->block_count;
    size_t orig_locals = fn->local_count;
    if (orig_blocks != 0 && orig_locals > SIZE_MAX / orig_blocks) {
        return;
    }
    size_t bl_size = orig_blocks * orig_locals;

    uint8_t *in_st = calloc(bl_size, sizeof(uint8_t));
    uint8_t *out_st = calloc(bl_size, sizeof(uint8_t));
    bool *reachable = calloc(orig_blocks, sizeof(bool));
    bool *needs_flag = calloc(orig_locals, sizeof(bool));
    MirLocalId *flag_local = calloc(orig_locals, sizeof(MirLocalId));
    uint8_t *cur_st = calloc(orig_locals, sizeof(uint8_t));

    if (in_st == NULL || out_st == NULL || reachable == NULL ||
        needs_flag == NULL || flag_local == NULL || cur_st == NULL) {
        goto cleanup;
    }

    /* 1. Forward 3-state dataflow analysis to fixed point. */
    reachable[0] = true;
    for (size_t l = 0; l < orig_locals; l++) {
        in_st[l] = (l >= 1 && l <= fn->param_count) ? DS_INIT : DS_MOVED;
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t bb = 0; bb < orig_blocks; bb++) {
            if (!reachable[bb]) {
                continue;
            }
            const MirBlock *blk = &fn->blocks[bb];
            memcpy(cur_st, &in_st[bb * orig_locals], orig_locals);
            for (size_t s = 0; s < blk->stmt_count; s++) {
                transfer_stmt(cur_st, orig_locals, &blk->stmts[s]);
            }
            transfer_term(cur_st, orig_locals, &blk->term);
            memcpy(&out_st[bb * orig_locals], cur_st, orig_locals);

            switch (blk->term.kind) {
            case MIR_TERM_GOTO:
                if (join_into_succ(in_st, reachable, orig_locals,
                                   blk->term.as.goto_t.target, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_SWITCH_INT:
                if (join_into_succ(in_st, reachable, orig_locals,
                                   blk->term.as.switch_int.true_bb, cur_st)) {
                    changed = true;
                }
                if (join_into_succ(in_st, reachable, orig_locals,
                                   blk->term.as.switch_int.false_bb, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL:
                if (join_into_succ(in_st, reachable, orig_locals,
                                   blk->term.as.call.target, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL_DYN:
                if (join_into_succ(in_st, reachable, orig_locals,
                                   blk->term.as.call_dyn.target, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_CALL_INDIRECT:
                if (join_into_succ(in_st, reachable, orig_locals,
                                   blk->term.as.call_indirect.target, cur_st)) {
                    changed = true;
                }
                break;
            case MIR_TERM_DROP:
                if (join_into_succ(in_st, reachable, orig_locals,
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

    /* 2. Detect locals that reach any ScopeDrop in MAYBE state. */
    for (size_t bb = 0; bb < orig_blocks; bb++) {
        if (!reachable[bb]) {
            continue;
        }
        const MirBlock *blk = &fn->blocks[bb];
        memcpy(cur_st, &in_st[bb * orig_locals], orig_locals);
        for (size_t s = 0; s < blk->stmt_count; s++) {
            const MirStmt *st = &blk->stmts[s];
            if (st->kind == MIR_STMT_SCOPE_DROP &&
                st->drop_local < orig_locals &&
                cur_st[st->drop_local] == DS_MAYBE) {
                needs_flag[st->drop_local] = true;
            }
            transfer_stmt(cur_st, orig_locals, st);
        }
    }

    /* 3. Allocate hidden bool drop flags `_drop_<name>` for MAYBE locals. */
    for (size_t l = 1; l < orig_locals; l++) {
        if (!needs_flag[l]) {
            continue;
        }
        char fname[96];
        if (fn->locals[l].name != SYM_INVALID) {
            (void)snprintf(fname, sizeof(fname), "_drop_%s",
                           interner_cstr(interner, fn->locals[l].name));
        } else {
            (void)snprintf(fname, sizeof(fname), "_drop_%zu", l);
        }
        SymId sym = interner_intern(interner, fname, strlen(fname));
        flag_local[l] = drop_add_local(mir->arena, fn, TYPE_BOOL, sym, true);
    }

    /* 4. Rewrite original blocks: strip pseudo-stmts, insert flag updates and drops. */
    for (size_t bb = 0; bb < orig_blocks; bb++) {
        MirStmt *orig_stmts = fn->blocks[bb].stmts;
        size_t orig_stmt_count = fn->blocks[bb].stmt_count;
        MirTerminator orig_term = fn->blocks[bb].term;

        fn->blocks[bb].stmts = NULL;
        fn->blocks[bb].stmt_count = 0;
        fn->blocks[bb].stmt_cap = 0;
        fn->blocks[bb].term.kind = MIR_TERM_UNSET;

        if (!reachable[bb]) {
            for (size_t s = 0; s < orig_stmt_count; s++) {
                if (orig_stmts[s].kind != MIR_STMT_SCOPE_DROP &&
                    orig_stmts[s].kind != MIR_STMT_DROP_IN_PLACE) {
                    drop_push_stmt(mir->arena, fn, (MirBlockId)bb,
                                   orig_stmts[s]);
                }
            }
            fn->blocks[bb].term = orig_term;
            continue;
        }

        MirBlockId cur_bb = (MirBlockId)bb;
        memcpy(cur_st, &in_st[bb * orig_locals], orig_locals);

        if (bb == 0) {
            Span entry_span = orig_term.span;
            if (orig_stmt_count > 0) {
                entry_span = orig_stmts[0].span;
            }
            for (size_t l = 1; l < orig_locals; l++) {
                if (flag_local[l] != 0) {
                    bool init_flag = (l <= fn->param_count);
                    drop_emit_bool_assign(mir->arena, fn, cur_bb, flag_local[l],
                                          init_flag, entry_span);
                }
            }
        }

        for (size_t s = 0; s < orig_stmt_count; s++) {
            const MirStmt *st = &orig_stmts[s];
            if (st->kind == MIR_STMT_STORAGE_LIVE) {
                drop_push_stmt(mir->arena, fn, cur_bb, *st);
            } else if (st->kind == MIR_STMT_STORAGE_DEAD) {
                MirLocalId loc = st->drop_local;
                if (loc < orig_locals) {
                    cur_st[loc] = DS_MOVED;
                }
                drop_push_stmt(mir->arena, fn, cur_bb, *st);
            } else if (st->kind == MIR_STMT_SCOPE_DROP) {
                MirLocalId loc = st->drop_local;
                uint8_t state =
                    (loc < orig_locals) ? cur_st[loc] : DS_MOVED;
                if (loc < orig_locals) {
                    cur_st[loc] = DS_MOVED;
                }
                if (state == DS_MOVED || state == DS_UNINIT) {
                    continue;
                }
                MirBlockId cont_bb = drop_new_block(mir->arena, fn);
                if (state == DS_INIT) {
                    if (flag_local[loc] != 0) {
                        drop_emit_bool_assign(mir->arena, fn, cur_bb,
                                              flag_local[loc], false, st->span);
                    }
                    elaborate_drop_place(mir, fn, cur_bb, drop_local_place(loc),
                                         fn->locals[loc].type, cont_bb,
                                         st->span);
                } else if (st->kind == MIR_STMT_PTR_WRITE) {
                drop_push_stmt(mir->arena, fn, cur_bb, *st);
                clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                       orig_locals, &st->ptr_write.ptr,
                                       st->span);
                clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                       orig_locals, &st->ptr_write.val,
                                       st->span);
                transfer_stmt(cur_st, orig_locals, st);
            } else if (st->kind == MIR_STMT_DROP_IN_PLACE) {
                if (sema_type_needs_drop(mir->sema,
                                         st->drop_in_place.elem_type)) {
                    MirLocalId ptr_loc = 0;
                    if (st->drop_in_place.ptr.kind == MIR_OP_COPY &&
                        st->drop_in_place.ptr.as.place.proj_count == 0) {
                        ptr_loc = st->drop_in_place.ptr.as.place.local;
                    } else {
                        ptr_loc = drop_add_local(mir->arena, fn,
                                                 st->drop_in_place.ptr_type,
                                                 SYM_INVALID, true);
                        MirStmt ps;
                        memset(&ps, 0, sizeof(ps));
                        ps.kind = MIR_STMT_ASSIGN;
                        ps.span = st->span;
                        ps.lhs = drop_local_place(ptr_loc);
                        ps.rhs.kind = MIR_RVAL_USE;
                        ps.rhs.as.use_op = st->drop_in_place.ptr;
                        drop_push_stmt(mir->arena, fn, cur_bb, ps);
                    }
                    MirProj dp;
                    memset(&dp, 0, sizeof(dp));
                    dp.kind = MIR_PROJ_DEREF;
                    dp.field_type = st->drop_in_place.elem_type;
                    MirPlace deref_place = drop_append_proj(
                        mir->arena, drop_local_place(ptr_loc), dp);
                    MirBlockId cont_bb = drop_new_block(mir->arena, fn);
                    elaborate_drop_place(mir, fn, cur_bb, deref_place,
                                         st->drop_in_place.elem_type, cont_bb,
                                         st->span);
                    cur_bb = cont_bb;
                }
                transfer_stmt(cur_st, orig_locals, st);
            } else {
                    MirBlockId drop_bb = drop_new_block(mir->arena, fn);
                    drop_emit_switch(fn, cur_bb, flag_local[loc], 1, drop_bb,
                                     cont_bb, st->span);
                    drop_emit_bool_assign(mir->arena, fn, drop_bb,
                                          flag_local[loc], false, st->span);
                    elaborate_drop_place(mir, fn, drop_bb,
                                         drop_local_place(loc),
                                         fn->locals[loc].type, cont_bb,
                                         st->span);
                }
                cur_bb = cont_bb;
            } else if (st->kind == MIR_STMT_PTR_WRITE) {
                drop_push_stmt(mir->arena, fn, cur_bb, *st);
                clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                       orig_locals, &st->ptr_write.ptr,
                                       st->span);
                clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                       orig_locals, &st->ptr_write.val,
                                       st->span);
                transfer_stmt(cur_st, orig_locals, st);
            } else if (st->kind == MIR_STMT_DROP_IN_PLACE) {
                if (sema_type_needs_drop(mir->sema,
                                         st->drop_in_place.elem_type)) {
                    MirLocalId ptr_loc = 0;
                    if (st->drop_in_place.ptr.kind == MIR_OP_COPY &&
                        st->drop_in_place.ptr.as.place.proj_count == 0) {
                        ptr_loc = st->drop_in_place.ptr.as.place.local;
                    } else {
                        ptr_loc = drop_add_local(mir->arena, fn,
                                                 st->drop_in_place.ptr_type,
                                                 SYM_INVALID, true);
                        MirStmt ps;
                        memset(&ps, 0, sizeof(ps));
                        ps.kind = MIR_STMT_ASSIGN;
                        ps.span = st->span;
                        ps.lhs = drop_local_place(ptr_loc);
                        ps.rhs.kind = MIR_RVAL_USE;
                        ps.rhs.as.use_op = st->drop_in_place.ptr;
                        drop_push_stmt(mir->arena, fn, cur_bb, ps);
                    }
                    MirProj dp;
                    memset(&dp, 0, sizeof(dp));
                    dp.kind = MIR_PROJ_DEREF;
                    dp.field_type = st->drop_in_place.elem_type;
                    MirPlace deref_place = drop_append_proj(
                        mir->arena, drop_local_place(ptr_loc), dp);
                    MirBlockId cont_bb = drop_new_block(mir->arena, fn);
                    elaborate_drop_place(mir, fn, cur_bb, deref_place,
                                         st->drop_in_place.elem_type, cont_bb,
                                         st->span);
                    cur_bb = cont_bb;
                }
                transfer_stmt(cur_st, orig_locals, st);
            } else {
                drop_push_stmt(mir->arena, fn, cur_bb, *st);
                clear_flags_for_rvalue(mir->arena, fn, cur_bb, flag_local,
                                       orig_locals, &st->rhs, st->span);
                if (st->lhs.proj_count == 0 && st->lhs.local < orig_locals &&
                    flag_local[st->lhs.local] != 0) {
                    drop_emit_bool_assign(mir->arena, fn, cur_bb,
                                          flag_local[st->lhs.local], true,
                                          st->span);
                }
                transfer_stmt(cur_st, orig_locals, st);
            }
        }

        if (orig_term.kind == MIR_TERM_CALL) {
            for (size_t i = 0; i < orig_term.as.call.arg_count; i++) {
                clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                       orig_locals, &orig_term.as.call.args[i],
                                       orig_term.span);
            }
        } else if (orig_term.kind == MIR_TERM_CALL_DYN) {
            clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                   orig_locals,
                                   &orig_term.as.call_dyn.receiver,
                                   orig_term.span);
            for (size_t i = 0; i < orig_term.as.call_dyn.arg_count; i++) {
                clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                       orig_locals,
                                       &orig_term.as.call_dyn.args[i],
                                       orig_term.span);
            }
        } else if (orig_term.kind == MIR_TERM_CALL_INDIRECT) {
            clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                   orig_locals,
                                   &orig_term.as.call_indirect.callee,
                                   orig_term.span);
            for (size_t i = 0; i < orig_term.as.call_indirect.arg_count; i++) {
                clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                       orig_locals,
                                       &orig_term.as.call_indirect.args[i],
                                       orig_term.span);
            }
        } else if (orig_term.kind == MIR_TERM_SWITCH_INT) {
            clear_flag_for_operand(mir->arena, fn, cur_bb, flag_local,
                                   orig_locals, &orig_term.as.switch_int.discr,
                                   orig_term.span);
        }
        fn->blocks[cur_bb].term = orig_term;
    }

cleanup:
    free(in_st);
    free(out_st);
    free(reachable);
    free(needs_flag);
    free(flag_local);
    free(cur_st);
}

void mir_drop_elaborate(MirModule *mir, Interner *interner) {
    if (mir == NULL || interner == NULL) {
        return;
    }
    for (size_t i = 0; i < mir->fn_count; i++) {
        elaborate_fn(mir, &mir->fns[i], interner);
    }
}
