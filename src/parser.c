#include "ward/parser.h"

#include <stdbool.h>
#include <string.h>

static void advance(Parser *p) {
    p->prev = p->cur;
    p->cur = lexer_next(&p->lexer);
}

static bool check(const Parser *p, TokenKind kind) {
    return p->cur.kind == kind;
}

static bool match(Parser *p, TokenKind kind) {
    if (check(p, kind)) {
        advance(p);
        return true;
    }
    return false;
}

static bool expect(Parser *p, TokenKind kind, const char *code) {
    if (check(p, kind)) {
        advance(p);
        return true;
    }
    if (p->cur.kind != TOK_ERROR) {
        diag_error(p->diags, code, p->cur.span, "expected %s, found %s",
                   token_kind_name(kind), token_kind_name(p->cur.kind));
    }
    return false;
}

static void sync_stmt(Parser *p) {
    while (!check(p, TOK_EOF)) {
        if (check(p, TOK_SEMI)) {
            advance(p);
            return;
        }
        if (check(p, TOK_RBRACE) || check(p, TOK_KW_LET) ||
            check(p, TOK_KW_VAR) || check(p, TOK_KW_IF) ||
            check(p, TOK_KW_WHILE) || check(p, TOK_KW_RETURN)) {
            return;
        }
        advance(p);
    }
}

static void sync_item(Parser *p) {
    while (!check(p, TOK_EOF) && !check(p, TOK_KW_FN) &&
           !check(p, TOK_KW_EXTERN) && !check(p, TOK_KW_STRUCT) &&
           !check(p, TOK_KW_ENUM) && !check(p, TOK_KW_TRAIT) &&
           !check(p, TOK_KW_IMPL)) {
        advance(p);
    }
}

/* Forward declarations */
static AstType *parse_type(Parser *p);
static AstPattern *parse_pattern(Parser *p);
static AstExpr *parse_expr(Parser *p, int min_bp);
static AstBlock *parse_block(Parser *p);
static AstStmt *parse_stmt(Parser *p);
static AstStmt *parse_if_stmt(Parser *p);

static bool parse_pat_bindings(Parser *p, SymId **out_syms, Span **out_spans,
                               size_t *out_count) {
    *out_syms = NULL;
    *out_spans = NULL;
    *out_count = 0;

    if (!expect(p, TOK_LPAREN, "E0201")) {
        return false;
    }

    SymId *syms = NULL;
    Span *spans = NULL;
    size_t count = 0;
    size_t cap = 0;

    if (!check(p, TOK_RPAREN)) {
        for (;;) {
            if (!expect(p, TOK_IDENT, "E0201")) {
                return false;
            }
            const char *name = interner_cstr(p->interner, p->prev.sym);
            SymId sym = (name != NULL && strcmp(name, "_") == 0) ? SYM_INVALID
                                                                 : p->prev.sym;
            Span sp = p->prev.span;

            if (count == cap) {
                size_t new_cap = cap == 0 ? 4 : cap * 2;
                SymId *ns = ARENA_NEW_ARRAY(p->arena, SymId, new_cap);
                Span *nsp = ARENA_NEW_ARRAY(p->arena, Span, new_cap);
                if (ns == NULL || nsp == NULL) {
                    return false;
                }
                if (count > 0) {
                    memcpy(ns, syms, count * sizeof(SymId));
                    memcpy(nsp, spans, count * sizeof(Span));
                }
                syms = ns;
                spans = nsp;
                cap = new_cap;
            }
            syms[count] = sym;
            spans[count] = sp;
            count++;

            if (!match(p, TOK_COMMA)) {
                break;
            }
            if (check(p, TOK_RPAREN)) {
                break;
            }
        }
    }

    if (!expect(p, TOK_RPAREN, "E0201")) {
        return false;
    }

    *out_syms = syms;
    *out_spans = spans;
    *out_count = count;
    return true;
}

static AstPattern *parse_pattern(Parser *p) {
    Token tok = p->cur;
    if (tok.kind == TOK_KW_TRUE || tok.kind == TOK_KW_FALSE) {
        advance(p);
        AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
        pat->kind = AST_PAT_BOOL;
        pat->span = tok.span;
        pat->bool_val = (tok.kind == TOK_KW_TRUE);
        return pat;
    }
    if (tok.kind == TOK_INT_LIT) {
        advance(p);
        AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
        pat->kind = AST_PAT_INT;
        pat->span = tok.span;
        pat->int_val = (int64_t)tok.int_val;
        return pat;
    }
    if (tok.kind == TOK_MINUS) {
        advance(p);
        if (!expect(p, TOK_INT_LIT, "E0201")) {
            return NULL;
        }
        AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
        pat->kind = AST_PAT_INT;
        pat->span = span_merge(tok.span, p->prev.span);
        pat->int_val = -(int64_t)p->prev.int_val;
        return pat;
    }
    if (tok.kind == TOK_IDENT) {
        advance(p);
        const char *name = interner_cstr(p->interner, tok.sym);
        if (name != NULL && strcmp(name, "_") == 0) {
            AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
            pat->kind = AST_PAT_WILDCARD;
            pat->span = tok.span;
            return pat;
        }

        if (match(p, TOK_COLON_COLON)) {
            if (!expect(p, TOK_IDENT, "E0201")) {
                return NULL;
            }
            SymId member = p->prev.sym;
            Span member_span = p->prev.span;
            const char *mname = interner_cstr(p->interner, member);

            AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
            pat->type_name = tok.sym;
            pat->type_span = tok.span;
            pat->member = member;
            pat->member_span = member_span;

            if (name != NULL && strcmp(name, "Option") == 0 && mname != NULL &&
                strcmp(mname, "None") == 0) {
                pat->kind = AST_PAT_NONE;
                pat->span = span_merge(tok.span, member_span);
                return pat;
            }
            if (name != NULL && strcmp(name, "Option") == 0 && mname != NULL &&
                strcmp(mname, "Some") == 0) {
                pat->kind = AST_PAT_SOME;
                if (!parse_pat_bindings(p, &pat->bindings, &pat->binding_spans,
                                        &pat->binding_count)) {
                    return NULL;
                }
                pat->span = span_merge(tok.span, p->prev.span);
                return pat;
            }
            if (name != NULL && strcmp(name, "Result") == 0 && mname != NULL &&
                (strcmp(mname, "Ok") == 0 || strcmp(mname, "Err") == 0)) {
                pat->kind =
                    strcmp(mname, "Ok") == 0 ? AST_PAT_OK : AST_PAT_ERR;
                if (!parse_pat_bindings(p, &pat->bindings, &pat->binding_spans,
                                        &pat->binding_count)) {
                    return NULL;
                }
                pat->span = span_merge(tok.span, p->prev.span);
                return pat;
            }

            pat->kind = AST_PAT_VARIANT;
            if (check(p, TOK_LPAREN)) {
                if (!parse_pat_bindings(p, &pat->bindings, &pat->binding_spans,
                                        &pat->binding_count)) {
                    return NULL;
                }
                pat->span = span_merge(tok.span, p->prev.span);
            } else {
                pat->span = span_merge(tok.span, member_span);
            }
            return pat;
        }

        if (name != NULL && strcmp(name, "None") == 0) {
            AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
            pat->kind = AST_PAT_NONE;
            pat->span = tok.span;
            return pat;
        }
        if (name != NULL &&
            (strcmp(name, "Some") == 0 || strcmp(name, "Ok") == 0 ||
             strcmp(name, "Err") == 0)) {
            AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
            if (strcmp(name, "Some") == 0) {
                pat->kind = AST_PAT_SOME;
            } else if (strcmp(name, "Ok") == 0) {
                pat->kind = AST_PAT_OK;
            } else {
                pat->kind = AST_PAT_ERR;
            }
            if (!parse_pat_bindings(p, &pat->bindings, &pat->binding_spans,
                                    &pat->binding_count)) {
                return NULL;
            }
            pat->span = span_merge(tok.span, p->prev.span);
            return pat;
        }

        diag_error(p->diags, "E0201", tok.span,
                   "unexpected identifier '%s' in pattern",
                   name != NULL ? name : "");
        return NULL;
    }

    if (tok.kind != TOK_ERROR) {
        diag_error(p->diags, "E0201", tok.span, "expected pattern, found %s",
                   token_kind_name(tok.kind));
    }
    return NULL;
}

static AstType *make_unit_type(Parser *p, Span span) {
    AstType *ty = ARENA_NEW(p->arena, AstType);
    if (ty == NULL) {
        return NULL;
    }
    ty->kind = AST_TYPE_UNIT;
    ty->span = span;
    return ty;
}

static AstExpr *parse_expr(Parser *p, int min_bp);
static AstItem *parse_fn_item(Parser *p, bool is_extern, SymId abi,
                              Span start_span);

