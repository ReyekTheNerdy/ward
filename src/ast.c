#include "ward/ast.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct AstWriter {
    char *buf;
    size_t cap;
    size_t len;
    const Interner *interner;
} AstWriter;

static void aw_init(AstWriter *w, const Interner *interner, char *buf,
                    size_t cap) {
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->interner = interner;
    if (buf != NULL && cap > 0) {
        buf[0] = '\0';
    }
}

static void aw_putc(AstWriter *w, char c) {
    if (w->buf != NULL && w->cap > 0 && w->len + 1 < w->cap) {
        w->buf[w->len] = c;
    }
    w->len++;
}

static void aw_puts(AstWriter *w, const char *s) {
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

static void aw_indent(AstWriter *w, int depth) {
    for (int i = 0; i < depth * 2; i++) {
        aw_putc(w, ' ');
    }
}

static void aw_printf(AstWriter *w, const char *fmt, ...) {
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

static void aw_sym(AstWriter *w, SymId sym) {
    const char *s = interner_cstr(w->interner, sym);
    aw_puts(w, s != NULL ? s : "<invalid>");
}

static void aw_escaped_str(AstWriter *w, SymId sym) {
    size_t slen = 0;
    const char *s = interner_get(w->interner, sym, &slen);
    aw_putc(w, '"');
    if (s != NULL) {
        for (size_t i = 0; i < slen; i++) {
            char c = s[i];
            switch (c) {
            case '\n':
                aw_puts(w, "\\n");
                break;
            case '\t':
                aw_puts(w, "\\t");
                break;
            case '\r':
                aw_puts(w, "\\r");
                break;
            case '\\':
                aw_puts(w, "\\\\");
                break;
            case '"':
                aw_puts(w, "\\\"");
                break;
            case '\0':
                aw_puts(w, "\\0");
                break;
            default:
                aw_putc(w, c);
                break;
            }
        }
    }
    aw_putc(w, '"');
}

static void aw_finish(AstWriter *w) {
    if (w->buf != NULL && w->cap > 0) {
        size_t end = w->len < w->cap - 1 ? w->len : w->cap - 1;
        w->buf[end] = '\0';
    }
}

const char *ast_unary_op_str(AstUnaryOp op) {
    switch (op) {
    case AST_UN_NEG:
        return "neg";
    case AST_UN_NOT:
        return "!";
    case AST_UN_BITNOT:
        return "~";
    case AST_UN_REF:
        return "&";
    case AST_UN_REF_MUT:
        return "&mut";
    case AST_UN_DEREF:
        return "*";
    }
    return "?";
}

const char *ast_bin_op_str(AstBinOp op) {
    switch (op) {
    case AST_BIN_ADD:
        return "+";
    case AST_BIN_SUB:
        return "-";
    case AST_BIN_MUL:
        return "*";
    case AST_BIN_DIV:
        return "/";
    case AST_BIN_MOD:
        return "%";
    case AST_BIN_BITAND:
        return "&";
    case AST_BIN_BITOR:
        return "|";
    case AST_BIN_BITXOR:
        return "^";
    case AST_BIN_SHL:
        return "<<";
    case AST_BIN_SHR:
        return ">>";
    case AST_BIN_EQ:
        return "==";
    case AST_BIN_NE:
        return "!=";
    case AST_BIN_LT:
        return "<";
    case AST_BIN_LE:
        return "<=";
    case AST_BIN_GT:
        return ">";
    case AST_BIN_GE:
        return ">=";
    case AST_BIN_AND:
        return "&&";
    case AST_BIN_OR:
        return "||";
    }
    return "?";
}

static void dump_expr(AstWriter *w, const AstExpr *expr);

static void dump_type(AstWriter *w, const AstType *ty) {
    if (ty == NULL) {
        aw_putc(w, '_');
        return;
    }
    switch (ty->kind) {
    case AST_TYPE_UNIT:
        aw_puts(w, "()");
        break;
    case AST_TYPE_TYPE:
        aw_puts(w, "type");
        break;
    case AST_TYPE_CALL:
        aw_puts(w, "(type-call ");
        for (size_t i = 0; i < ty->as.type_call.mod_path_len; i++) {
            aw_sym(w, ty->as.type_call.mod_path[i]);
            aw_puts(w, "::");
        }
        aw_sym(w, ty->as.type_call.callee);
        for (size_t i = 0; i < ty->as.type_call.arg_count; i++) {
            aw_putc(w, ' ');
            dump_expr(w, ty->as.type_call.args[i]);
        }
        for (size_t i = 0; i < ty->as.type_call.lifetime_arg_count; i++) {
            aw_putc(w, ' ');
            aw_sym(w, ty->as.type_call.lifetime_args[i]);
        }
        aw_putc(w, ')');
        break;
    case AST_TYPE_NAMED:
        if (ty->as.named.type_arg_count > 0 ||
            ty->as.named.lifetime_arg_count > 0) {
            aw_putc(w, '(');
            for (size_t i = 0; i < ty->as.named.mod_path_len; i++) {
                aw_sym(w, ty->as.named.mod_path[i]);
                aw_puts(w, "::");
            }
            aw_sym(w, ty->as.named.name);
            for (size_t i = 0; i < ty->as.named.lifetime_arg_count; i++) {
                aw_putc(w, ' ');
                aw_sym(w, ty->as.named.lifetime_args[i]);
            }
            for (size_t i = 0; i < ty->as.named.type_arg_count; i++) {
                aw_putc(w, ' ');
                dump_type(w, ty->as.named.type_args[i]);
            }
            aw_putc(w, ')');
        } else {
            for (size_t i = 0; i < ty->as.named.mod_path_len; i++) {
                aw_sym(w, ty->as.named.mod_path[i]);
                aw_puts(w, "::");
            }
            aw_sym(w, ty->as.named.name);
        }
        break;
    case AST_TYPE_PTR:
        aw_puts(w, ty->as.ptr.is_mut ? "(*mut " : "(*const ");
        dump_type(w, ty->as.ptr.pointee);
        aw_putc(w, ')');
        break;
    case AST_TYPE_REF:
        aw_puts(w, "(&");
        if (ty->as.ref.lifetime != SYM_INVALID) {
            aw_sym(w, ty->as.ref.lifetime);
            if (ty->as.ref.is_mut) {
                aw_puts(w, " mut ");
            } else {
                aw_putc(w, ' ');
            }
        } else {
            aw_puts(w, ty->as.ref.is_mut ? "mut " : " ");
        }
        dump_type(w, ty->as.ref.inner);
        aw_putc(w, ')');
        break;
    case AST_TYPE_ARRAY:
        aw_puts(w, "(array ");
        dump_type(w, ty->as.array.elem);
        aw_putc(w, ' ');
        dump_expr(w, ty->as.array.len_expr);
        aw_putc(w, ')');
        break;
    case AST_TYPE_SLICE:
        aw_puts(w, "(slice ");
        dump_type(w, ty->as.slice_elem);
        aw_putc(w, ')');
        break;
    case AST_TYPE_DYN:
        aw_puts(w, "(dyn ");
        aw_sym(w, ty->as.dyn.trait_name);
        aw_putc(w, ')');
        break;
    case AST_TYPE_FN_PTR:
        aw_putc(w, '(');
        if (ty->as.fn_ptr.is_unsafe) {
            aw_puts(w, "unsafe ");
        }
        aw_puts(w, "fn (");
        for (size_t i = 0; i < ty->as.fn_ptr.param_count; i++) {
            if (i > 0) {
                aw_putc(w, ' ');
            }
            dump_type(w, ty->as.fn_ptr.param_types[i]);
        }
        aw_puts(w, ") -> ");
        dump_type(w, ty->as.fn_ptr.ret_type);
        aw_putc(w, ')');
        break;
    }
}

static void dump_block(AstWriter *w, const AstBlock *block, int depth);

static void dump_pattern(AstWriter *w, const AstPattern *pat) {
    if (pat == NULL) {
        aw_puts(w, "<err>");
        return;
    }
    switch (pat->kind) {
    case AST_PAT_WILDCARD:
        aw_putc(w, '_');
        break;
    case AST_PAT_BOOL:
        aw_puts(w, pat->bool_val ? "true" : "false");
        break;
    case AST_PAT_INT:
        aw_printf(w, "%" PRId64, pat->int_val);
        break;
    case AST_PAT_CHAR:
        aw_printf(w, "'\\x%02" PRIx64 "'", (uint64_t)pat->int_val);
        break;
    case AST_PAT_BYTE:
        aw_printf(w, "b'\\x%02" PRIx64 "'", (uint64_t)pat->int_val);
        break;
    case AST_PAT_NONE:
        aw_puts(w, "None");
        break;
    case AST_PAT_SOME:
    case AST_PAT_OK:
    case AST_PAT_ERR: {
        const char *tag = pat->kind == AST_PAT_SOME
                              ? "Some"
                              : (pat->kind == AST_PAT_OK ? "Ok" : "Err");
        aw_printf(w, "(%s", tag);
        for (size_t i = 0; i < pat->binding_count; i++) {
            aw_putc(w, ' ');
            if (pat->bindings[i] == SYM_INVALID) {
                aw_putc(w, '_');
            } else {
                aw_sym(w, pat->bindings[i]);
            }
        }
        aw_putc(w, ')');
        break;
    }
    case AST_PAT_VARIANT:
        if (pat->binding_count > 0) {
            aw_putc(w, '(');
        }
        aw_sym(w, pat->type_name);
        aw_puts(w, "::");
        aw_sym(w, pat->member);
        for (size_t i = 0; i < pat->binding_count; i++) {
            aw_putc(w, ' ');
            if (pat->bindings[i] == SYM_INVALID) {
                aw_putc(w, '_');
            } else {
                aw_sym(w, pat->bindings[i]);
            }
        }
        if (pat->binding_count > 0) {
            aw_putc(w, ')');
        }
        break;
    case AST_PAT_OR:
        aw_puts(w, "(or");
        for (size_t i = 0; i < pat->alt_count; i++) {
            aw_putc(w, ' ');
            dump_pattern(w, pat->alts[i]);
        }
        aw_putc(w, ')');
        break;
    }
}

static void dump_expr(AstWriter *w, const AstExpr *expr) {
    if (expr == NULL) {
        aw_puts(w, "<err>");
        return;
    }
    switch (expr->kind) {
    case AST_EXPR_INT_LIT:
        aw_printf(w, "%" PRIu64, expr->as.int_val);
        break;
    case AST_EXPR_FLOAT_LIT:
        aw_printf(w, "%.17g", expr->as.float_val);
        break;
    case AST_EXPR_CHAR_LIT:
        aw_printf(w, "'\\x%02" PRIx64 "'", expr->as.int_val);
        break;
    case AST_EXPR_BYTE_LIT:
        aw_printf(w, "b'\\x%02" PRIx64 "'", expr->as.int_val);
        break;
    case AST_EXPR_BOOL_LIT:
        aw_puts(w, expr->as.bool_val ? "true" : "false");
        break;
    case AST_EXPR_STR_LIT:
        aw_escaped_str(w, expr->as.str_sym);
        break;
    case AST_EXPR_UNIT_LIT:
        aw_puts(w, "()");
        break;
    case AST_EXPR_IDENT:
        aw_sym(w, expr->as.ident);
        break;
    case AST_EXPR_UNARY:
        aw_putc(w, '(');
        aw_puts(w, ast_unary_op_str(expr->as.unary.op));
        aw_putc(w, ' ');
        dump_expr(w, expr->as.unary.operand);
        aw_putc(w, ')');
        break;
    case AST_EXPR_BINARY:
        aw_putc(w, '(');
        aw_puts(w, ast_bin_op_str(expr->as.binary.op));
        aw_putc(w, ' ');
        dump_expr(w, expr->as.binary.lhs);
        aw_putc(w, ' ');
        dump_expr(w, expr->as.binary.rhs);
        aw_putc(w, ')');
        break;
    case AST_EXPR_CALL:
        aw_puts(w, "(call ");
        dump_expr(w, expr->as.call.callee);
        for (size_t i = 0; i < expr->as.call.arg_count; i++) {
            aw_putc(w, ' ');
            dump_expr(w, expr->as.call.args[i]);
        }
        aw_putc(w, ')');
        break;
    case AST_EXPR_PATH:
        if (expr->as.path.type_call != NULL) {
            dump_expr(w, expr->as.path.type_call);
        } else {
            aw_sym(w, expr->as.path.type_name);
        }
        aw_puts(w, "::");
        aw_sym(w, expr->as.path.member);
        break;
    case AST_EXPR_FIELD:
        aw_puts(w, "(. ");
        dump_expr(w, expr->as.field.base);
        aw_putc(w, ' ');
        aw_sym(w, expr->as.field.field);
        aw_putc(w, ')');
        break;
    case AST_EXPR_STRUCT_LIT:
        aw_puts(w, "(struct-lit ");
        if (expr->as.struct_lit.type_call != NULL) {
            dump_expr(w, expr->as.struct_lit.type_call);
        } else {
            aw_sym(w, expr->as.struct_lit.type_name);
        }
        aw_puts(w, " (");
        for (size_t i = 0; i < expr->as.struct_lit.field_count; i++) {
            if (i > 0) {
                aw_putc(w, ' ');
            }
            aw_putc(w, '(');
            aw_sym(w, expr->as.struct_lit.fields[i].name);
            aw_putc(w, ' ');
            dump_expr(w, expr->as.struct_lit.fields[i].value);
            aw_putc(w, ')');
        }
        aw_puts(w, "))");
        break;
    case AST_EXPR_MATCH:
        aw_puts(w, "(match ");
        dump_expr(w, expr->as.match_expr.scrutinee);
        for (size_t i = 0; i < expr->as.match_expr.arm_count; i++) {
            const AstMatchArm *arm = &expr->as.match_expr.arms[i];
            aw_puts(w, " (arm ");
            dump_pattern(w, arm->pat);
            aw_putc(w, ' ');
            if (arm->block_body != NULL) {
                dump_block(w, arm->block_body, 2);
            } else {
                dump_expr(w, arm->expr_body);
            }
            aw_putc(w, ')');
        }
        aw_putc(w, ')');
        break;
    case AST_EXPR_TRY:
        aw_puts(w, "(try ");
        dump_expr(w, expr->as.try_expr.operand);
        aw_putc(w, ')');
        break;
    case AST_EXPR_COMPTIME_BLOCK:
        aw_puts(w, "(comptime ");
        if (expr->as.comptime_block != NULL &&
            expr->as.comptime_block->stmt_count == 0 &&
            expr->as.comptime_block->tail_expr != NULL) {
            aw_puts(w, "(block ");
            dump_expr(w, expr->as.comptime_block->tail_expr);
            aw_putc(w, ')');
        } else {
            dump_block(w, expr->as.comptime_block, 2);
        }
        aw_putc(w, ')');
        break;
    case AST_EXPR_ANON_STRUCT:
        aw_puts(w, "(struct (");
        for (size_t i = 0; i < expr->as.anon_struct.field_count; i++) {
            if (i > 0) {
                aw_putc(w, ' ');
            }
            aw_putc(w, '(');
            aw_sym(w, expr->as.anon_struct.fields[i].name);
            aw_putc(w, ' ');
            dump_type(w, expr->as.anon_struct.fields[i].type);
            aw_putc(w, ')');
        }
        aw_putc(w, ')');
        for (size_t i = 0; i < expr->as.anon_struct.trait_impl_count; i++) {
            const AstItem *ti = expr->as.anon_struct.trait_impls[i];
            aw_puts(w, " (impl ");
            aw_sym(w, ti->trait_name);
            aw_putc(w, ')');
        }
        aw_putc(w, ')');
        break;
    case AST_EXPR_TYPE_LIT:
        aw_puts(w, "(type-lit ");
        dump_type(w, expr->as.type_lit);
        aw_putc(w, ')');
        break;
    case AST_EXPR_STATIC_REF:
        aw_puts(w, "(static-ref ");
        dump_expr(w, expr->as.static_ref.value);
        aw_putc(w, ')');
        break;
    case AST_EXPR_ARRAY_REPEAT:
        aw_puts(w, "(array-repeat ");
        dump_expr(w, expr->as.array_repeat.elem);
        aw_putc(w, ' ');
        dump_expr(w, expr->as.array_repeat.len_expr);
        aw_putc(w, ')');
        break;
    case AST_EXPR_ARRAY_LIT:
        aw_puts(w, "(array");
        for (size_t i = 0; i < expr->as.array_lit.elem_count; i++) {
            aw_putc(w, ' ');
            dump_expr(w, expr->as.array_lit.elems[i]);
        }
        aw_putc(w, ')');
        break;
    case AST_EXPR_INDEX:
        aw_puts(w, "(index ");
        dump_expr(w, expr->as.index.base);
        aw_putc(w, ' ');
        dump_expr(w, expr->as.index.index);
        aw_putc(w, ')');
        break;
    case AST_EXPR_SLICE:
        aw_puts(w, "(slice ");
        dump_expr(w, expr->as.slice.base);
        aw_putc(w, ' ');
        if (expr->as.slice.start != NULL) {
            dump_expr(w, expr->as.slice.start);
        } else {
            aw_putc(w, '_');
        }
        aw_putc(w, ' ');
        if (expr->as.slice.end != NULL) {
            dump_expr(w, expr->as.slice.end);
        } else {
            aw_putc(w, '_');
        }
        aw_putc(w, ')');
        break;
    case AST_EXPR_CAST:
        aw_puts(w, "(as ");
        dump_expr(w, expr->as.cast.expr);
        aw_putc(w, ' ');
        dump_type(w, expr->as.cast.target_type);
        aw_putc(w, ')');
        break;
    case AST_EXPR_UNSAFE_BLOCK:
        aw_puts(w, "(unsafe ");
        dump_block(w, expr->as.unsafe_block, 2);
        aw_putc(w, ')');
        break;
    }
}

static void dump_stmt(AstWriter *w, const AstStmt *stmt, int depth);

static void dump_block(AstWriter *w, const AstBlock *block, int depth) {
    aw_puts(w, "(block");
    if (block != NULL) {
        for (size_t i = 0; i < block->stmt_count; i++) {
            aw_putc(w, '\n');
            aw_indent(w, depth + 1);
            dump_stmt(w, block->stmts[i], depth + 1);
        }
        if (block->tail_expr != NULL) {
            aw_putc(w, '\n');
            aw_indent(w, depth + 1);
            aw_puts(w, "(tail ");
            dump_expr(w, block->tail_expr);
            aw_putc(w, ')');
        }
    }
    aw_putc(w, ')');
}

static void dump_stmt(AstWriter *w, const AstStmt *stmt, int depth) {
    if (stmt == NULL) {
        aw_puts(w, "<err>");
        return;
    }
    switch (stmt->kind) {
    case AST_STMT_LET:
    case AST_STMT_VAR:
        aw_puts(w, stmt->kind == AST_STMT_LET ? "(let " : "(var ");
        aw_sym(w, stmt->as.binding.name);
        aw_putc(w, ' ');
        dump_type(w, stmt->as.binding.type);
        if (stmt->as.binding.init != NULL) {
            aw_putc(w, ' ');
            dump_expr(w, stmt->as.binding.init);
        }
        aw_putc(w, ')');
        break;
    case AST_STMT_ASSIGN:
        aw_puts(w, "(assign ");
        dump_expr(w, stmt->as.assign.target);
        aw_putc(w, ' ');
        dump_expr(w, stmt->as.assign.value);
        aw_putc(w, ')');
        break;
    case AST_STMT_IF:
        aw_puts(w, stmt->as.if_stmt.is_comptime ? "(comptime-if " : "(if ");
        dump_expr(w, stmt->as.if_stmt.cond);
        aw_putc(w, '\n');
        aw_indent(w, depth + 1);
        dump_block(w, stmt->as.if_stmt.then_block, depth + 1);
        if (stmt->as.if_stmt.else_if != NULL) {
            aw_putc(w, '\n');
            aw_indent(w, depth + 1);
            dump_stmt(w, stmt->as.if_stmt.else_if, depth + 1);
        } else if (stmt->as.if_stmt.else_block != NULL) {
            aw_putc(w, '\n');
            aw_indent(w, depth + 1);
            dump_block(w, stmt->as.if_stmt.else_block, depth + 1);
        }
        aw_putc(w, ')');
        break;
    case AST_STMT_IF_LET:
        aw_puts(w, "(if-let ");
        dump_pattern(w, stmt->as.if_let_stmt.pat);
        aw_putc(w, ' ');
        dump_expr(w, stmt->as.if_let_stmt.expr);
        aw_putc(w, '\n');
        aw_indent(w, depth + 1);
        dump_block(w, stmt->as.if_let_stmt.then_block, depth + 1);
        if (stmt->as.if_let_stmt.else_if != NULL) {
            aw_putc(w, '\n');
            aw_indent(w, depth + 1);
            dump_stmt(w, stmt->as.if_let_stmt.else_if, depth + 1);
        } else if (stmt->as.if_let_stmt.else_block != NULL) {
            aw_putc(w, '\n');
            aw_indent(w, depth + 1);
            dump_block(w, stmt->as.if_let_stmt.else_block, depth + 1);
        }
        aw_putc(w, ')');
        break;
    case AST_STMT_WHILE:
        aw_puts(w, "(while ");
        dump_expr(w, stmt->as.while_stmt.cond);
        aw_putc(w, '\n');
        aw_indent(w, depth + 1);
        dump_block(w, stmt->as.while_stmt.body, depth + 1);
        aw_putc(w, ')');
        break;
    case AST_STMT_FOR:
        aw_puts(w, "(for ");
        aw_sym(w, stmt->as.for_stmt.var_name);
        aw_putc(w, ' ');
        if (stmt->as.for_stmt.is_range) {
            aw_puts(w, "(range ");
            dump_expr(w, stmt->as.for_stmt.start_expr);
            aw_putc(w, ' ');
            dump_expr(w, stmt->as.for_stmt.end_expr);
            aw_putc(w, ')');
        } else {
            dump_expr(w, stmt->as.for_stmt.start_expr);
        }
        aw_putc(w, '\n');
        aw_indent(w, depth + 1);
        dump_block(w, stmt->as.for_stmt.body, depth + 1);
        aw_putc(w, ')');
        break;
    case AST_STMT_BREAK:
        aw_puts(w, "(break)");
        break;
    case AST_STMT_CONTINUE:
        aw_puts(w, "(continue)");
        break;
    case AST_STMT_RETURN:
        if (stmt->as.ret_stmt.value != NULL) {
            aw_puts(w, "(return ");
            dump_expr(w, stmt->as.ret_stmt.value);
            aw_putc(w, ')');
        } else {
            aw_puts(w, "(return)");
        }
        break;
    case AST_STMT_EXPR:
        aw_puts(w, "(expr ");
        dump_expr(w, stmt->as.expr_stmt.expr);
        aw_putc(w, ')');
        break;
    case AST_STMT_BLOCK:
        dump_block(w, stmt->as.block, depth);
        break;
    case AST_STMT_COMPTIME_ASSERT:
        aw_puts(w, "(comptime-assert ");
        dump_expr(w, stmt->as.comptime_assert.cond);
        if (stmt->as.comptime_assert.msg != NULL) {
            aw_putc(w, ' ');
            dump_expr(w, stmt->as.comptime_assert.msg);
        }
        aw_putc(w, ')');
        break;
    }
}

static void dump_param_type(AstWriter *w, const AstParam *param) {
    if (param->extra_bound_count > 0) {
        aw_puts(w, "(+ ");
        dump_type(w, param->type);
        for (size_t b = 0; b < param->extra_bound_count; b++) {
            aw_putc(w, ' ');
            dump_type(w, param->extra_bounds[b]);
        }
        aw_putc(w, ')');
    } else {
        dump_type(w, param->type);
    }
}

static void dump_params(AstWriter *w, const AstParam *params, size_t count) {
    aw_putc(w, '(');
    for (size_t i = 0; i < count; i++) {
        if (i > 0) {
            aw_putc(w, ' ');
        }
        aw_putc(w, '(');
        if (params[i].is_comptime) {
            aw_puts(w, "comptime ");
        }
        aw_sym(w, params[i].name);
        aw_putc(w, ' ');
        dump_param_type(w, &params[i]);
        aw_putc(w, ')');
    }
    aw_putc(w, ')');
}

static void dump_item(AstWriter *w, const AstItem *item, int depth) {
    if (item == NULL) {
        return;
    }
    switch (item->kind) {
    case AST_ITEM_EXTERN_FN:
        aw_puts(w, item->is_pub ? "(pub extern " : "(extern ");
        aw_escaped_str(w, item->abi);
        aw_puts(w, " fn ");
        aw_sym(w, item->name);
        aw_putc(w, ' ');
        dump_params(w, item->params, item->param_count);
        aw_puts(w, " -> ");
        dump_type(w, item->ret_type);
        aw_putc(w, ')');
        break;
    case AST_ITEM_FN:
        aw_putc(w, '(');
        if (item->is_pub) {
            aw_puts(w, "pub ");
        }
        aw_puts(w, item->is_unsafe ? "unsafe fn " : "fn ");
        aw_sym(w, item->name);
        aw_putc(w, ' ');
        dump_params(w, item->params, item->param_count);
        aw_puts(w, " -> ");
        dump_type(w, item->ret_type);
        if (item->body != NULL) {
            aw_putc(w, '\n');
            aw_indent(w, depth + 1);
            dump_block(w, item->body, depth + 1);
        }
        aw_putc(w, ')');
        break;
    case AST_ITEM_STRUCT:
    case AST_ITEM_EXTERN_STRUCT:
        aw_putc(w, '(');
        if (item->is_pub) {
            aw_puts(w, "pub ");
        }
        if (item->kind == AST_ITEM_EXTERN_STRUCT) {
            aw_puts(w, "extern ");
            aw_escaped_str(w, item->abi);
            aw_puts(w, " struct ");
        } else {
            aw_puts(w, "struct ");
        }
        aw_sym(w, item->name);
        aw_puts(w, " (");
        for (size_t i = 0; i < item->field_count; i++) {
            if (i > 0) {
                aw_putc(w, ' ');
            }
            aw_putc(w, '(');
            if (item->fields[i].is_pub) {
                aw_puts(w, "pub ");
            }
            aw_sym(w, item->fields[i].name);
            aw_putc(w, ' ');
            dump_type(w, item->fields[i].type);
            aw_putc(w, ')');
        }
        aw_puts(w, "))");
        break;
    case AST_ITEM_ENUM:
        aw_puts(w, item->is_pub ? "(pub enum " : "(enum ");
        aw_sym(w, item->name);
        aw_puts(w, " (");
        for (size_t i = 0; i < item->variant_count; i++) {
            if (i > 0) {
                aw_putc(w, ' ');
            }
            aw_putc(w, '(');
            aw_sym(w, item->variants[i].name);
            for (size_t j = 0; j < item->variants[i].payload_count; j++) {
                aw_putc(w, ' ');
                dump_type(w, item->variants[i].payload_types[j]);
            }
            aw_putc(w, ')');
        }
        aw_puts(w, "))");
        break;
    case AST_ITEM_TRAIT:
        aw_puts(w, item->is_pub ? "(pub trait " : "(trait ");
        aw_sym(w, item->name);
        for (size_t i = 0; i < item->method_count; i++) {
            aw_putc(w, '\n');
            aw_indent(w, depth + 1);
            dump_item(w, item->methods[i], depth + 1);
        }
        aw_putc(w, ')');
        break;
    case AST_ITEM_IMPL:
        aw_puts(w, "(impl ");
        if (item->param_count > 0) {
            for (size_t i = 0; i < item->param_count; i++) {
                aw_puts(w, "(comptime ");
                aw_sym(w, item->params[i].name);
                aw_putc(w, ' ');
                dump_param_type(w, &item->params[i]);
                aw_puts(w, ") ");
            }
        }
        if (item->trait_name != SYM_INVALID) {
            aw_sym(w, item->trait_name);
            aw_puts(w, " for ");
        }
        if (item->target_type != NULL) {
            dump_type(w, item->target_type);
        } else {
            aw_sym(w, item->name);
        }
        for (size_t i = 0; i < item->method_count; i++) {
            aw_putc(w, '\n');
            aw_indent(w, depth + 1);
            dump_item(w, item->methods[i], depth + 1);
        }
        aw_putc(w, ')');
        break;
    case AST_ITEM_CONST:
    case AST_ITEM_STATIC:
        aw_putc(w, '(');
        if (item->is_pub) {
            aw_puts(w, "pub ");
        }
        if (item->kind == AST_ITEM_CONST) {
            aw_puts(w, "const ");
        } else {
            aw_puts(w, item->is_mut ? "static mut " : "static ");
        }
        aw_sym(w, item->name);
        aw_putc(w, ' ');
        dump_type(w, item->ret_type);
        aw_putc(w, ' ');
        dump_expr(w, item->init_expr);
        aw_putc(w, ')');
        break;
    case AST_ITEM_TYPE_ALIAS:
        aw_puts(w, item->is_pub ? "(pub type " : "(type ");
        aw_sym(w, item->name);
        aw_putc(w, ' ');
        dump_type(w, item->ret_type);
        aw_putc(w, ')');
        break;
    case AST_ITEM_MOD:
        aw_puts(w, item->is_pub ? "(pub mod " : "(mod ");
        aw_sym(w, item->name);
        aw_putc(w, ')');
        break;
    case AST_ITEM_USE:
        aw_puts(w, item->is_pub ? "(pub use " : "(use ");
        for (size_t i = 0; i < item->use_path_len; i++) {
            aw_sym(w, item->use_path[i]);
            aw_puts(w, "::");
        }
        if (item->use_name_count == 1) {
            aw_sym(w, item->use_names[0]);
            if (item->use_aliases != NULL &&
                item->use_aliases[0] != SYM_INVALID) {
                aw_puts(w, " as ");
                aw_sym(w, item->use_aliases[0]);
            }
        } else {
            aw_putc(w, '{');
            for (size_t i = 0; i < item->use_name_count; i++) {
                if (i > 0) {
                    aw_puts(w, ", ");
                }
                aw_sym(w, item->use_names[i]);
                if (item->use_aliases != NULL &&
                    item->use_aliases[i] != SYM_INVALID) {
                    aw_puts(w, " as ");
                    aw_sym(w, item->use_aliases[i]);
                }
            }
            aw_putc(w, '}');
        }
        aw_putc(w, ')');
        break;
    }
}

size_t ast_dump_module(const AstModule *mod, const Interner *interner,
                       char *buf, size_t buf_size) {
    AstWriter w;
    aw_init(&w, interner, buf, buf_size);
    if (mod == NULL || mod->item_count == 0) {
        aw_puts(&w, "(module)\n");
    } else {
        aw_puts(&w, "(module\n");
        for (size_t i = 0; i < mod->item_count; i++) {
            aw_indent(&w, 1);
            dump_item(&w, mod->items[i], 1);
            aw_putc(&w, '\n');
        }
        aw_puts(&w, ")\n");
    }
    aw_finish(&w);
    return w.len;
}

/* ---------- Deep AST Cloning ---------- */

static AstType *clone_type(Arena *arena, const AstType *ty);
static AstExpr *clone_expr(Arena *arena, const AstExpr *expr);
static AstStmt *clone_stmt(Arena *arena, const AstStmt *stmt);
static AstBlock *clone_block(Arena *arena, const AstBlock *block);

static AstType *clone_type(Arena *arena, const AstType *ty) {
    if (ty == NULL) {
        return NULL;
    }
    AstType *out = ARENA_NEW(arena, AstType);
    if (out == NULL) {
        return NULL;
    }
    *out = *ty;
    switch (ty->kind) {
    case AST_TYPE_UNIT:
    case AST_TYPE_TYPE:
        break;
    case AST_TYPE_NAMED:
        if (ty->as.named.lifetime_arg_count > 0) {
            size_t n = ty->as.named.lifetime_arg_count;
            out->as.named.lifetime_args = ARENA_NEW_ARRAY(arena, SymId, n);
            out->as.named.lifetime_arg_spans = ARENA_NEW_ARRAY(arena, Span, n);
            memcpy(out->as.named.lifetime_args, ty->as.named.lifetime_args,
                   n * sizeof(SymId));
            memcpy(out->as.named.lifetime_arg_spans,
                   ty->as.named.lifetime_arg_spans, n * sizeof(Span));
        }
        if (ty->as.named.type_arg_count > 0) {
            size_t n = ty->as.named.type_arg_count;
            out->as.named.type_args = ARENA_NEW_ARRAY(arena, AstType *, n);
            for (size_t i = 0; i < n; i++) {
                out->as.named.type_args[i] =
                    clone_type(arena, ty->as.named.type_args[i]);
            }
        }
        break;
    case AST_TYPE_PTR:
        out->as.ptr.pointee = clone_type(arena, ty->as.ptr.pointee);
        break;
    case AST_TYPE_REF:
        out->as.ref.inner = clone_type(arena, ty->as.ref.inner);
        break;
    case AST_TYPE_CALL:
        if (ty->as.type_call.mod_path_len > 0) {
            size_t n = ty->as.type_call.mod_path_len;
            out->as.type_call.mod_path = ARENA_NEW_ARRAY(arena, SymId, n);
            out->as.type_call.mod_path_spans = ARENA_NEW_ARRAY(arena, Span, n);
            memcpy(out->as.type_call.mod_path, ty->as.type_call.mod_path,
                   n * sizeof(SymId));
            memcpy(out->as.type_call.mod_path_spans,
                   ty->as.type_call.mod_path_spans, n * sizeof(Span));
        }
        if (ty->as.type_call.arg_count > 0) {
            size_t n = ty->as.type_call.arg_count;
            out->as.type_call.args = ARENA_NEW_ARRAY(arena, AstExpr *, n);
            for (size_t i = 0; i < n; i++) {
                out->as.type_call.args[i] =
                    clone_expr(arena, ty->as.type_call.args[i]);
            }
        }
        if (ty->as.type_call.lifetime_arg_count > 0) {
            size_t n = ty->as.type_call.lifetime_arg_count;
            out->as.type_call.lifetime_args = ARENA_NEW_ARRAY(arena, SymId, n);
            out->as.type_call.lifetime_arg_spans =
                ARENA_NEW_ARRAY(arena, Span, n);
            memcpy(out->as.type_call.lifetime_args,
                   ty->as.type_call.lifetime_args, n * sizeof(SymId));
            memcpy(out->as.type_call.lifetime_arg_spans,
                   ty->as.type_call.lifetime_arg_spans, n * sizeof(Span));
        }
        break;
    case AST_TYPE_ARRAY:
        out->as.array.elem = clone_type(arena, ty->as.array.elem);
        out->as.array.len_expr = clone_expr(arena, ty->as.array.len_expr);
        break;
    case AST_TYPE_SLICE:
        out->as.slice_elem = clone_type(arena, ty->as.slice_elem);
        break;
    case AST_TYPE_DYN:
        break;
    case AST_TYPE_FN_PTR:
        if (ty->as.fn_ptr.param_count > 0) {
            size_t n = ty->as.fn_ptr.param_count;
            out->as.fn_ptr.param_types = ARENA_NEW_ARRAY(arena, AstType *, n);
            for (size_t i = 0; i < n; i++) {
                out->as.fn_ptr.param_types[i] =
                    clone_type(arena, ty->as.fn_ptr.param_types[i]);
            }
        }
        out->as.fn_ptr.ret_type = clone_type(arena, ty->as.fn_ptr.ret_type);
        break;
    }
    return out;
}

static AstPattern *clone_pattern(Arena *arena, const AstPattern *pat) {
    if (pat == NULL) {
        return NULL;
    }
    AstPattern *out = ARENA_NEW(arena, AstPattern);
    if (out == NULL) {
        return NULL;
    }
    *out = *pat;
    if (pat->binding_count > 0) {
        size_t n = pat->binding_count;
        out->bindings = ARENA_NEW_ARRAY(arena, SymId, n);
        out->binding_spans = ARENA_NEW_ARRAY(arena, Span, n);
        memcpy(out->bindings, pat->bindings, n * sizeof(SymId));
        memcpy(out->binding_spans, pat->binding_spans, n * sizeof(Span));
    }
    if (pat->alt_count > 0) {
        size_t n = pat->alt_count;
        out->alts = ARENA_NEW_ARRAY(arena, AstPattern *, n);
        for (size_t i = 0; i < n; i++) {
            out->alts[i] = clone_pattern(arena, pat->alts[i]);
        }
    }
    return out;
}

static AstExpr *clone_expr(Arena *arena, const AstExpr *expr) {
    if (expr == NULL) {
        return NULL;
    }
    AstExpr *out = ARENA_NEW(arena, AstExpr);
    if (out == NULL) {
        return NULL;
    }
    *out = *expr;
    switch (expr->kind) {
    case AST_EXPR_INT_LIT:
    case AST_EXPR_FLOAT_LIT:
    case AST_EXPR_CHAR_LIT:
    case AST_EXPR_BYTE_LIT:
    case AST_EXPR_BOOL_LIT:
    case AST_EXPR_STR_LIT:
    case AST_EXPR_UNIT_LIT:
    case AST_EXPR_IDENT:
        break;
    case AST_EXPR_PATH:
        if (expr->as.path.type_call != NULL) {
            out->as.path.type_call = clone_expr(arena, expr->as.path.type_call);
        }
        break;
    case AST_EXPR_UNARY:
        out->as.unary.operand = clone_expr(arena, expr->as.unary.operand);
        break;
    case AST_EXPR_BINARY:
        out->as.binary.lhs = clone_expr(arena, expr->as.binary.lhs);
        out->as.binary.rhs = clone_expr(arena, expr->as.binary.rhs);
        break;
    case AST_EXPR_CALL:
        out->as.call.callee = clone_expr(arena, expr->as.call.callee);
        if (expr->as.call.arg_count > 0) {
            size_t n = expr->as.call.arg_count;
            out->as.call.args = ARENA_NEW_ARRAY(arena, AstExpr *, n);
            for (size_t i = 0; i < n; i++) {
                out->as.call.args[i] = clone_expr(arena, expr->as.call.args[i]);
            }
        }
        break;
    case AST_EXPR_FIELD:
        out->as.field.base = clone_expr(arena, expr->as.field.base);
        break;
    case AST_EXPR_STRUCT_LIT:
        if (expr->as.struct_lit.type_call != NULL) {
            out->as.struct_lit.type_call =
                clone_expr(arena, expr->as.struct_lit.type_call);
        }
        if (expr->as.struct_lit.field_count > 0) {
            size_t n = expr->as.struct_lit.field_count;
            out->as.struct_lit.fields = ARENA_NEW_ARRAY(arena, AstFieldInit, n);
            for (size_t i = 0; i < n; i++) {
                out->as.struct_lit.fields[i] = expr->as.struct_lit.fields[i];
                out->as.struct_lit.fields[i].value =
                    clone_expr(arena, expr->as.struct_lit.fields[i].value);
            }
        }
        break;
    case AST_EXPR_MATCH:
        out->as.match_expr.scrutinee =
            clone_expr(arena, expr->as.match_expr.scrutinee);
        if (expr->as.match_expr.arm_count > 0) {
            size_t n = expr->as.match_expr.arm_count;
            out->as.match_expr.arms = ARENA_NEW_ARRAY(arena, AstMatchArm, n);
            for (size_t i = 0; i < n; i++) {
                out->as.match_expr.arms[i].span =
                    expr->as.match_expr.arms[i].span;
                out->as.match_expr.arms[i].pat =
                    clone_pattern(arena, expr->as.match_expr.arms[i].pat);
                out->as.match_expr.arms[i].block_body =
                    clone_block(arena, expr->as.match_expr.arms[i].block_body);
                out->as.match_expr.arms[i].expr_body =
                    clone_expr(arena, expr->as.match_expr.arms[i].expr_body);
            }
        }
        break;
    case AST_EXPR_TRY:
        out->as.try_expr.operand = clone_expr(arena, expr->as.try_expr.operand);
        break;
    case AST_EXPR_COMPTIME_BLOCK:
        out->as.comptime_block = clone_block(arena, expr->as.comptime_block);
        break;
    case AST_EXPR_ANON_STRUCT:
        if (expr->as.anon_struct.lifetime_param_count > 0) {
            size_t n = expr->as.anon_struct.lifetime_param_count;
            out->as.anon_struct.lifetime_params =
                ARENA_NEW_ARRAY(arena, SymId, n);
            out->as.anon_struct.lifetime_param_spans =
                ARENA_NEW_ARRAY(arena, Span, n);
            memcpy(out->as.anon_struct.lifetime_params,
                   expr->as.anon_struct.lifetime_params, n * sizeof(SymId));
            memcpy(out->as.anon_struct.lifetime_param_spans,
                   expr->as.anon_struct.lifetime_param_spans, n * sizeof(Span));
        }
        if (expr->as.anon_struct.field_count > 0) {
            size_t n = expr->as.anon_struct.field_count;
            out->as.anon_struct.fields = ARENA_NEW_ARRAY(arena, AstFieldDef, n);
            for (size_t i = 0; i < n; i++) {
                out->as.anon_struct.fields[i] = expr->as.anon_struct.fields[i];
                out->as.anon_struct.fields[i].type =
                    clone_type(arena, expr->as.anon_struct.fields[i].type);
            }
        }
        if (expr->as.anon_struct.method_count > 0) {
            size_t n = expr->as.anon_struct.method_count;
            out->as.anon_struct.methods = ARENA_NEW_ARRAY(arena, AstItem *, n);
            for (size_t i = 0; i < n; i++) {
                AstItem *m = expr->as.anon_struct.methods[i];
                out->as.anon_struct.methods[i] =
                    ast_clone_fn_item(arena, m, m->name, false);
            }
        }
        if (expr->as.anon_struct.trait_impl_count > 0) {
            size_t n = expr->as.anon_struct.trait_impl_count;
            out->as.anon_struct.trait_impls =
                ARENA_NEW_ARRAY(arena, AstItem *, n);
            for (size_t i = 0; i < n; i++) {
                const AstItem *src_ti = expr->as.anon_struct.trait_impls[i];
                AstItem *ti = ARENA_NEW(arena, AstItem);
                *ti = *src_ti;
                if (src_ti->method_count > 0) {
                    ti->methods =
                        ARENA_NEW_ARRAY(arena, AstItem *, src_ti->method_count);
                    for (size_t j = 0; j < src_ti->method_count; j++) {
                        AstItem *m = src_ti->methods[j];
                        ti->methods[j] =
                            ast_clone_fn_item(arena, m, m->name, false);
                    }
                }
                out->as.anon_struct.trait_impls[i] = ti;
            }
        }
        break;
    case AST_EXPR_TYPE_LIT:
        out->as.type_lit = clone_type(arena, expr->as.type_lit);
        break;
    case AST_EXPR_STATIC_REF:
        out->as.static_ref.value = clone_expr(arena, expr->as.static_ref.value);
        break;
    case AST_EXPR_ARRAY_REPEAT:
        out->as.array_repeat.elem =
            clone_expr(arena, expr->as.array_repeat.elem);
        out->as.array_repeat.len_expr =
            clone_expr(arena, expr->as.array_repeat.len_expr);
        break;
    case AST_EXPR_ARRAY_LIT:
        if (expr->as.array_lit.elem_count > 0) {
            size_t n = expr->as.array_lit.elem_count;
            out->as.array_lit.elems = ARENA_NEW_ARRAY(arena, AstExpr *, n);
            for (size_t i = 0; i < n; i++) {
                out->as.array_lit.elems[i] =
                    clone_expr(arena, expr->as.array_lit.elems[i]);
            }
        }
        break;
    case AST_EXPR_INDEX:
        out->as.index.base = clone_expr(arena, expr->as.index.base);
        out->as.index.index = clone_expr(arena, expr->as.index.index);
        break;
    case AST_EXPR_SLICE:
        out->as.slice.base = clone_expr(arena, expr->as.slice.base);
        out->as.slice.start = clone_expr(arena, expr->as.slice.start);
        out->as.slice.end = clone_expr(arena, expr->as.slice.end);
        break;
    case AST_EXPR_CAST:
        out->as.cast.expr = clone_expr(arena, expr->as.cast.expr);
        out->as.cast.target_type = clone_type(arena, expr->as.cast.target_type);
        break;
    case AST_EXPR_UNSAFE_BLOCK:
        out->as.unsafe_block = clone_block(arena, expr->as.unsafe_block);
        break;
    }
    return out;
}

static AstStmt *clone_stmt(Arena *arena, const AstStmt *stmt) {
    if (stmt == NULL) {
        return NULL;
    }
    AstStmt *out = ARENA_NEW(arena, AstStmt);
    if (out == NULL) {
        return NULL;
    }
    *out = *stmt;
    switch (stmt->kind) {
    case AST_STMT_LET:
    case AST_STMT_VAR:
        out->as.binding.type = clone_type(arena, stmt->as.binding.type);
        out->as.binding.init = clone_expr(arena, stmt->as.binding.init);
        break;
    case AST_STMT_ASSIGN:
        out->as.assign.target = clone_expr(arena, stmt->as.assign.target);
        out->as.assign.value = clone_expr(arena, stmt->as.assign.value);
        break;
    case AST_STMT_IF:
        out->as.if_stmt.cond = clone_expr(arena, stmt->as.if_stmt.cond);
        out->as.if_stmt.then_block =
            clone_block(arena, stmt->as.if_stmt.then_block);
        out->as.if_stmt.else_if = clone_stmt(arena, stmt->as.if_stmt.else_if);
        out->as.if_stmt.else_block =
            clone_block(arena, stmt->as.if_stmt.else_block);
        break;
    case AST_STMT_IF_LET:
        out->as.if_let_stmt.pat = clone_pattern(arena, stmt->as.if_let_stmt.pat);
        out->as.if_let_stmt.expr = clone_expr(arena, stmt->as.if_let_stmt.expr);
        out->as.if_let_stmt.then_block =
            clone_block(arena, stmt->as.if_let_stmt.then_block);
        out->as.if_let_stmt.else_if =
            clone_stmt(arena, stmt->as.if_let_stmt.else_if);
        out->as.if_let_stmt.else_block =
            clone_block(arena, stmt->as.if_let_stmt.else_block);
        break;
    case AST_STMT_WHILE:
        out->as.while_stmt.cond = clone_expr(arena, stmt->as.while_stmt.cond);
        out->as.while_stmt.body = clone_block(arena, stmt->as.while_stmt.body);
        break;
    case AST_STMT_FOR:
        out->as.for_stmt.start_expr =
            clone_expr(arena, stmt->as.for_stmt.start_expr);
        out->as.for_stmt.end_expr =
            clone_expr(arena, stmt->as.for_stmt.end_expr);
        out->as.for_stmt.body = clone_block(arena, stmt->as.for_stmt.body);
        break;
    case AST_STMT_BREAK:
    case AST_STMT_CONTINUE:
        break;
    case AST_STMT_RETURN:
        out->as.ret_stmt.value = clone_expr(arena, stmt->as.ret_stmt.value);
        break;
    case AST_STMT_EXPR:
        out->as.expr_stmt.expr = clone_expr(arena, stmt->as.expr_stmt.expr);
        break;
    case AST_STMT_BLOCK:
        out->as.block = clone_block(arena, stmt->as.block);
        break;
    case AST_STMT_COMPTIME_ASSERT:
        out->as.comptime_assert.cond =
            clone_expr(arena, stmt->as.comptime_assert.cond);
        out->as.comptime_assert.msg =
            clone_expr(arena, stmt->as.comptime_assert.msg);
        break;
    }
    return out;
}

static AstBlock *clone_block(Arena *arena, const AstBlock *block) {
    if (block == NULL) {
        return NULL;
    }
    AstBlock *out = ARENA_NEW(arena, AstBlock);
    if (out == NULL) {
        return NULL;
    }
    out->span = block->span;
    out->stmt_count = block->stmt_count;
    if (block->stmt_count > 0) {
        out->stmts = ARENA_NEW_ARRAY(arena, AstStmt *, block->stmt_count);
        for (size_t i = 0; i < block->stmt_count; i++) {
            out->stmts[i] = clone_stmt(arena, block->stmts[i]);
        }
    }
    out->tail_expr = clone_expr(arena, block->tail_expr);
    return out;
}

AstItem *ast_clone_fn_item(Arena *arena, const AstItem *fn, SymId new_name,
                           bool strip_comptime_params) {
    if (fn == NULL) {
        return NULL;
    }
    AstItem *out = ARENA_NEW(arena, AstItem);
    if (out == NULL) {
        return NULL;
    }
    *out = *fn;
    out->name = new_name;

    if (fn->lifetime_param_count > 0) {
        size_t n = fn->lifetime_param_count;
        out->lifetime_params = ARENA_NEW_ARRAY(arena, SymId, n);
        out->lifetime_param_spans = ARENA_NEW_ARRAY(arena, Span, n);
        memcpy(out->lifetime_params, fn->lifetime_params, n * sizeof(SymId));
        memcpy(out->lifetime_param_spans, fn->lifetime_param_spans,
               n * sizeof(Span));
    }

    size_t kept_params = 0;
    for (size_t i = 0; i < fn->param_count; i++) {
        if (!strip_comptime_params || !fn->params[i].is_comptime) {
            kept_params++;
        }
    }
    out->param_count = kept_params;
    out->params = NULL;
    if (kept_params > 0) {
        out->params = ARENA_NEW_ARRAY(arena, AstParam, kept_params);
        size_t idx = 0;
        for (size_t i = 0; i < fn->param_count; i++) {
            if (!strip_comptime_params || !fn->params[i].is_comptime) {
                out->params[idx] = fn->params[i];
                if (strip_comptime_params) {
                    out->params[idx].is_comptime = false;
                    out->params[idx].extra_bounds = NULL;
                    out->params[idx].extra_bound_count = 0;
                } else if (fn->params[i].extra_bound_count > 0) {
                    size_t bn = fn->params[i].extra_bound_count;
                    out->params[idx].extra_bounds =
                        ARENA_NEW_ARRAY(arena, AstType *, bn);
                    for (size_t b = 0; b < bn; b++) {
                        out->params[idx].extra_bounds[b] =
                            clone_type(arena, fn->params[i].extra_bounds[b]);
                    }
                }
                out->params[idx].type = clone_type(arena, fn->params[i].type);
                idx++;
            }
        }
    }

    out->ret_type = clone_type(arena, fn->ret_type);
    out->body = clone_block(arena, fn->body);
    return out;
}

AstType *ast_clone_type(Arena *arena, const AstType *ty) {
    return clone_type(arena, ty);
}