static AstType *parse_type(Parser *p) {
    if (check(p, TOK_KW_TYPE)) {
        Token tok = p->cur;
        advance(p);
        AstType *ty = ARENA_NEW(p->arena, AstType);
        if (ty == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_TYPE;
        ty->span = tok.span;
        return ty;
    }

    if (check(p, TOK_LPAREN)) {
        Span start = p->cur.span;
        advance(p);
        if (!expect(p, TOK_RPAREN, "E0202")) {
            return NULL;
        }
        return make_unit_type(p, span_merge(start, p->prev.span));
    }

    if (check(p, TOK_STAR)) {
        Span start = p->cur.span;
        advance(p);
        bool is_mut = false;
        if (match(p, TOK_KW_CONST)) {
            is_mut = false;
        } else if (match(p, TOK_KW_MUT)) {
            is_mut = true;
        } else {
            if (p->cur.kind != TOK_ERROR) {
                diag_error(p->diags, "E0202", p->cur.span,
                           "expected 'const' or 'mut' after '*' in pointer "
                           "type, found %s",
                           token_kind_name(p->cur.kind));
            }
            return NULL;
        }
        AstType *pointee = parse_type(p);
        if (pointee == NULL) {
            return NULL;
        }
        AstType *ty = ARENA_NEW(p->arena, AstType);
        if (ty == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_PTR;
        ty->span = span_merge(start, pointee->span);
        ty->as.ptr.is_mut = is_mut;
        ty->as.ptr.pointee = pointee;
        return ty;
    }

    if (check(p, TOK_KW_DYN)) {
        Span start = p->cur.span;
        advance(p);
        if (!expect(p, TOK_IDENT, "E0202")) {
            return NULL;
        }
        AstType *ty = ARENA_NEW(p->arena, AstType);
        if (ty == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_DYN;
        ty->span = span_merge(start, p->prev.span);
        ty->as.dyn.trait_name = p->prev.sym;
        ty->as.dyn.trait_span = p->prev.span;
        return ty;
    }

    if (check(p, TOK_LBRACKET)) {
        Span start = p->cur.span;
        advance(p);
        AstType *elem = parse_type(p);
        if (elem == NULL) {
            return NULL;
        }
        if (!expect(p, TOK_SEMI, "E0202")) {
            return NULL;
        }
        bool saved = p->allow_struct_lit;
        p->allow_struct_lit = true;
        AstExpr *len_expr = parse_expr(p, 0);
        p->allow_struct_lit = saved;
        if (len_expr == NULL) {
            return NULL;
        }
        if (!expect(p, TOK_RBRACKET, "E0202")) {
            return NULL;
        }
        AstType *ty = ARENA_NEW(p->arena, AstType);
        if (ty == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_ARRAY;
        ty->span = span_merge(start, p->prev.span);
        ty->as.array.elem = elem;
        ty->as.array.len_expr = len_expr;
        return ty;
    }

    if (check(p, TOK_AMP)) {
        Span start = p->cur.span;
        advance(p);
        SymId lifetime = SYM_INVALID;
        Span lt_span = span_make(FILE_ID_INVALID, 0, 0);
        if (match(p, TOK_LIFETIME)) {
            lifetime = p->prev.sym;
            lt_span = p->prev.span;
        }
        bool is_mut = match(p, TOK_KW_MUT);
        AstType *inner = parse_type(p);
        if (inner == NULL) {
            return NULL;
        }
        AstType *ty = ARENA_NEW(p->arena, AstType);
        if (ty == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_REF;
        ty->span = span_merge(start, inner->span);
        ty->as.ref.is_mut = is_mut;
        ty->as.ref.lifetime = lifetime;
        ty->as.ref.lifetime_span = lt_span;
        ty->as.ref.inner = inner;
        return ty;
    }

    if (check(p, TOK_IDENT)) {
        Token tok = p->cur;
        advance(p);

        /* Type-generating function call in type position: `Pair(i32)` */
        if (match(p, TOK_LPAREN)) {
            AstExpr **args = NULL;
            size_t count = 0;
            size_t cap = 0;
            if (!check(p, TOK_RPAREN)) {
                for (;;) {
                    bool saved = p->allow_struct_lit;
                    p->allow_struct_lit = true;
                    AstExpr *arg = parse_expr(p, 0);
                    p->allow_struct_lit = saved;
                    if (arg == NULL) {
                        return NULL;
                    }
                    if (count == cap) {
                        size_t new_cap = cap == 0 ? 4 : cap * 2;
                        AstExpr **next =
                            ARENA_NEW_ARRAY(p->arena, AstExpr *, new_cap);
                        if (next == NULL) {
                            return NULL;
                        }
                        if (count > 0) {
                            memcpy(next, args, count * sizeof(AstExpr *));
                        }
                        args = next;
                        cap = new_cap;
                    }
                    args[count++] = arg;
                    if (!match(p, TOK_COMMA)) {
                        break;
                    }
                    if (check(p, TOK_RPAREN)) {
                        break;
                    }
                }
            }
            if (!expect(p, TOK_RPAREN, "E0202")) {
                return NULL;
            }
            AstType *ty = ARENA_NEW(p->arena, AstType);
            if (ty == NULL) {
                return NULL;
            }
            ty->kind = AST_TYPE_CALL;
            ty->span = span_merge(tok.span, p->prev.span);
            ty->as.type_call.callee = tok.sym;
            ty->as.type_call.callee_span = tok.span;
            ty->as.type_call.args = args;
            ty->as.type_call.arg_count = count;
            return ty;
        }

        SymId *lt_args = NULL;
        Span *lt_spans = NULL;
        size_t lt_count = 0;
        size_t lt_cap = 0;
        AstType **type_args = NULL;
        size_t arg_count = 0;
        size_t arg_cap = 0;
        Span end_span = tok.span;

        if (match(p, TOK_LT)) {
            if (!check(p, TOK_GT)) {
                for (;;) {
                    if (match(p, TOK_LIFETIME)) {
                        if (lt_count == lt_cap) {
                            size_t new_cap = lt_cap == 0 ? 4 : lt_cap * 2;
                            SymId *ns = ARENA_NEW_ARRAY(p->arena, SymId, new_cap);
                            Span *nsp = ARENA_NEW_ARRAY(p->arena, Span, new_cap);
                            if (ns == NULL || nsp == NULL) {
                                return NULL;
                            }
                            if (lt_count > 0) {
                                memcpy(ns, lt_args, lt_count * sizeof(SymId));
                                memcpy(nsp, lt_spans, lt_count * sizeof(Span));
                            }
                            lt_args = ns;
                            lt_spans = nsp;
                            lt_cap = new_cap;
                        }
                        lt_args[lt_count] = p->prev.sym;
                        lt_spans[lt_count] = p->prev.span;
                        lt_count++;
                    } else {
                        AstType *arg = parse_type(p);
                        if (arg == NULL) {
                            return NULL;
                        }
                        if (arg_count == arg_cap) {
                            size_t new_cap = arg_cap == 0 ? 4 : arg_cap * 2;
                            AstType **next =
                                ARENA_NEW_ARRAY(p->arena, AstType *, new_cap);
                            if (next == NULL) {
                                return NULL;
                            }
                            if (arg_count > 0) {
                                memcpy(next, type_args,
                                       arg_count * sizeof(AstType *));
                            }
                            type_args = next;
                            arg_cap = new_cap;
                        }
                        type_args[arg_count++] = arg;
                    }

                    if (!match(p, TOK_COMMA)) {
                        break;
                    }
                    if (check(p, TOK_GT)) {
                        break;
                    }
                }
            }
            if (!expect(p, TOK_GT, "E0202")) {
                return NULL;
            }
            end_span = p->prev.span;
        }

        AstType *ty = ARENA_NEW(p->arena, AstType);
        if (ty == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_NAMED;
        ty->span = span_merge(tok.span, end_span);
        ty->as.named.name = tok.sym;
        ty->as.named.lifetime_args = lt_args;
        ty->as.named.lifetime_arg_spans = lt_spans;
        ty->as.named.lifetime_arg_count = lt_count;
        ty->as.named.type_args = type_args;
        ty->as.named.type_arg_count = arg_count;
        return ty;
    }

    if (p->cur.kind != TOK_ERROR) {
        diag_error(p->diags, "E0202", p->cur.span, "expected type, found %s",
                   token_kind_name(p->cur.kind));
    }
    return NULL;
}

static bool infix_binding_power(TokenKind kind, int *out_lbp, int *out_rbp,
                                AstBinOp *out_op) {
    switch (kind) {
    case TOK_PIPE_PIPE:
        *out_lbp = 10;
        *out_rbp = 11;
        *out_op = AST_BIN_OR;
        return true;
    case TOK_AMP_AMP:
        *out_lbp = 20;
        *out_rbp = 21;
        *out_op = AST_BIN_AND;
        return true;
    case TOK_EQ_EQ:
        *out_lbp = 30;
        *out_rbp = 31;
        *out_op = AST_BIN_EQ;
        return true;
    case TOK_BANG_EQ:
        *out_lbp = 30;
        *out_rbp = 31;
        *out_op = AST_BIN_NE;
        return true;
    case TOK_LT:
        *out_lbp = 40;
        *out_rbp = 41;
        *out_op = AST_BIN_LT;
        return true;
    case TOK_LT_EQ:
        *out_lbp = 40;
        *out_rbp = 41;
        *out_op = AST_BIN_LE;
        return true;
    case TOK_GT:
        *out_lbp = 40;
        *out_rbp = 41;
        *out_op = AST_BIN_GT;
        return true;
    case TOK_GT_EQ:
        *out_lbp = 40;
        *out_rbp = 41;
        *out_op = AST_BIN_GE;
        return true;
    case TOK_PLUS:
        *out_lbp = 50;
        *out_rbp = 51;
        *out_op = AST_BIN_ADD;
        return true;
    case TOK_MINUS:
        *out_lbp = 50;
        *out_rbp = 51;
        *out_op = AST_BIN_SUB;
        return true;
    case TOK_STAR:
        *out_lbp = 60;
        *out_rbp = 61;
        *out_op = AST_BIN_MUL;
        return true;
    case TOK_SLASH:
        *out_lbp = 60;
        *out_rbp = 61;
        *out_op = AST_BIN_DIV;
        return true;
    case TOK_PERCENT:
        *out_lbp = 60;
        *out_rbp = 61;
        *out_op = AST_BIN_MOD;
        return true;
    default:
        return false;
    }
}

static AstExpr *parse_prefix_expr(Parser *p) {
    Token tok = p->cur;
    switch (tok.kind) {
    case TOK_INT_LIT: {
        advance(p);
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_INT_LIT;
        e->span = tok.span;
        e->as.int_val = tok.int_val;
        return e;
    }
    case TOK_KW_TRUE:
    case TOK_KW_FALSE: {
        advance(p);
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_BOOL_LIT;
        e->span = tok.span;
        e->as.bool_val = (tok.kind == TOK_KW_TRUE);
        return e;
    }
    case TOK_STR_LIT: {
        advance(p);
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_STR_LIT;
        e->span = tok.span;
        e->as.str_sym = tok.sym;
        return e;
    }
    case TOK_KW_TYPE: {
        advance(p);
        AstType *ty = ARENA_NEW(p->arena, AstType);
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (ty == NULL || e == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_TYPE;
        ty->span = tok.span;
        e->kind = AST_EXPR_TYPE_LIT;
        e->span = tok.span;
        e->as.type_lit = ty;
        return e;
    }
    case TOK_KW_COMPTIME: {
        advance(p);
        if (!check(p, TOK_LBRACE)) {
            if (p->cur.kind != TOK_ERROR) {
                diag_error(p->diags, "E0201", p->cur.span,
                           "expected '{' after 'comptime' in expression, "
                           "found %s",
                           token_kind_name(p->cur.kind));
            }
            return NULL;
        }
        AstBlock *blk = parse_block(p);
        if (blk == NULL) {
            return NULL;
        }
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_COMPTIME_BLOCK;
        e->span = span_merge(tok.span, blk->span);
        e->as.comptime_block = blk;
        return e;
    }
    case TOK_KW_STRUCT: {
        advance(p);
        if (!expect(p, TOK_LBRACE, "E0201")) {
            return NULL;
        }
        AstFieldDef *fields = NULL;
        size_t fcount = 0;
        size_t fcap = 0;
        AstItem **methods = NULL;
        size_t mcount = 0;
        size_t mcap = 0;

        while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
            if (check(p, TOK_KW_FN)) {
                AstItem *m = parse_fn_item(p, false, SYM_INVALID, p->cur.span);
                if (m == NULL) {
                    return NULL;
                }
                if (mcount == mcap) {
                    size_t new_cap = mcap == 0 ? 4 : mcap * 2;
                    AstItem **next =
                        ARENA_NEW_ARRAY(p->arena, AstItem *, new_cap);
                    if (next == NULL) {
                        return NULL;
                    }
                    if (mcount > 0) {
                        memcpy(next, methods, mcount * sizeof(AstItem *));
                    }
                    methods = next;
                    mcap = new_cap;
                }
                methods[mcount++] = m;
                (void)match(p, TOK_COMMA);
                continue;
            }
            if (!expect(p, TOK_IDENT, "E0201")) {
                return NULL;
            }
            SymId fname = p->prev.sym;
            Span fname_span = p->prev.span;
            if (!expect(p, TOK_COLON, "E0201")) {
                return NULL;
            }
            AstType *ftype = parse_type(p);
            if (ftype == NULL) {
                return NULL;
            }
            if (fcount == fcap) {
                size_t new_cap = fcap == 0 ? 4 : fcap * 2;
                AstFieldDef *next =
                    ARENA_NEW_ARRAY(p->arena, AstFieldDef, new_cap);
                if (next == NULL) {
                    return NULL;
                }
                if (fcount > 0) {
                    memcpy(next, fields, fcount * sizeof(AstFieldDef));
                }
                fields = next;
                fcap = new_cap;
            }
            fields[fcount].name = fname;
            fields[fcount].name_span = fname_span;
            fields[fcount].type = ftype;
            fields[fcount].span = span_merge(fname_span, ftype->span);
            fcount++;

            if (!match(p, TOK_COMMA)) {
                if (!check(p, TOK_RBRACE) && !check(p, TOK_KW_FN)) {
                    break;
                }
            }
        }
        if (!expect(p, TOK_RBRACE, "E0201")) {
            return NULL;
        }
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_ANON_STRUCT;
        e->span = span_merge(tok.span, p->prev.span);
        e->as.anon_struct.fields = fields;
        e->as.anon_struct.field_count = fcount;
        e->as.anon_struct.methods = methods;
        e->as.anon_struct.method_count = mcount;
        return e;
    }
    case TOK_IDENT: {
        const char *id_str = interner_cstr(p->interner, tok.sym);
        if (id_str != NULL &&
            (strcmp(id_str, "Option") == 0 || strcmp(id_str, "Result") == 0)) {
            /* Peek for `<` to support `Option<i32>` / `Result<T, E>` as type args */
            Parser saved_p = *p;
            advance(p);
            if (check(p, TOK_LT)) {
                *p = saved_p;
                AstType *ty = parse_type(p);
                if (ty == NULL) {
                    return NULL;
                }
                AstExpr *e = ARENA_NEW(p->arena, AstExpr);
                if (e == NULL) {
                    return NULL;
                }
                e->kind = AST_EXPR_TYPE_LIT;
                e->span = ty->span;
                e->as.type_lit = ty;
                return e;
            }
            *p = saved_p;
        }
        advance(p);
        if (match(p, TOK_COLON_COLON)) {
            if (!expect(p, TOK_IDENT, "E0201")) {
                return NULL;
            }
            AstExpr *e = ARENA_NEW(p->arena, AstExpr);
            if (e == NULL) {
                return NULL;
            }
            e->kind = AST_EXPR_PATH;
            e->span = span_merge(tok.span, p->prev.span);
            e->as.path.type_name = tok.sym;
            e->as.path.type_span = tok.span;
            e->as.path.member = p->prev.sym;
            e->as.path.member_span = p->prev.span;
            return e;
        }
        if (p->allow_struct_lit && match(p, TOK_LBRACE)) {
            AstFieldInit *fields = NULL;
            size_t count = 0;
            size_t cap = 0;

            if (!check(p, TOK_RBRACE)) {
                for (;;) {
                    if (!expect(p, TOK_IDENT, "E0201")) {
                        return NULL;
                    }
                    SymId fname = p->prev.sym;
                    Span fname_span = p->prev.span;
                    if (!expect(p, TOK_COLON, "E0201")) {
                        return NULL;
                    }
                    bool saved = p->allow_struct_lit;
                    p->allow_struct_lit = true;
                    AstExpr *val = parse_expr(p, 0);
                    p->allow_struct_lit = saved;
                    if (val == NULL) {
                        return NULL;
                    }
                    if (count == cap) {
                        size_t new_cap = cap == 0 ? 4 : cap * 2;
                        AstFieldInit *next =
                            ARENA_NEW_ARRAY(p->arena, AstFieldInit, new_cap);
                        if (next == NULL) {
                            return NULL;
                        }
                        if (count > 0) {
                            memcpy(next, fields, count * sizeof(AstFieldInit));
                        }
                        fields = next;
                        cap = new_cap;
                    }
                    fields[count].name = fname;
                    fields[count].name_span = fname_span;
                    fields[count].value = val;
                    fields[count].span = span_merge(fname_span, val->span);
                    count++;

                    if (!match(p, TOK_COMMA)) {
                        break;
                    }
                    if (check(p, TOK_RBRACE)) {
                        break;
                    }
                }
            }
            if (!expect(p, TOK_RBRACE, "E0201")) {
                return NULL;
            }
            AstExpr *e = ARENA_NEW(p->arena, AstExpr);
            if (e == NULL) {
                return NULL;
            }
            e->kind = AST_EXPR_STRUCT_LIT;
            e->span = span_merge(tok.span, p->prev.span);
            e->as.struct_lit.type_name = tok.sym;
            e->as.struct_lit.type_span = tok.span;
            e->as.struct_lit.fields = fields;
            e->as.struct_lit.field_count = count;
            return e;
        }
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_IDENT;
        e->span = tok.span;
        e->as.ident = tok.sym;
        return e;
    }
    case TOK_LPAREN: {
        advance(p);
        if (match(p, TOK_RPAREN)) {
            AstExpr *e = ARENA_NEW(p->arena, AstExpr);
            if (e == NULL) {
                return NULL;
            }
            e->kind = AST_EXPR_UNIT_LIT;
            e->span = span_merge(tok.span, p->prev.span);
            return e;
        }
        bool saved = p->allow_struct_lit;
        p->allow_struct_lit = true;
        AstExpr *inner = parse_expr(p, 0);
        p->allow_struct_lit = saved;
        if (inner == NULL) {
            return NULL;
        }
        if (!expect(p, TOK_RPAREN, "E0201")) {
            return NULL;
        }
        inner->span = span_merge(tok.span, p->prev.span);
        return inner;
    }
    case TOK_KW_MATCH: {
        advance(p);
        bool saved = p->allow_struct_lit;
        p->allow_struct_lit = false;
        AstExpr *scrutinee = parse_expr(p, 0);
        p->allow_struct_lit = saved;
        if (scrutinee == NULL || !expect(p, TOK_LBRACE, "E0201")) {
            return NULL;
        }

        AstMatchArm *arms = NULL;
        size_t count = 0;
        size_t cap = 0;

        while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
            AstPattern *pat = parse_pattern(p);
            if (pat == NULL) {
                return NULL;
            }
            if (!expect(p, TOK_FAT_ARROW, "E0201")) {
                return NULL;
            }

            AstBlock *blk = NULL;
            AstExpr *body_expr = NULL;
            Span end_span = pat->span;

            if (check(p, TOK_LBRACE)) {
                blk = parse_block(p);
                if (blk == NULL) {
                    return NULL;
                }
                end_span = blk->span;
                (void)match(p, TOK_COMMA);
            } else {
                bool saved_arm = p->allow_struct_lit;
                p->allow_struct_lit = true;
                body_expr = parse_expr(p, 0);
                p->allow_struct_lit = saved_arm;
                if (body_expr == NULL) {
                    return NULL;
                }
                end_span = body_expr->span;
                if (!check(p, TOK_RBRACE)) {
                    if (!expect(p, TOK_COMMA, "E0201")) {
                        return NULL;
                    }
                }
            }

            if (count == cap) {
                size_t new_cap = cap == 0 ? 4 : cap * 2;
                AstMatchArm *next =
                    ARENA_NEW_ARRAY(p->arena, AstMatchArm, new_cap);
                if (next == NULL) {
                    return NULL;
                }
                if (count > 0) {
                    memcpy(next, arms, count * sizeof(AstMatchArm));
                }
                arms = next;
                cap = new_cap;
            }
            arms[count].pat = pat;
            arms[count].block_body = blk;
            arms[count].expr_body = body_expr;
            arms[count].span = span_merge(pat->span, end_span);
            count++;
        }

        if (!expect(p, TOK_RBRACE, "E0201")) {
            return NULL;
        }

        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_MATCH;
        e->span = span_merge(tok.span, p->prev.span);
        e->as.match_expr.scrutinee = scrutinee;
        e->as.match_expr.arms = arms;
        e->as.match_expr.arm_count = count;
        return e;
    }
    case TOK_LBRACKET: {
        advance(p);
        bool saved = p->allow_struct_lit;
        p->allow_struct_lit = true;
        AstExpr *elem = parse_expr(p, 0);
        if (elem == NULL) {
            p->allow_struct_lit = saved;
            return NULL;
        }
        if (!expect(p, TOK_SEMI, "E0201")) {
            p->allow_struct_lit = saved;
            return NULL;
        }
        AstExpr *len_expr = parse_expr(p, 0);
        p->allow_struct_lit = saved;
        if (len_expr == NULL) {
            return NULL;
        }
        if (!expect(p, TOK_RBRACKET, "E0201")) {
            return NULL;
        }
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_ARRAY_REPEAT;
        e->span = span_merge(tok.span, p->prev.span);
        e->as.array_repeat.elem = elem;
        e->as.array_repeat.len_expr = len_expr;
        return e;
    }
    case TOK_MINUS:
    case TOK_BANG:
    case TOK_STAR:
    case TOK_AMP: {
        advance(p);
        AstUnaryOp uop = AST_UN_NEG;
        if (tok.kind == TOK_MINUS) {
            uop = AST_UN_NEG;
        } else if (tok.kind == TOK_BANG) {
            uop = AST_UN_NOT;
        } else if (tok.kind == TOK_STAR) {
            uop = AST_UN_DEREF;
        } else {
            uop = match(p, TOK_KW_MUT) ? AST_UN_REF_MUT : AST_UN_REF;
        }
        AstExpr *operand = parse_expr(p, 70);
        if (operand == NULL) {
            return NULL;
        }
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_UNARY;
        e->span = span_merge(tok.span, operand->span);
        e->as.unary.op = uop;
        e->as.unary.operand = operand;
        return e;
    }
    default:
        if (tok.kind != TOK_ERROR) {
            diag_error(p->diags, "E0201", tok.span,
                       "expected expression, found %s",
                       token_kind_name(tok.kind));
        } else {
            advance(p);
        }
        return NULL;
    }
}

static AstExpr *parse_call_postfix(Parser *p, AstExpr *callee) {
    advance(p); /* consume '(' */

    AstExpr **args = NULL;
    size_t count = 0;
    size_t cap = 0;

    if (!check(p, TOK_RPAREN)) {
        for (;;) {
            bool saved = p->allow_struct_lit;
            p->allow_struct_lit = true;
            AstExpr *arg = parse_expr(p, 0);
            p->allow_struct_lit = saved;
            if (arg == NULL) {
                return NULL;
            }
            if (count == cap) {
                size_t new_cap = cap == 0 ? 4 : cap * 2;
                AstExpr **next = ARENA_NEW_ARRAY(p->arena, AstExpr *, new_cap);
                if (next == NULL) {
                    return NULL;
                }
                if (count > 0) {
                    memcpy(next, args, count * sizeof(AstExpr *));
                }
                args = next;
                cap = new_cap;
            }
            args[count++] = arg;

            if (!match(p, TOK_COMMA)) {
                break;
            }
            if (check(p, TOK_RPAREN)) {
                break; /* allow trailing comma */
            }
        }
    }

    if (!expect(p, TOK_RPAREN, "E0201")) {
        return NULL;
    }

    AstExpr *call = ARENA_NEW(p->arena, AstExpr);
    if (call == NULL) {
        return NULL;
    }
    call->kind = AST_EXPR_CALL;
    call->span = span_merge(callee->span, p->prev.span);
    call->as.call.callee = callee;
    call->as.call.args = args;
    call->as.call.arg_count = count;
    return call;
}

static AstExpr *parse_expr(Parser *p, int min_bp) {
    AstExpr *lhs = parse_prefix_expr(p);
    if (lhs == NULL) {
        return NULL;
    }

    for (;;) {
        /* Postfix call and field access have binding power 80. */
        if (check(p, TOK_LPAREN) && 80 >= min_bp) {
            lhs = parse_call_postfix(p, lhs);
            if (lhs == NULL) {
                return NULL;
            }
            continue;
        }
        if (check(p, TOK_DOT) && 80 >= min_bp) {
            advance(p);
            if (!expect(p, TOK_IDENT, "E0201")) {
                return NULL;
            }
            AstExpr *field = ARENA_NEW(p->arena, AstExpr);
            if (field == NULL) {
                return NULL;
            }
            field->kind = AST_EXPR_FIELD;
            field->span = span_merge(lhs->span, p->prev.span);
            field->as.field.base = lhs;
            field->as.field.field = p->prev.sym;
            field->as.field.field_span = p->prev.span;
            lhs = field;
            continue;
        }
        if (check(p, TOK_LBRACKET) && 80 >= min_bp) {
            advance(p);
            bool saved = p->allow_struct_lit;
            p->allow_struct_lit = true;
            AstExpr *idx = parse_expr(p, 0);
            p->allow_struct_lit = saved;
            if (idx == NULL) {
                return NULL;
            }
            if (!expect(p, TOK_RBRACKET, "E0201")) {
                return NULL;
            }
            AstExpr *ie = ARENA_NEW(p->arena, AstExpr);
            if (ie == NULL) {
                return NULL;
            }
            ie->kind = AST_EXPR_INDEX;
            ie->span = span_merge(lhs->span, p->prev.span);
            ie->as.index.base = lhs;
            ie->as.index.index = idx;
            lhs = ie;
            continue;
        }
        if (check(p, TOK_QUESTION) && 80 >= min_bp) {
            advance(p);
            AstExpr *try_e = ARENA_NEW(p->arena, AstExpr);
            if (try_e == NULL) {
                return NULL;
            }
            try_e->kind = AST_EXPR_TRY;
            try_e->span = span_merge(lhs->span, p->prev.span);
            try_e->as.try_expr.operand = lhs;
            lhs = try_e;
            continue;
        }

        int lbp = 0;
        int rbp = 0;
        AstBinOp op = AST_BIN_ADD;
        if (!infix_binding_power(p->cur.kind, &lbp, &rbp, &op)) {
            break;
        }
        if (lbp < min_bp) {
            break;
        }

        advance(p); /* consume operator */
        AstExpr *rhs = parse_expr(p, rbp);
        if (rhs == NULL) {
            return NULL;
        }

        AstExpr *bin = ARENA_NEW(p->arena, AstExpr);
        if (bin == NULL) {
            return NULL;
        }
        bin->kind = AST_EXPR_BINARY;
        bin->span = span_merge(lhs->span, rhs->span);
        bin->as.binary.op = op;
        bin->as.binary.lhs = lhs;
        bin->as.binary.rhs = rhs;
        lhs = bin;
    }

    return lhs;
}

static AstStmt *parse_binding_stmt(Parser *p, AstStmtKind kind) {
    Span start = p->cur.span;
    advance(p); /* consume 'let' or 'var' */

    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId name = p->prev.sym;
    Span name_span = p->prev.span;

    AstType *type = NULL;
    if (match(p, TOK_COLON)) {
        type = parse_type(p);
        if (type == NULL) {
            return NULL;
        }
    }

    AstExpr *init = NULL;
    if (kind == AST_STMT_VAR && type != NULL && match(p, TOK_SEMI)) {
        AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
        if (stmt == NULL) {
            return NULL;
        }
        stmt->kind = kind;
        stmt->span = span_merge(start, p->prev.span);
        stmt->as.binding.name = name;
        stmt->as.binding.name_span = name_span;
        stmt->as.binding.type = type;
        stmt->as.binding.init = NULL;
        return stmt;
    }

    if (!expect(p, TOK_EQ, "E0201")) {
        return NULL;
    }

    init = parse_expr(p, 0);
    if (init == NULL) {
        return NULL;
    }

    if (!expect(p, TOK_SEMI, "E0201")) {
        return NULL;
    }

    AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
    if (stmt == NULL) {
        return NULL;
    }
    stmt->kind = kind;
    stmt->span = span_merge(start, p->prev.span);
    stmt->as.binding.name = name;
    stmt->as.binding.name_span = name_span;
    stmt->as.binding.type = type;
    stmt->as.binding.init = init;
    return stmt;
}

static AstStmt *parse_if_stmt(Parser *p) {
    Span start = p->cur.span;
    advance(p); /* consume 'if' */

    if (match(p, TOK_KW_LET)) {
        AstPattern *pat = parse_pattern(p);
        if (pat == NULL || !expect(p, TOK_EQ, "E0201")) {
            return NULL;
        }
        bool saved = p->allow_struct_lit;
        p->allow_struct_lit = false;
        AstExpr *expr = parse_expr(p, 0);
        p->allow_struct_lit = saved;
        if (expr == NULL) {
            return NULL;
        }
        AstBlock *then_block = parse_block(p);
        if (then_block == NULL) {
            return NULL;
        }

        AstStmt *else_if = NULL;
        AstBlock *else_block = NULL;
        Span end_span = then_block->span;

        if (match(p, TOK_KW_ELSE)) {
            if (check(p, TOK_KW_IF)) {
                else_if = parse_if_stmt(p);
                if (else_if == NULL) {
                    return NULL;
                }
                end_span = else_if->span;
            } else {
                else_block = parse_block(p);
                if (else_block == NULL) {
                    return NULL;
                }
                end_span = else_block->span;
            }
        }

        AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
        if (stmt == NULL) {
            return NULL;
        }
        stmt->kind = AST_STMT_IF_LET;
        stmt->span = span_merge(start, end_span);
        stmt->as.if_let_stmt.pat = pat;
        stmt->as.if_let_stmt.expr = expr;
        stmt->as.if_let_stmt.then_block = then_block;
        stmt->as.if_let_stmt.else_if = else_if;
        stmt->as.if_let_stmt.else_block = else_block;
        return stmt;
    }

    bool saved = p->allow_struct_lit;
    p->allow_struct_lit = false;
    AstExpr *cond = parse_expr(p, 0);
    p->allow_struct_lit = saved;
    if (cond == NULL) {
        return NULL;
    }
    AstBlock *then_block = parse_block(p);
    if (then_block == NULL) {
        return NULL;
    }

    AstStmt *else_if = NULL;
    AstBlock *else_block = NULL;
    Span end_span = then_block->span;

    if (match(p, TOK_KW_ELSE)) {
        if (check(p, TOK_KW_IF)) {
            else_if = parse_if_stmt(p);
            if (else_if == NULL) {
                return NULL;
            }
            end_span = else_if->span;
        } else if (check(p, TOK_KW_COMPTIME)) {
            Span ct_span = p->cur.span;
            advance(p);
            if (!check(p, TOK_KW_IF)) {
                diag_error(p->diags, "E0201", p->cur.span,
                           "expected 'if' after 'else comptime', found %s",
                           token_kind_name(p->cur.kind));
                return NULL;
            }
            else_if = parse_if_stmt(p);
            if (else_if == NULL) {
                return NULL;
            }
            else_if->as.if_stmt.is_comptime = true;
            else_if->span = span_merge(ct_span, else_if->span);
            end_span = else_if->span;
        } else {
            else_block = parse_block(p);
            if (else_block == NULL) {
                return NULL;
            }
            end_span = else_block->span;
        }
    }

    AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
    if (stmt == NULL) {
        return NULL;
    }
    stmt->kind = AST_STMT_IF;
    stmt->span = span_merge(start, end_span);
    stmt->as.if_stmt.cond = cond;
    stmt->as.if_stmt.then_block = then_block;
    stmt->as.if_stmt.else_if = else_if;
    stmt->as.if_stmt.else_block = else_block;
    return stmt;
}

static AstStmt *parse_while_stmt(Parser *p) {
    Span start = p->cur.span;
    advance(p); /* consume 'while' */

    bool saved = p->allow_struct_lit;
    p->allow_struct_lit = false;
    AstExpr *cond = parse_expr(p, 0);
    p->allow_struct_lit = saved;
    if (cond == NULL) {
        return NULL;
    }
    AstBlock *body = parse_block(p);
    if (body == NULL) {
        return NULL;
    }

    AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
    if (stmt == NULL) {
        return NULL;
    }
    stmt->kind = AST_STMT_WHILE;
    stmt->span = span_merge(start, body->span);
    stmt->as.while_stmt.cond = cond;
    stmt->as.while_stmt.body = body;
    return stmt;
}

static AstStmt *parse_return_stmt(Parser *p) {
    Span start = p->cur.span;
    advance(p); /* consume 'return' */

    AstExpr *val = NULL;
    if (!check(p, TOK_SEMI)) {
        val = parse_expr(p, 0);
        if (val == NULL) {
            return NULL;
        }
    }

    if (!expect(p, TOK_SEMI, "E0201")) {
        return NULL;
    }

    AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
    if (stmt == NULL) {
        return NULL;
    }
    stmt->kind = AST_STMT_RETURN;
    stmt->span = span_merge(start, p->prev.span);
    stmt->as.ret_stmt.value = val;
    return stmt;
}

static AstStmt *parse_comptime_stmt(Parser *p) {
    Span start = p->cur.span;
    advance(p); /* consume 'comptime' */

    if (check(p, TOK_KW_IF)) {
        AstStmt *stmt = parse_if_stmt(p);
        if (stmt == NULL) {
            return NULL;
        }
        if (stmt->kind == AST_STMT_IF) {
            stmt->as.if_stmt.is_comptime = true;
            stmt->span = span_merge(start, stmt->span);
        }
        return stmt;
    }

    if (check(p, TOK_LBRACE)) {
        AstBlock *blk = parse_block(p);
        if (blk == NULL) {
            return NULL;
        }
        AstExpr *expr = ARENA_NEW(p->arena, AstExpr);
        AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
        if (expr == NULL || stmt == NULL) {
            return NULL;
        }
        expr->kind = AST_EXPR_COMPTIME_BLOCK;
        expr->span = span_merge(start, blk->span);
        expr->as.comptime_block = blk;
        stmt->kind = AST_STMT_EXPR;
        stmt->span = expr->span;
        stmt->as.expr_stmt.expr = expr;
        return stmt;
    }

    if (check(p, TOK_IDENT)) {
        const char *kw = interner_cstr(p->interner, p->cur.sym);
        if (kw != NULL && strcmp(kw, "assert") == 0) {
            advance(p); /* consume 'assert' */
            if (!expect(p, TOK_LPAREN, "E0201")) {
                return NULL;
            }
            AstExpr *cond = parse_expr(p, 0);
            if (cond == NULL) {
                return NULL;
            }
            AstExpr *msg = NULL;
            if (match(p, TOK_COMMA)) {
                msg = parse_expr(p, 0);
                if (msg == NULL) {
                    return NULL;
                }
            }
            if (!expect(p, TOK_RPAREN, "E0201") ||
                !expect(p, TOK_SEMI, "E0201")) {
                return NULL;
            }
            AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
            if (stmt == NULL) {
                return NULL;
            }
            stmt->kind = AST_STMT_COMPTIME_ASSERT;
            stmt->span = span_merge(start, p->prev.span);
            stmt->as.comptime_assert.cond = cond;
            stmt->as.comptime_assert.msg = msg;
            return stmt;
        }
    }

    if (p->cur.kind != TOK_ERROR) {
        diag_error(p->diags, "E0201", p->cur.span,
                   "expected 'if', 'assert', or '{' after 'comptime', found %s",
                   token_kind_name(p->cur.kind));
    }
    return NULL;
}

static AstStmt *parse_stmt(Parser *p) {
    switch (p->cur.kind) {
    case TOK_KW_LET:
        return parse_binding_stmt(p, AST_STMT_LET);
    case TOK_KW_VAR:
        return parse_binding_stmt(p, AST_STMT_VAR);
    case TOK_KW_IF:
        return parse_if_stmt(p);
    case TOK_KW_COMPTIME:
        return parse_comptime_stmt(p);
    case TOK_KW_WHILE:
        return parse_while_stmt(p);
    case TOK_KW_RETURN:
        return parse_return_stmt(p);
    case TOK_LBRACE: {
        AstBlock *blk = parse_block(p);
        if (blk == NULL) {
            return NULL;
        }
        AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
        if (stmt == NULL) {
            return NULL;
        }
        stmt->kind = AST_STMT_BLOCK;
        stmt->span = blk->span;
        stmt->as.block = blk;
        return stmt;
    }
    default:
        break;
    }
    return NULL;
}

static AstBlock *parse_block(Parser *p) {
    Span start = p->cur.span;
    if (!expect(p, TOK_LBRACE, "E0201")) {
        return NULL;
    }

    AstStmt **stmts = NULL;
    size_t count = 0;
    size_t cap = 0;
    AstExpr *tail_expr = NULL;

    while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
        AstStmt *stmt = NULL;

        if (check(p, TOK_KW_LET) || check(p, TOK_KW_VAR) ||
            check(p, TOK_KW_IF) || check(p, TOK_KW_COMPTIME) ||
            check(p, TOK_KW_WHILE) || check(p, TOK_KW_RETURN) ||
            check(p, TOK_LBRACE)) {
            stmt = parse_stmt(p);
            if (stmt == NULL) {
                sync_stmt(p);
                continue;
            }
        } else {
            AstExpr *expr = parse_expr(p, 0);
            if (expr == NULL) {
                sync_stmt(p);
                continue;
            }

            if (match(p, TOK_EQ)) {
                AstExpr *rhs = parse_expr(p, 0);
                if (rhs == NULL || !expect(p, TOK_SEMI, "E0201")) {
                    sync_stmt(p);
                    continue;
                }
                stmt = ARENA_NEW(p->arena, AstStmt);
                if (stmt == NULL) {
                    return NULL;
                }
                stmt->kind = AST_STMT_ASSIGN;
                stmt->span = span_merge(expr->span, p->prev.span);
                stmt->as.assign.target = expr;
                stmt->as.assign.value = rhs;
            } else if (match(p, TOK_SEMI)) {
                stmt = ARENA_NEW(p->arena, AstStmt);
                if (stmt == NULL) {
                    return NULL;
                }
                stmt->kind = AST_STMT_EXPR;
                stmt->span = span_merge(expr->span, p->prev.span);
                stmt->as.expr_stmt.expr = expr;
            } else if (check(p, TOK_RBRACE)) {
                tail_expr = expr;
                break;
            } else if (expr->kind == AST_EXPR_MATCH) {
                stmt = ARENA_NEW(p->arena, AstStmt);
                if (stmt == NULL) {
                    return NULL;
                }
                stmt->kind = AST_STMT_EXPR;
                stmt->span = expr->span;
                stmt->as.expr_stmt.expr = expr;
            } else {
                if (p->cur.kind != TOK_ERROR) {
                    diag_error(p->diags, "E0201", p->cur.span,
                               "expected ';' or '}', found %s",
                               token_kind_name(p->cur.kind));
                }
                sync_stmt(p);
                continue;
            }
        }

        if (count == cap) {
            size_t new_cap = cap == 0 ? 8 : cap * 2;
            AstStmt **next = ARENA_NEW_ARRAY(p->arena, AstStmt *, new_cap);
            if (next == NULL) {
                return NULL;
            }
            if (count > 0) {
                memcpy(next, stmts, count * sizeof(AstStmt *));
            }
            stmts = next;
            cap = new_cap;
        }
        stmts[count++] = stmt;
    }

    if (!expect(p, TOK_RBRACE, "E0201")) {
        return NULL;
    }

    AstBlock *block = ARENA_NEW(p->arena, AstBlock);
    if (block == NULL) {
        return NULL;
    }
    block->span = span_merge(start, p->prev.span);
    block->stmts = stmts;
    block->stmt_count = count;
    block->tail_expr = tail_expr;
    return block;
}

static bool parse_lifetime_params(Parser *p, SymId **out_syms,
                                  Span **out_spans, size_t *out_count) {
    *out_syms = NULL;
    *out_spans = NULL;
    *out_count = 0;

    if (!match(p, TOK_LT)) {
        return true;
    }

    SymId *syms = NULL;
    Span *spans = NULL;
    size_t count = 0;
    size_t cap = 0;

    if (!check(p, TOK_GT)) {
        for (;;) {
            if (!expect(p, TOK_LIFETIME, "E0201")) {
                return false;
            }
            if (count == cap) {
                size_t new_cap = cap == 0 ? 4 : cap * 2;
                SymId *ns = ARENA_NEW_ARRAY(p->arena, SymId, new_cap);
                Span *nsp = ARENA_NEW_ARRAY(p->arena, Span, new_cap);
                if (ns == NULL || nsp == NULL) {
                    return false;
                }
                if (count > 0) {
                    memcpy(ns, syms, count * sizeof(SymId));
                    memcpy(nsp, spans, count * sizeof(Span));
                }
                syms = ns;
                spans = nsp;
                cap = new_cap;
            }
            syms[count] = p->prev.sym;
            spans[count] = p->prev.span;
            count++;

            if (!match(p, TOK_COMMA)) {
                break;
            }
            if (check(p, TOK_GT)) {
                break;
            }
        }
    }

    if (!expect(p, TOK_GT, "E0201")) {
        return false;
    }

    *out_syms = syms;
    *out_spans = spans;
    *out_count = count;
    return true;
}

static bool parse_param_list(Parser *p, AstParam **out_params,
                             size_t *out_count) {
    *out_params = NULL;
    *out_count = 0;

    if (!expect(p, TOK_LPAREN, "E0201")) {
        return false;
    }

    AstParam *params = NULL;
    size_t count = 0;
    size_t cap = 0;

    if (!check(p, TOK_RPAREN)) {
        for (;;) {
            bool is_comptime = false;
            Span param_start = p->cur.span;
            if (match(p, TOK_KW_COMPTIME)) {
                is_comptime = true;
            }
            SymId pname = SYM_INVALID;
            Span pname_span = p->cur.span;
            AstType *ptype = NULL;
            Span full_span = param_start;

            /* Support `&self`, `&mut self`, `&'a self`, `&'a mut self` shorthand */
            if (!is_comptime && check(p, TOK_AMP)) {
                Span amp_span = p->cur.span;
                advance(p);
                SymId lt = SYM_INVALID;
                Span lt_span = span_make(FILE_ID_INVALID, 0, 0);
                if (match(p, TOK_LIFETIME)) {
                    lt = p->prev.sym;
                    lt_span = p->prev.span;
                }
                bool is_mut = match(p, TOK_KW_MUT);
                if (!expect(p, TOK_IDENT, "E0201")) {
                    return false;
                }
                pname = p->prev.sym;
                pname_span = p->prev.span;
                full_span = span_merge(amp_span, pname_span);

                AstType *self_ty = ARENA_NEW(p->arena, AstType);
                AstType *ref_ty = ARENA_NEW(p->arena, AstType);
                if (self_ty == NULL || ref_ty == NULL) {
                    return false;
                }
                self_ty->kind = AST_TYPE_NAMED;
                self_ty->span = pname_span;
                self_ty->as.named.name =
                    interner_intern_cstr(p->interner, "Self");
                ref_ty->kind = AST_TYPE_REF;
                ref_ty->span = full_span;
                ref_ty->as.ref.is_mut = is_mut;
                ref_ty->as.ref.lifetime = lt;
                ref_ty->as.ref.lifetime_span = lt_span;
                ref_ty->as.ref.inner = self_ty;
                ptype = ref_ty;
            } else {
                if (!expect(p, TOK_IDENT, "E0201")) {
                    return false;
                }
                pname = p->prev.sym;
                pname_span = p->prev.span;

                if (!expect(p, TOK_COLON, "E0201")) {
                    return false;
                }
                ptype = parse_type(p);
                if (ptype == NULL) {
                    return false;
                }
                full_span = span_merge(pname_span, ptype->span);
            }

            if (count == cap) {
                size_t new_cap = cap == 0 ? 4 : cap * 2;
                AstParam *next = ARENA_NEW_ARRAY(p->arena, AstParam, new_cap);
                if (next == NULL) {
                    return false;
                }
                if (count > 0) {
                    memcpy(next, params, count * sizeof(AstParam));
                }
                params = next;
                cap = new_cap;
            }
            params[count].is_comptime = is_comptime;
            params[count].name = pname;
            params[count].name_span = pname_span;
            params[count].type = ptype;
            params[count].span = is_comptime ? span_merge(param_start, full_span)
                                             : full_span;
            count++;

            if (!match(p, TOK_COMMA)) {
                break;
            }
            if (check(p, TOK_RPAREN)) {
                break;
            }
        }
    }

    if (!expect(p, TOK_RPAREN, "E0201")) {
        return false;
    }

    *out_params = params;
    *out_count = count;
    return true;
}

static AstItem *parse_fn_item_ex(Parser *p, bool is_extern, bool is_abstract,
                                 SymId abi, Span start_span) {
    if (!expect(p, TOK_KW_FN, "E0201")) {
        return NULL;
    }
    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId name = p->prev.sym;
    Span name_span = p->prev.span;

    SymId *lt_params = NULL;
    Span *lt_param_spans = NULL;
    size_t lt_param_count = 0;
    if (!parse_lifetime_params(p, &lt_params, &lt_param_spans,
                               &lt_param_count)) {
        return NULL;
    }

    AstParam *params = NULL;
    size_t param_count = 0;
    if (!parse_param_list(p, &params, &param_count)) {
        return NULL;
    }

    AstType *ret_type = NULL;
    if (match(p, TOK_ARROW)) {
        ret_type = parse_type(p);
        if (ret_type == NULL) {
            return NULL;
        }
    } else {
        ret_type = make_unit_type(p, p->prev.span);
        if (ret_type == NULL) {
            return NULL;
        }
    }

    AstBlock *body = NULL;
    Span end_span = ret_type->span;
    if (is_extern || is_abstract) {
        if (!expect(p, TOK_SEMI, "E0201")) {
            return NULL;
        }
        end_span = p->prev.span;
    } else {
        body = parse_block(p);
        if (body == NULL) {
            return NULL;
        }
        end_span = body->span;
    }

    AstItem *item = ARENA_NEW(p->arena, AstItem);
    if (item == NULL) {
        return NULL;
    }
    item->kind = is_extern ? AST_ITEM_EXTERN_FN : AST_ITEM_FN;
    item->span = span_merge(start_span, end_span);
    item->name = name;
    item->name_span = name_span;
    item->abi = abi;
    item->lifetime_params = lt_params;
    item->lifetime_param_spans = lt_param_spans;
    item->lifetime_param_count = lt_param_count;
    item->params = params;
    item->param_count = param_count;
    item->ret_type = ret_type;
    item->body = body;
    return item;
}

static AstItem *parse_fn_item(Parser *p, bool is_extern, SymId abi,
                              Span start_span) {
    return parse_fn_item_ex(p, is_extern, false, abi, start_span);
}

static AstItem *parse_struct_item(Parser *p, bool is_extern, SymId abi,
                                  Span start_span) {
    if (!expect(p, TOK_KW_STRUCT, "E0201")) {
        return NULL;
    }
    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId name = p->prev.sym;
    Span name_span = p->prev.span;

    SymId *lt_params = NULL;
    Span *lt_param_spans = NULL;
    size_t lt_param_count = 0;
    if (!parse_lifetime_params(p, &lt_params, &lt_param_spans,
                               &lt_param_count)) {
        return NULL;
    }

    if (!expect(p, TOK_LBRACE, "E0201")) {
        return NULL;
    }

    AstFieldDef *fields = NULL;
    size_t count = 0;
    size_t cap = 0;

    if (!check(p, TOK_RBRACE)) {
        for (;;) {
            if (!expect(p, TOK_IDENT, "E0201")) {
                return NULL;
            }
            SymId fname = p->prev.sym;
            Span fname_span = p->prev.span;
            if (!expect(p, TOK_COLON, "E0201")) {
                return NULL;
            }
            AstType *ftype = parse_type(p);
            if (ftype == NULL) {
                return NULL;
            }
            if (count == cap) {
                size_t new_cap = cap == 0 ? 4 : cap * 2;
                AstFieldDef *next =
                    ARENA_NEW_ARRAY(p->arena, AstFieldDef, new_cap);
                if (next == NULL) {
                    return NULL;
                }
                if (count > 0) {
                    memcpy(next, fields, count * sizeof(AstFieldDef));
                }
                fields = next;
                cap = new_cap;
            }
            fields[count].name = fname;
            fields[count].name_span = fname_span;
            fields[count].type = ftype;
            fields[count].span = span_merge(fname_span, ftype->span);
            count++;

            if (!match(p, TOK_COMMA)) {
                break;
            }
            if (check(p, TOK_RBRACE)) {
                break;
            }
        }
    }

    if (!expect(p, TOK_RBRACE, "E0201")) {
        return NULL;
    }

    AstItem *item = ARENA_NEW(p->arena, AstItem);
    if (item == NULL) {
        return NULL;
    }
    item->kind = is_extern ? AST_ITEM_EXTERN_STRUCT : AST_ITEM_STRUCT;
    item->span = span_merge(start_span, p->prev.span);
    item->name = name;
    item->name_span = name_span;
    item->abi = abi;
    item->lifetime_params = lt_params;
    item->lifetime_param_spans = lt_param_spans;
    item->lifetime_param_count = lt_param_count;
    item->fields = fields;
    item->field_count = count;
    return item;
}

static AstItem *parse_enum_item(Parser *p) {
    Span start_span = p->cur.span;
    advance(p); /* consume 'enum' */

    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId name = p->prev.sym;
    Span name_span = p->prev.span;

    if (!expect(p, TOK_LBRACE, "E0201")) {
        return NULL;
    }

    AstVariantDef *variants = NULL;
    size_t count = 0;
    size_t cap = 0;

    if (!check(p, TOK_RBRACE)) {
        for (;;) {
            if (!expect(p, TOK_IDENT, "E0201")) {
                return NULL;
            }
            SymId vname = p->prev.sym;
            Span vname_span = p->prev.span;
            Span end_span = vname_span;

            AstType **payloads = NULL;
            size_t pcount = 0;
            size_t pcap = 0;

            if (match(p, TOK_LPAREN)) {
                if (!check(p, TOK_RPAREN)) {
                    for (;;) {
                        AstType *pty = parse_type(p);
                        if (pty == NULL) {
                            return NULL;
                        }
                        if (pcount == pcap) {
                            size_t new_cap = pcap == 0 ? 4 : pcap * 2;
                            AstType **next =
                                ARENA_NEW_ARRAY(p->arena, AstType *, new_cap);
                            if (next == NULL) {
                                return NULL;
                            }
                            if (pcount > 0) {
                                memcpy(next, payloads,
                                       pcount * sizeof(AstType *));
                            }
                            payloads = next;
                            pcap = new_cap;
                        }
                        payloads[pcount++] = pty;

                        if (!match(p, TOK_COMMA)) {
                            break;
                        }
                        if (check(p, TOK_RPAREN)) {
                            break;
                        }
                    }
                }
                if (!expect(p, TOK_RPAREN, "E0201")) {
                    return NULL;
                }
                end_span = p->prev.span;
            }

            if (count == cap) {
                size_t new_cap = cap == 0 ? 4 : cap * 2;
                AstVariantDef *next =
                    ARENA_NEW_ARRAY(p->arena, AstVariantDef, new_cap);
                if (next == NULL) {
                    return NULL;
                }
                if (count > 0) {
                    memcpy(next, variants, count * sizeof(AstVariantDef));
                }
                variants = next;
                cap = new_cap;
            }
            variants[count].name = vname;
            variants[count].name_span = vname_span;
            variants[count].payload_types = payloads;
            variants[count].payload_count = pcount;
            variants[count].span = span_merge(vname_span, end_span);
            count++;

            if (!match(p, TOK_COMMA)) {
                break;
            }
            if (check(p, TOK_RBRACE)) {
                break;
            }
        }
    }

    if (!expect(p, TOK_RBRACE, "E0201")) {
        return NULL;
    }

    AstItem *item = ARENA_NEW(p->arena, AstItem);
    if (item == NULL) {
        return NULL;
    }
    item->kind = AST_ITEM_ENUM;
    item->span = span_merge(start_span, p->prev.span);
    item->name = name;
    item->name_span = name_span;
    item->variants = variants;
    item->variant_count = count;
    return item;
}

static AstItem *parse_trait_item(Parser *p) {
    Span start_span = p->cur.span;
    advance(p); /* consume 'trait' */

    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId name = p->prev.sym;
    Span name_span = p->prev.span;

    if (!expect(p, TOK_LBRACE, "E0201")) {
        return NULL;
    }

    AstItem **methods = NULL;
    size_t count = 0;
    size_t cap = 0;

    while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
        if (!check(p, TOK_KW_FN)) {
            if (p->cur.kind != TOK_ERROR) {
                diag_error(p->diags, "E0201", p->cur.span,
                           "expected 'fn' inside trait declaration, found %s",
                           token_kind_name(p->cur.kind));
            }
            advance(p);
            continue;
        }
        AstItem *m = parse_fn_item_ex(p, false, true, SYM_INVALID, p->cur.span);
        if (m == NULL) {
            while (!check(p, TOK_RBRACE) && !check(p, TOK_KW_FN) &&
                   !check(p, TOK_EOF)) {
                advance(p);
            }
            continue;
        }
        if (count == cap) {
            size_t new_cap = cap == 0 ? 4 : cap * 2;
            AstItem **next = ARENA_NEW_ARRAY(p->arena, AstItem *, new_cap);
            if (next == NULL) {
                return NULL;
            }
            if (count > 0) {
                memcpy(next, methods, count * sizeof(AstItem *));
            }
            methods = next;
            cap = new_cap;
        }
        methods[count++] = m;
    }

    if (!expect(p, TOK_RBRACE, "E0201")) {
        return NULL;
    }

    AstItem *item = ARENA_NEW(p->arena, AstItem);
    if (item == NULL) {
        return NULL;
    }
    item->kind = AST_ITEM_TRAIT;
    item->span = span_merge(start_span, p->prev.span);
    item->name = name;
    item->name_span = name_span;
    item->trait_name = SYM_INVALID;
    item->methods = methods;
    item->method_count = count;
    return item;
}

static AstItem *parse_impl_item(Parser *p) {
    Span start_span = p->cur.span;
    advance(p); /* consume 'impl' */

    SymId *lt_params = NULL;
    Span *lt_param_spans = NULL;
    size_t lt_param_count = 0;
    if (!parse_lifetime_params(p, &lt_params, &lt_param_spans,
                               &lt_param_count)) {
        return NULL;
    }

    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId first_name = p->prev.sym;
    Span first_span = p->prev.span;

    SymId trait_name = SYM_INVALID;
    Span trait_span = span_make(FILE_ID_INVALID, 0, 0);
    SymId target = first_name;
    Span target_span = first_span;

    if (match(p, TOK_KW_FOR)) {
        trait_name = first_name;
        trait_span = first_span;
        if (!expect(p, TOK_IDENT, "E0201")) {
            return NULL;
        }
        target = p->prev.sym;
        target_span = p->prev.span;
    }

    SymId *target_lts = NULL;
    Span *target_lt_spans = NULL;
    size_t target_lt_count = 0;
    if (!parse_lifetime_params(p, &target_lts, &target_lt_spans,
                               &target_lt_count)) {
        return NULL;
    }

    if (!expect(p, TOK_LBRACE, "E0201")) {
        return NULL;
    }

    AstItem **methods = NULL;
    size_t count = 0;
    size_t cap = 0;

    while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
        if (!check(p, TOK_KW_FN)) {
            if (p->cur.kind != TOK_ERROR) {
                diag_error(p->diags, "E0201", p->cur.span,
                           "expected 'fn' inside impl block, found %s",
                           token_kind_name(p->cur.kind));
            }
            advance(p);
            continue;
        }
        AstItem *m = parse_fn_item(p, false, SYM_INVALID, p->cur.span);
        if (m == NULL) {
            while (!check(p, TOK_RBRACE) && !check(p, TOK_KW_FN) &&
                   !check(p, TOK_EOF)) {
                advance(p);
            }
            continue;
        }
        if (count == cap) {
            size_t new_cap = cap == 0 ? 4 : cap * 2;
            AstItem **next = ARENA_NEW_ARRAY(p->arena, AstItem *, new_cap);
            if (next == NULL) {
                return NULL;
            }
            if (count > 0) {
                memcpy(next, methods, count * sizeof(AstItem *));
            }
            methods = next;
            cap = new_cap;
        }
        methods[count++] = m;
    }

    if (!expect(p, TOK_RBRACE, "E0201")) {
        return NULL;
    }

    AstItem *item = ARENA_NEW(p->arena, AstItem);
    if (item == NULL) {
        return NULL;
    }
    item->kind = AST_ITEM_IMPL;
    item->span = span_merge(start_span, p->prev.span);
    item->name = target;
    item->name_span = target_span;
    item->trait_name = trait_name;
    item->trait_name_span = trait_span;
    item->lifetime_params = lt_params;
    item->lifetime_param_spans = lt_param_spans;
    item->lifetime_param_count = lt_param_count;
    item->target_lifetime_args = target_lts;
    item->target_lifetime_arg_spans = target_lt_spans;
    item->target_lifetime_arg_count = target_lt_count;
    item->methods = methods;
    item->method_count = count;
    return item;
}

static AstItem *parse_item(Parser *p) {
    if (check(p, TOK_KW_FN)) {
        return parse_fn_item(p, false, SYM_INVALID, p->cur.span);
    }
    if (check(p, TOK_KW_STRUCT)) {
        return parse_struct_item(p, false, SYM_INVALID, p->cur.span);
    }
    if (check(p, TOK_KW_ENUM)) {
        return parse_enum_item(p);
    }
    if (check(p, TOK_KW_TRAIT)) {
        return parse_trait_item(p);
    }
    if (check(p, TOK_KW_IMPL)) {
        return parse_impl_item(p);
    }
    if (check(p, TOK_KW_EXTERN)) {
        Span start = p->cur.span;
        advance(p);
        if (!expect(p, TOK_STR_LIT, "E0203")) {
            return NULL;
        }
        Token abi_tok = p->prev;
        const char *abi_str = interner_cstr(p->interner, abi_tok.sym);
        if (abi_str == NULL || strcmp(abi_str, "C") != 0) {
            diag_error(p->diags, "E0203", abi_tok.span,
                       "unsupported extern ABI \"%s\" (only \"C\" is supported)",
                       abi_str != NULL ? abi_str : "");
            return NULL;
        }
        if (check(p, TOK_KW_STRUCT)) {
            return parse_struct_item(p, true, abi_tok.sym, start);
        }
        return parse_fn_item(p, true, abi_tok.sym, start);
    }

    if (p->cur.kind != TOK_ERROR) {
        diag_error(p->diags, "E0201", p->cur.span,
                   "expected 'fn', 'struct', 'enum', or 'extern' item, found %s",
                   token_kind_name(p->cur.kind));
    }
    advance(p);
    return NULL;
}

void parser_init(Parser *parser, FileId file_id, const SourceMap *sm,
                 Arena *arena, Interner *interner, DiagBag *diags) {
    if (parser == NULL) {
        return;
    }
    lexer_init(&parser->lexer, file_id, sm, arena, interner, diags);
    parser->arena = arena;
    parser->interner = interner;
    parser->diags = diags;
    parser->file_id = file_id;
    parser->allow_struct_lit = true;
    parser->prev.kind = TOK_EOF;
    parser->prev.span = span_make(file_id, 0, 0);
    parser->prev.sym = SYM_INVALID;
    parser->prev.int_val = 0;
    parser->cur = lexer_next(&parser->lexer);
}

AstModule *parser_parse_module(Parser *parser) {
    if (parser == NULL) {
        return NULL;
    }

    AstModule *mod = ARENA_NEW(parser->arena, AstModule);
    if (mod == NULL) {
        return NULL;
    }
    mod->file_id = parser->file_id;
    mod->items = NULL;
    mod->item_count = 0;

    size_t cap = 0;
    while (!check(parser, TOK_EOF)) {
        AstItem *item = parse_item(parser);
        if (item == NULL) {
            sync_item(parser);
            continue;
        }
        if (mod->item_count == cap) {
            size_t new_cap = cap == 0 ? 8 : cap * 2;
            AstItem **next = ARENA_NEW_ARRAY(parser->arena, AstItem *, new_cap);
            if (next == NULL) {
                return NULL;
            }
            if (mod->item_count > 0) {
                memcpy(next, mod->items, mod->item_count * sizeof(AstItem *));
            }
            mod->items = next;
            cap = new_cap;
        }
        mod->items[mod->item_count++] = item;
    }

    return mod;
}
