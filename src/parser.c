#include "ward/parser.h"

#include <stdbool.h>
#include <string.h>

#define PARSER_MAX_DEPTH 256u

static bool parser_enter(Parser *p, Span sp) {
    if (p->depth_exceeded) {
        return false;
    }
    if (p->depth >= PARSER_MAX_DEPTH) {
        diag_error(p->diags, "E0201", sp, "maximum nesting depth exceeded");
        p->depth_exceeded = true;
        return false;
    }
    p->depth++;
    return true;
}

static void parser_leave(Parser *p) {
    if (p->depth > 0) {
        p->depth--;
    }
}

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
            check(p, TOK_KW_WHILE) || check(p, TOK_KW_FOR) ||
            check(p, TOK_KW_BREAK) || check(p, TOK_KW_CONTINUE) ||
            check(p, TOK_KW_RETURN)) {
            return;
        }
        advance(p);
    }
}

static void sync_item(Parser *p) {
    while (!check(p, TOK_EOF) && !check(p, TOK_KW_FN) &&
           !check(p, TOK_KW_UNSAFE) && !check(p, TOK_KW_EXTERN) &&
           !check(p, TOK_KW_STRUCT) && !check(p, TOK_KW_ENUM) &&
           !check(p, TOK_KW_TRAIT) && !check(p, TOK_KW_IMPL) &&
           !check(p, TOK_KW_CONST) && !check(p, TOK_KW_STATIC) &&
           !check(p, TOK_KW_MOD) && !check(p, TOK_KW_PUB) &&
           !check(p, TOK_KW_USE)) {
        advance(p);
    }
}

static bool check_gt_or_shr(const Parser *p) {
    return p->cur.kind == TOK_GT || p->cur.kind == TOK_SHR;
}

static bool expect_gt_or_shr(Parser *p, const char *code) {
    if (p->cur.kind == TOK_GT) {
        advance(p);
        return true;
    }
    if (p->cur.kind == TOK_SHR) {
        /* Split `>>` into two `>` tokens for nested generic types like
         * `Option<Option<i32>>`. */
        p->prev = p->cur;
        p->prev.kind = TOK_GT;
        p->prev.span.len = 1;
        p->cur.kind = TOK_GT;
        p->cur.span.offset += 1;
        p->cur.span.len = 1;
        return true;
    }
    return expect(p, TOK_GT, code);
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

static AstPattern *parse_atom_pattern(Parser *p) {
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
    if (tok.kind == TOK_CHAR_LIT) {
        advance(p);
        AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
        pat->kind = AST_PAT_CHAR;
        pat->span = tok.span;
        pat->int_val = (int64_t)tok.int_val;
        return pat;
    }
    if (tok.kind == TOK_BYTE_LIT) {
        advance(p);
        AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
        pat->kind = AST_PAT_BYTE;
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
            SymId segs[16];
            Span seg_spans[16];
            size_t seg_count = 0;
            segs[seg_count] = tok.sym;
            seg_spans[seg_count] = tok.span;
            seg_count++;
            segs[seg_count] = p->prev.sym;
            seg_spans[seg_count] = p->prev.span;
            seg_count++;
            while (match(p, TOK_COLON_COLON)) {
                if (!expect(p, TOK_IDENT, "E0201")) {
                    return NULL;
                }
                if (seg_count < 16) {
                    segs[seg_count] = p->prev.sym;
                    seg_spans[seg_count] = p->prev.span;
                    seg_count++;
                }
            }

            SymId ty_sym = segs[seg_count - 2];
            Span ty_span = seg_spans[seg_count - 2];
            SymId member = segs[seg_count - 1];
            Span member_span = seg_spans[seg_count - 1];
            const char *mname = interner_cstr(p->interner, member);

            AstPattern *pat = ARENA_NEW(p->arena, AstPattern);
            pat->type_name = ty_sym;
            pat->type_span = ty_span;
            pat->member = member;
            pat->member_span = member_span;
            if (seg_count > 2) {
                size_t mplen = seg_count - 2;
                pat->mod_path = ARENA_NEW_ARRAY(p->arena, SymId, mplen);
                pat->mod_path_spans = ARENA_NEW_ARRAY(p->arena, Span, mplen);
                memcpy(pat->mod_path, segs, mplen * sizeof(SymId));
                memcpy(pat->mod_path_spans, seg_spans, mplen * sizeof(Span));
                pat->mod_path_len = mplen;
            }

            if (seg_count == 2 && name != NULL && strcmp(name, "Option") == 0 &&
                mname != NULL && strcmp(mname, "None") == 0) {
                pat->kind = AST_PAT_NONE;
                pat->span = span_merge(tok.span, member_span);
                return pat;
            }
            if (seg_count == 2 && name != NULL && strcmp(name, "Option") == 0 &&
                mname != NULL && strcmp(mname, "Some") == 0) {
                pat->kind = AST_PAT_SOME;
                if (!parse_pat_bindings(p, &pat->bindings, &pat->binding_spans,
                                        &pat->binding_count)) {
                    return NULL;
                }
                pat->span = span_merge(tok.span, p->prev.span);
                return pat;
            }
            if (seg_count == 2 && name != NULL && strcmp(name, "Result") == 0 &&
                mname != NULL &&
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

static AstPattern *parse_pattern_inner(Parser *p) {
    AstPattern *first = parse_atom_pattern(p);
    if (first == NULL) {
        return NULL;
    }
    if (!check(p, TOK_PIPE)) {
        return first;
    }

    AstPattern **alts = ARENA_NEW_ARRAY(p->arena, AstPattern *, 4);
    if (alts == NULL) {
        return NULL;
    }
    size_t count = 0;
    size_t cap = 4;
    alts[count++] = first;
    Span end_span = first->span;

    while (match(p, TOK_PIPE)) {
        AstPattern *next = parse_atom_pattern(p);
        if (next == NULL) {
            return NULL;
        }
        if (count == cap) {
            size_t new_cap = cap * 2;
            AstPattern **grown =
                ARENA_NEW_ARRAY(p->arena, AstPattern *, new_cap);
            if (grown == NULL) {
                return NULL;
            }
            memcpy(grown, alts, count * sizeof(AstPattern *));
            alts = grown;
            cap = new_cap;
        }
        alts[count++] = next;
        end_span = next->span;
    }

    AstPattern *or_pat = ARENA_NEW(p->arena, AstPattern);
    if (or_pat == NULL) {
        return NULL;
    }
    or_pat->kind = AST_PAT_OR;
    or_pat->span = span_merge(first->span, end_span);
    or_pat->alts = alts;
    or_pat->alt_count = count;
    return or_pat;
}

static AstPattern *parse_pattern(Parser *p) {
    if (!parser_enter(p, p->cur.span)) {
        return NULL;
    }
    AstPattern *res = parse_pattern_inner(p);
    parser_leave(p);
    return res;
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
static bool parse_lifetime_params(Parser *p, SymId **out_syms,
                                  Span **out_spans, size_t *out_count);

static AstType *parse_type_inner(Parser *p) {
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

    if (check(p, TOK_KW_FN) || check(p, TOK_KW_UNSAFE) ||
        check(p, TOK_KW_EXTERN)) {
        Span start = p->cur.span;
        bool is_unsafe = false;
        bool is_extern_c = false;
        if (match(p, TOK_KW_UNSAFE)) {
            is_unsafe = true;
        }
        if (match(p, TOK_KW_EXTERN)) {
            is_extern_c = true;
            if (!expect(p, TOK_STR_LIT, "E0202")) {
                return NULL;
            }
            const char *abi = interner_cstr(p->interner, p->prev.sym);
            if (abi == NULL || strcmp(abi, "C") != 0) {
                diag_error(p->diags, "E0202", p->prev.span,
                           "only extern \"C\" ABI is supported");
                return NULL;
            }
        }
        if (!expect(p, TOK_KW_FN, "E0202")) {
            return NULL;
        }
        if (!expect(p, TOK_LPAREN, "E0202")) {
            return NULL;
        }
        AstType **params = NULL;
        size_t param_count = 0;
        size_t param_cap = 0;
        if (!check(p, TOK_RPAREN)) {
            for (;;) {
                AstType *pt = parse_type(p);
                if (pt == NULL) {
                    return NULL;
                }
                if (param_count == param_cap) {
                    size_t ncap = param_cap == 0 ? 4 : param_cap * 2;
                    AstType **next = ARENA_NEW_ARRAY(p->arena, AstType *, ncap);
                    if (next == NULL) {
                        return NULL;
                    }
                    if (param_count > 0) {
                        memcpy(next, params, param_count * sizeof(AstType *));
                    }
                    params = next;
                    param_cap = ncap;
                }
                params[param_count++] = pt;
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
        Span end = p->prev.span;
        AstType *ret_ty = NULL;
        if (match(p, TOK_ARROW)) {
            ret_ty = parse_type(p);
            if (ret_ty == NULL) {
                return NULL;
            }
            end = ret_ty->span;
        } else {
            ret_ty = make_unit_type(p, end);
        }
        AstType *ty = ARENA_NEW(p->arena, AstType);
        if (ty == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_FN_PTR;
        ty->span = span_merge(start, end);
        ty->as.fn_ptr.is_unsafe = is_unsafe;
        ty->as.fn_ptr.is_extern_c = is_extern_c;
        ty->as.fn_ptr.param_types = params;
        ty->as.fn_ptr.param_count = param_count;
        ty->as.fn_ptr.ret_type = ret_ty;
        return ty;
    }

    if (check(p, TOK_KW_DYN)) {
        Span start = p->cur.span;
        advance(p);
        if (!expect(p, TOK_IDENT, "E0202")) {
            return NULL;
        }
        SymId segs[16];
        Span seg_spans[16];
        size_t seg_count = 0;
        segs[seg_count] = p->prev.sym;
        seg_spans[seg_count] = p->prev.span;
        seg_count++;
        while (match(p, TOK_COLON_COLON)) {
            if (!expect(p, TOK_IDENT, "E0202")) {
                return NULL;
            }
            if (seg_count < 16) {
                segs[seg_count] = p->prev.sym;
                seg_spans[seg_count] = p->prev.span;
                seg_count++;
            }
        }
        AstType *ty = ARENA_NEW(p->arena, AstType);
        if (ty == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_DYN;
        ty->span = span_merge(start, seg_spans[seg_count - 1]);
        if (seg_count > 1) {
            size_t mplen = seg_count - 1;
            ty->as.dyn.mod_path = ARENA_NEW_ARRAY(p->arena, SymId, mplen);
            ty->as.dyn.mod_path_spans = ARENA_NEW_ARRAY(p->arena, Span, mplen);
            memcpy(ty->as.dyn.mod_path, segs, mplen * sizeof(SymId));
            memcpy(ty->as.dyn.mod_path_spans, seg_spans, mplen * sizeof(Span));
            ty->as.dyn.mod_path_len = mplen;
        }
        ty->as.dyn.trait_name = segs[seg_count - 1];
        ty->as.dyn.trait_span = seg_spans[seg_count - 1];
        return ty;
    }

    if (check(p, TOK_LBRACKET)) {
        Span start = p->cur.span;
        advance(p);
        AstType *elem = parse_type(p);
        if (elem == NULL) {
            return NULL;
        }
        if (match(p, TOK_SEMI)) {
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
        if (!expect(p, TOK_RBRACKET, "E0202")) {
            return NULL;
        }
        AstType *ty = ARENA_NEW(p->arena, AstType);
        if (ty == NULL) {
            return NULL;
        }
        ty->kind = AST_TYPE_SLICE;
        ty->span = span_merge(start, p->prev.span);
        ty->as.slice_elem = elem;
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

        SymId mod_segs[16];
        Span mod_spans[16];
        size_t mod_count = 0;
        Token final_tok = tok;
        while (match(p, TOK_COLON_COLON)) {
            if (!expect(p, TOK_IDENT, "E0202")) {
                return NULL;
            }
            if (mod_count < 16) {
                mod_segs[mod_count] = final_tok.sym;
                mod_spans[mod_count] = final_tok.span;
                mod_count++;
            }
            final_tok = p->prev;
        }

        /* Type-generating function call in type position: `Pair(i32)` or `foo::Pair(i32)` */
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
            Span tc_end = p->prev.span;
            SymId *tc_lts = NULL;
            Span *tc_lt_spans = NULL;
            size_t tc_lt_count = 0;
            size_t tc_lt_cap = 0;
            if (match(p, TOK_LT)) {
                if (!check_gt_or_shr(p)) {
                    for (;;) {
                        if (!expect(p, TOK_LIFETIME, "E0202")) {
                            return NULL;
                        }
                        if (tc_lt_count == tc_lt_cap) {
                            size_t ncap = tc_lt_cap == 0 ? 4 : tc_lt_cap * 2;
                            SymId *ns =
                                ARENA_NEW_ARRAY(p->arena, SymId, ncap);
                            Span *nsp =
                                ARENA_NEW_ARRAY(p->arena, Span, ncap);
                            if (ns == NULL || nsp == NULL) {
                                return NULL;
                            }
                            if (tc_lt_count > 0) {
                                memcpy(ns, tc_lts,
                                       tc_lt_count * sizeof(SymId));
                                memcpy(nsp, tc_lt_spans,
                                       tc_lt_count * sizeof(Span));
                            }
                            tc_lts = ns;
                            tc_lt_spans = nsp;
                            tc_lt_cap = ncap;
                        }
                        tc_lts[tc_lt_count] = p->prev.sym;
                        tc_lt_spans[tc_lt_count] = p->prev.span;
                        tc_lt_count++;
                        if (!match(p, TOK_COMMA)) {
                            break;
                        }
                        if (check_gt_or_shr(p)) {
                            break;
                        }
                    }
                }
                if (!expect_gt_or_shr(p, "E0202")) {
                    return NULL;
                }
                tc_end = p->prev.span;
            }
            AstType *ty = ARENA_NEW(p->arena, AstType);
            if (ty == NULL) {
                return NULL;
            }
            ty->kind = AST_TYPE_CALL;
            ty->span = span_merge(tok.span, tc_end);
            if (mod_count > 0) {
                ty->as.type_call.mod_path =
                    ARENA_NEW_ARRAY(p->arena, SymId, mod_count);
                ty->as.type_call.mod_path_spans =
                    ARENA_NEW_ARRAY(p->arena, Span, mod_count);
                memcpy(ty->as.type_call.mod_path, mod_segs,
                       mod_count * sizeof(SymId));
                memcpy(ty->as.type_call.mod_path_spans, mod_spans,
                       mod_count * sizeof(Span));
                ty->as.type_call.mod_path_len = mod_count;
            }
            ty->as.type_call.callee = final_tok.sym;
            ty->as.type_call.callee_span = final_tok.span;
            ty->as.type_call.args = args;
            ty->as.type_call.arg_count = count;
            ty->as.type_call.lifetime_args = tc_lts;
            ty->as.type_call.lifetime_arg_spans = tc_lt_spans;
            ty->as.type_call.lifetime_arg_count = tc_lt_count;
            return ty;
        }

        SymId *lt_args = NULL;
        Span *lt_spans = NULL;
        size_t lt_count = 0;
        size_t lt_cap = 0;
        AstType **type_args = NULL;
        size_t arg_count = 0;
        size_t arg_cap = 0;
        Span end_span = final_tok.span;

        if (match(p, TOK_LT)) {
            if (!check_gt_or_shr(p)) {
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
                    if (check_gt_or_shr(p)) {
                        break;
                    }
                }
            }
            if (!expect_gt_or_shr(p, "E0202")) {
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
        if (mod_count > 0) {
            ty->as.named.mod_path = ARENA_NEW_ARRAY(p->arena, SymId, mod_count);
            ty->as.named.mod_path_spans =
                ARENA_NEW_ARRAY(p->arena, Span, mod_count);
            memcpy(ty->as.named.mod_path, mod_segs, mod_count * sizeof(SymId));
            memcpy(ty->as.named.mod_path_spans, mod_spans,
                   mod_count * sizeof(Span));
            ty->as.named.mod_path_len = mod_count;
        }
        ty->as.named.name = final_tok.sym;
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

static AstType *parse_type(Parser *p) {
    if (!parser_enter(p, p->cur.span)) {
        return NULL;
    }
    AstType *res = parse_type_inner(p);
    parser_leave(p);
    return res;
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
    case TOK_PIPE:
        *out_lbp = 42;
        *out_rbp = 43;
        *out_op = AST_BIN_BITOR;
        return true;
    case TOK_CARET:
        *out_lbp = 44;
        *out_rbp = 45;
        *out_op = AST_BIN_BITXOR;
        return true;
    case TOK_AMP:
        *out_lbp = 46;
        *out_rbp = 47;
        *out_op = AST_BIN_BITAND;
        return true;
    case TOK_SHL:
        *out_lbp = 48;
        *out_rbp = 49;
        *out_op = AST_BIN_SHL;
        return true;
    case TOK_SHR:
        *out_lbp = 48;
        *out_rbp = 49;
        *out_op = AST_BIN_SHR;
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

static AstExpr *parse_prefix_expr_inner(Parser *p) {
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
    case TOK_FLOAT_LIT: {
        advance(p);
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_FLOAT_LIT;
        e->span = tok.span;
        e->as.float_val = tok.float_val;
        return e;
    }
    case TOK_CHAR_LIT: {
        advance(p);
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_CHAR_LIT;
        e->span = tok.span;
        e->as.int_val = tok.int_val;
        return e;
    }
    case TOK_BYTE_LIT: {
        advance(p);
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_BYTE_LIT;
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
    case TOK_KW_FN:
    case TOK_KW_EXTERN: {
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
    case TOK_KW_UNSAFE: {
        Parser saved_u = *p;
        advance(p);
        if (check(p, TOK_KW_FN) || check(p, TOK_KW_EXTERN)) {
            *p = saved_u;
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
        if (!check(p, TOK_LBRACE)) {
            if (p->cur.kind != TOK_ERROR) {
                diag_error(p->diags, "E0201", p->cur.span,
                           "expected '{' after 'unsafe', found %s",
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
        e->kind = AST_EXPR_UNSAFE_BLOCK;
        e->span = span_merge(tok.span, blk->span);
        e->as.unsafe_block = blk;
        return e;
    }
    case TOK_KW_STRUCT: {
        advance(p);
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
        size_t fcount = 0;
        size_t fcap = 0;
        AstItem **methods = NULL;
        size_t mcount = 0;
        size_t mcap = 0;
        AstItem **trait_impls = NULL;
        size_t ticount = 0;
        size_t ticap = 0;

        while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
            Span mem_start = p->cur.span;
            if (check(p, TOK_KW_IMPL)) {
                advance(p); /* consume 'impl' */
                if (!expect(p, TOK_IDENT, "E0201")) {
                    return NULL;
                }
                SymId tsegs[16];
                Span tspans[16];
                size_t tcount = 0;
                tsegs[tcount] = p->prev.sym;
                tspans[tcount] = p->prev.span;
                tcount++;
                while (match(p, TOK_COLON_COLON)) {
                    if (!expect(p, TOK_IDENT, "E0201")) {
                        return NULL;
                    }
                    if (tcount < 16) {
                        tsegs[tcount] = p->prev.sym;
                        tspans[tcount] = p->prev.span;
                        tcount++;
                    }
                }
                if (!expect(p, TOK_LBRACE, "E0201")) {
                    return NULL;
                }
                AstItem **tmeths = NULL;
                size_t tmcount = 0;
                size_t tmcap = 0;
                while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
                    Span tmstart = p->cur.span;
                    bool tm_pub = match(p, TOK_KW_PUB);
                    bool tm_unsafe = match(p, TOK_KW_UNSAFE);
                    if (!check(p, TOK_KW_FN)) {
                        if (p->cur.kind != TOK_ERROR) {
                            diag_error(
                                p->diags, "E0201", p->cur.span,
                                "expected 'fn' inside inline impl block, "
                                "found %s",
                                token_kind_name(p->cur.kind));
                        }
                        return NULL;
                    }
                    AstItem *tm =
                        parse_fn_item(p, false, SYM_INVALID, tmstart);
                    if (tm == NULL) {
                        return NULL;
                    }
                    tm->is_pub = tm_pub;
                    tm->is_unsafe = tm_unsafe;
                    if (tmcount == tmcap) {
                        size_t ncap = tmcap == 0 ? 4 : tmcap * 2;
                        AstItem **next =
                            ARENA_NEW_ARRAY(p->arena, AstItem *, ncap);
                        if (next == NULL) {
                            return NULL;
                        }
                        if (tmcount > 0) {
                            memcpy(next, tmeths, tmcount * sizeof(AstItem *));
                        }
                        tmeths = next;
                        tmcap = ncap;
                    }
                    tmeths[tmcount++] = tm;
                }
                if (!expect(p, TOK_RBRACE, "E0201")) {
                    return NULL;
                }
                AstItem *ti = ARENA_NEW(p->arena, AstItem);
                if (ti == NULL) {
                    return NULL;
                }
                ti->kind = AST_ITEM_IMPL;
                ti->span = span_merge(mem_start, p->prev.span);
                ti->trait_name = tsegs[tcount - 1];
                ti->trait_name_span = tspans[tcount - 1];
                if (tcount > 1) {
                    size_t mplen = tcount - 1;
                    ti->trait_mod_path =
                        ARENA_NEW_ARRAY(p->arena, SymId, mplen);
                    ti->trait_mod_path_spans =
                        ARENA_NEW_ARRAY(p->arena, Span, mplen);
                    memcpy(ti->trait_mod_path, tsegs, mplen * sizeof(SymId));
                    memcpy(ti->trait_mod_path_spans, tspans,
                           mplen * sizeof(Span));
                    ti->trait_mod_path_len = mplen;
                }
                ti->methods = tmeths;
                ti->method_count = tmcount;
                if (ticount == ticap) {
                    size_t ncap = ticap == 0 ? 4 : ticap * 2;
                    AstItem **next =
                        ARENA_NEW_ARRAY(p->arena, AstItem *, ncap);
                    if (next == NULL) {
                        return NULL;
                    }
                    if (ticount > 0) {
                        memcpy(next, trait_impls, ticount * sizeof(AstItem *));
                    }
                    trait_impls = next;
                    ticap = ncap;
                }
                trait_impls[ticount++] = ti;
                (void)match(p, TOK_COMMA);
                continue;
            }
            bool is_pub = match(p, TOK_KW_PUB);
            if (check(p, TOK_KW_FN) || check(p, TOK_KW_UNSAFE)) {
                bool is_unsafe = false;
                if (match(p, TOK_KW_UNSAFE)) {
                    is_unsafe = true;
                }
                AstItem *m = parse_fn_item(p, false, SYM_INVALID, mem_start);
                if (m == NULL) {
                    return NULL;
                }
                m->is_pub = is_pub;
                m->is_unsafe = is_unsafe;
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
            fields[fcount].is_pub = is_pub;
            fields[fcount].name = fname;
            fields[fcount].name_span = fname_span;
            fields[fcount].type = ftype;
            fields[fcount].span = span_merge(mem_start, ftype->span);
            fcount++;

            if (!match(p, TOK_COMMA)) {
                if (!check(p, TOK_RBRACE) && !check(p, TOK_KW_FN) &&
                    !check(p, TOK_KW_PUB) && !check(p, TOK_KW_UNSAFE) &&
                    !check(p, TOK_KW_IMPL)) {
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
        e->as.anon_struct.lifetime_params = lt_params;
        e->as.anon_struct.lifetime_param_spans = lt_param_spans;
        e->as.anon_struct.lifetime_param_count = lt_param_count;
        e->as.anon_struct.fields = fields;
        e->as.anon_struct.field_count = fcount;
        e->as.anon_struct.methods = methods;
        e->as.anon_struct.method_count = mcount;
        e->as.anon_struct.trait_impls = trait_impls;
        e->as.anon_struct.trait_impl_count = ticount;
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
            SymId segs[16];
            Span seg_spans[16];
            size_t seg_count = 0;
            segs[seg_count] = tok.sym;
            seg_spans[seg_count] = tok.span;
            seg_count++;
            segs[seg_count] = p->prev.sym;
            seg_spans[seg_count] = p->prev.span;
            seg_count++;
            while (match(p, TOK_COLON_COLON)) {
                if (!expect(p, TOK_IDENT, "E0201")) {
                    return NULL;
                }
                if (seg_count < 16) {
                    segs[seg_count] = p->prev.sym;
                    seg_spans[seg_count] = p->prev.span;
                    seg_count++;
                }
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
                                memcpy(next, fields,
                                       count * sizeof(AstFieldInit));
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
                size_t mplen = seg_count - 1;
                e->kind = AST_EXPR_STRUCT_LIT;
                e->span = span_merge(tok.span, p->prev.span);
                e->as.struct_lit.mod_path =
                    ARENA_NEW_ARRAY(p->arena, SymId, mplen);
                e->as.struct_lit.mod_path_spans =
                    ARENA_NEW_ARRAY(p->arena, Span, mplen);
                memcpy(e->as.struct_lit.mod_path, segs, mplen * sizeof(SymId));
                memcpy(e->as.struct_lit.mod_path_spans, seg_spans,
                       mplen * sizeof(Span));
                e->as.struct_lit.mod_path_len = mplen;
                e->as.struct_lit.type_name = segs[seg_count - 1];
                e->as.struct_lit.type_span = seg_spans[seg_count - 1];
                e->as.struct_lit.fields = fields;
                e->as.struct_lit.field_count = count;
                return e;
            }
            AstExpr *e = ARENA_NEW(p->arena, AstExpr);
            if (e == NULL) {
                return NULL;
            }
            e->kind = AST_EXPR_PATH;
            e->span = span_merge(tok.span, seg_spans[seg_count - 1]);
            e->as.path.type_name = segs[0];
            e->as.path.type_span = seg_spans[0];
            e->as.path.member = segs[1];
            e->as.path.member_span = seg_spans[1];
            if (seg_count > 2) {
                size_t ex = seg_count - 2;
                e->as.path.extra_segs = ARENA_NEW_ARRAY(p->arena, SymId, ex);
                e->as.path.extra_seg_spans =
                    ARENA_NEW_ARRAY(p->arena, Span, ex);
                memcpy(e->as.path.extra_segs, segs + 2, ex * sizeof(SymId));
                memcpy(e->as.path.extra_seg_spans, seg_spans + 2,
                       ex * sizeof(Span));
                e->as.path.extra_seg_count = ex;
            }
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

        /* Empty array literal: `[]` */
        if (match(p, TOK_RBRACKET)) {
            p->allow_struct_lit = saved;
            AstExpr *e = ARENA_NEW(p->arena, AstExpr);
            if (e == NULL) {
                return NULL;
            }
            e->kind = AST_EXPR_ARRAY_LIT;
            e->span = span_merge(tok.span, p->prev.span);
            e->as.array_lit.elems = NULL;
            e->as.array_lit.elem_count = 0;
            return e;
        }

        AstExpr *first = parse_expr(p, 0);
        if (first == NULL) {
            p->allow_struct_lit = saved;
            return NULL;
        }

        /* Repeat syntax: `[elem; len]` */
        if (match(p, TOK_SEMI)) {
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
            e->as.array_repeat.elem = first;
            e->as.array_repeat.len_expr = len_expr;
            return e;
        }

        /* Explicit element list: `[e1, e2, ...]` (optional trailing comma) */
        size_t cap = 8;
        size_t count = 0;
        AstExpr **elems = ARENA_NEW_ARRAY(p->arena, AstExpr *, cap);
        if (elems == NULL) {
            p->allow_struct_lit = saved;
            return NULL;
        }
        elems[count++] = first;

        while (match(p, TOK_COMMA)) {
            if (p->cur.kind == TOK_RBRACKET) {
                break;
            }
            AstExpr *next = parse_expr(p, 0);
            if (next == NULL) {
                p->allow_struct_lit = saved;
                return NULL;
            }
            if (count == cap) {
                size_t ncap = cap * 2;
                AstExpr **grown = ARENA_NEW_ARRAY(p->arena, AstExpr *, ncap);
                if (grown == NULL) {
                    p->allow_struct_lit = saved;
                    return NULL;
                }
                memcpy(grown, elems, count * sizeof(AstExpr *));
                elems = grown;
                cap = ncap;
            }
            elems[count++] = next;
        }

        p->allow_struct_lit = saved;
        if (!expect(p, TOK_RBRACKET, "E0201")) {
            return NULL;
        }
        AstExpr *e = ARENA_NEW(p->arena, AstExpr);
        if (e == NULL) {
            return NULL;
        }
        e->kind = AST_EXPR_ARRAY_LIT;
        e->span = span_merge(tok.span, p->prev.span);
        e->as.array_lit.elems = elems;
        e->as.array_lit.elem_count = count;
        return e;
    }
    case TOK_MINUS:
    case TOK_BANG:
    case TOK_TILDE:
    case TOK_STAR:
    case TOK_AMP: {
        if (tok.kind == TOK_STAR) {
            Parser saved_star = *p;
            advance(p);
            if (check(p, TOK_KW_CONST) || check(p, TOK_KW_MUT)) {
                *p = saved_star;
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
            *p = saved_star;
        }
        advance(p);
        AstUnaryOp uop = AST_UN_NEG;
        if (tok.kind == TOK_MINUS) {
            uop = AST_UN_NEG;
        } else if (tok.kind == TOK_BANG) {
            uop = AST_UN_NOT;
        } else if (tok.kind == TOK_TILDE) {
            uop = AST_UN_BITNOT;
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

static AstExpr *parse_prefix_expr(Parser *p) {
    if (!parser_enter(p, p->cur.span)) {
        return NULL;
    }
    AstExpr *res = parse_prefix_expr_inner(p);
    parser_leave(p);
    return res;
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

static AstExpr *parse_expr_inner(Parser *p, int min_bp) {
    AstExpr *lhs = parse_prefix_expr(p);
    if (lhs == NULL) {
        return NULL;
    }

    uint32_t chain_depth = 0;
    for (;;) {
        if (p->depth_exceeded) {
            return NULL;
        }
        if (p->depth + chain_depth >= PARSER_MAX_DEPTH) {
            diag_error(p->diags, "E0201", p->cur.span,
                       "maximum nesting depth exceeded");
            p->depth_exceeded = true;
            return NULL;
        }
        /* Postfix call and field access have binding power 80. */
        if (check(p, TOK_LPAREN) && 80 >= min_bp) {
            chain_depth++;
            lhs = parse_call_postfix(p, lhs);
            if (lhs == NULL) {
                return NULL;
            }
            continue;
        }
        if (check(p, TOK_COLON_COLON) && 80 >= min_bp &&
            lhs->kind == AST_EXPR_CALL) {
            chain_depth++;
            advance(p);
            if (!expect(p, TOK_IDENT, "E0201")) {
                return NULL;
            }
            AstExpr *path = ARENA_NEW(p->arena, AstExpr);
            if (path == NULL) {
                return NULL;
            }
            path->kind = AST_EXPR_PATH;
            path->span = span_merge(lhs->span, p->prev.span);
            path->as.path.type_call = lhs;
            path->as.path.type_span = lhs->span;
            path->as.path.member = p->prev.sym;
            path->as.path.member_span = p->prev.span;
            lhs = path;
            continue;
        }
        if (p->allow_struct_lit && check(p, TOK_LBRACE) && 80 >= min_bp &&
            lhs->kind == AST_EXPR_CALL) {
            chain_depth++;
            advance(p); /* consume '{' */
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
            AstExpr *sl = ARENA_NEW(p->arena, AstExpr);
            if (sl == NULL) {
                return NULL;
            }
            sl->kind = AST_EXPR_STRUCT_LIT;
            sl->span = span_merge(lhs->span, p->prev.span);
            sl->as.struct_lit.type_call = lhs;
            sl->as.struct_lit.type_span = lhs->span;
            sl->as.struct_lit.fields = fields;
            sl->as.struct_lit.field_count = count;
            lhs = sl;
            continue;
        }
        if (check(p, TOK_DOT) && 80 >= min_bp) {
            chain_depth++;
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
            chain_depth++;
            advance(p);
            bool saved = p->allow_struct_lit;
            p->allow_struct_lit = true;
            if (match(p, TOK_DOT_DOT)) {
                AstExpr *end_e = NULL;
                if (!check(p, TOK_RBRACKET)) {
                    end_e = parse_expr(p, 0);
                    if (end_e == NULL) {
                        p->allow_struct_lit = saved;
                        return NULL;
                    }
                }
                p->allow_struct_lit = saved;
                if (!expect(p, TOK_RBRACKET, "E0201")) {
                    return NULL;
                }
                AstExpr *se = ARENA_NEW(p->arena, AstExpr);
                if (se == NULL) {
                    return NULL;
                }
                se->kind = AST_EXPR_SLICE;
                se->span = span_merge(lhs->span, p->prev.span);
                se->as.slice.base = lhs;
                se->as.slice.start = NULL;
                se->as.slice.end = end_e;
                lhs = se;
                continue;
            }
            AstExpr *idx = parse_expr(p, 0);
            if (idx == NULL) {
                p->allow_struct_lit = saved;
                return NULL;
            }
            if (match(p, TOK_DOT_DOT)) {
                AstExpr *end_e = NULL;
                if (!check(p, TOK_RBRACKET)) {
                    end_e = parse_expr(p, 0);
                    if (end_e == NULL) {
                        p->allow_struct_lit = saved;
                        return NULL;
                    }
                }
                p->allow_struct_lit = saved;
                if (!expect(p, TOK_RBRACKET, "E0201")) {
                    return NULL;
                }
                AstExpr *se = ARENA_NEW(p->arena, AstExpr);
                if (se == NULL) {
                    return NULL;
                }
                se->kind = AST_EXPR_SLICE;
                se->span = span_merge(lhs->span, p->prev.span);
                se->as.slice.base = lhs;
                se->as.slice.start = idx;
                se->as.slice.end = end_e;
                lhs = se;
                continue;
            }
            p->allow_struct_lit = saved;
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
            chain_depth++;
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
        /* Explicit `as Type` cast binds tighter than `* / %` (60), looser than unary (70). */
        if (check(p, TOK_KW_AS) && 65 >= min_bp) {
            chain_depth++;
            advance(p);
            AstType *target_ty = parse_type(p);
            if (target_ty == NULL) {
                return NULL;
            }
            AstExpr *cast_e = ARENA_NEW(p->arena, AstExpr);
            if (cast_e == NULL) {
                return NULL;
            }
            cast_e->kind = AST_EXPR_CAST;
            cast_e->span = span_merge(lhs->span, target_ty->span);
            cast_e->as.cast.expr = lhs;
            cast_e->as.cast.target_type = target_ty;
            lhs = cast_e;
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

        chain_depth++;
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

static AstExpr *parse_expr(Parser *p, int min_bp) {
    if (!parser_enter(p, p->cur.span)) {
        return NULL;
    }
    AstExpr *res = parse_expr_inner(p, min_bp);
    parser_leave(p);
    return res;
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

static AstStmt *parse_if_stmt_inner(Parser *p) {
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

static AstStmt *parse_if_stmt(Parser *p) {
    if (!parser_enter(p, p->cur.span)) {
        return NULL;
    }
    AstStmt *res = parse_if_stmt_inner(p);
    parser_leave(p);
    return res;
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

static AstStmt *parse_for_stmt(Parser *p) {
    Span start = p->cur.span;
    advance(p); /* consume 'for' */

    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId var_name = p->prev.sym;
    Span var_span = p->prev.span;

    if (!expect(p, TOK_KW_IN, "E0201")) {
        return NULL;
    }

    bool saved = p->allow_struct_lit;
    p->allow_struct_lit = false;
    AstExpr *start_expr = parse_expr(p, 0);
    if (start_expr == NULL) {
        p->allow_struct_lit = saved;
        return NULL;
    }
    bool is_range = false;
    AstExpr *end_expr = NULL;
    if (match(p, TOK_DOT_DOT)) {
        is_range = true;
        end_expr = parse_expr(p, 0);
        if (end_expr == NULL) {
            p->allow_struct_lit = saved;
            return NULL;
        }
    }
    p->allow_struct_lit = saved;

    AstBlock *body = parse_block(p);
    if (body == NULL) {
        return NULL;
    }

    AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
    if (stmt == NULL) {
        return NULL;
    }
    stmt->kind = AST_STMT_FOR;
    stmt->span = span_merge(start, body->span);
    stmt->as.for_stmt.var_name = var_name;
    stmt->as.for_stmt.var_span = var_span;
    stmt->as.for_stmt.is_range = is_range;
    stmt->as.for_stmt.start_expr = start_expr;
    stmt->as.for_stmt.end_expr = end_expr;
    stmt->as.for_stmt.body = body;
    return stmt;
}

static AstStmt *parse_break_continue_stmt(Parser *p, AstStmtKind kind) {
    Span start = p->cur.span;
    advance(p); /* consume 'break' or 'continue' */
    if (!expect(p, TOK_SEMI, "E0201")) {
        return NULL;
    }
    AstStmt *stmt = ARENA_NEW(p->arena, AstStmt);
    if (stmt == NULL) {
        return NULL;
    }
    stmt->kind = kind;
    stmt->span = span_merge(start, p->prev.span);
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

static AstStmt *parse_stmt_inner(Parser *p) {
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
    case TOK_KW_FOR:
        return parse_for_stmt(p);
    case TOK_KW_BREAK:
        return parse_break_continue_stmt(p, AST_STMT_BREAK);
    case TOK_KW_CONTINUE:
        return parse_break_continue_stmt(p, AST_STMT_CONTINUE);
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

static AstStmt *parse_stmt(Parser *p) {
    if (!parser_enter(p, p->cur.span)) {
        return NULL;
    }
    AstStmt *res = parse_stmt_inner(p);
    parser_leave(p);
    return res;
}

static AstBlock *parse_block_inner(Parser *p) {
    Span start = p->cur.span;
    if (!expect(p, TOK_LBRACE, "E0201")) {
        return NULL;
    }

    AstStmt **stmts = NULL;
    size_t count = 0;
    size_t cap = 0;
    AstExpr *tail_expr = NULL;

    while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF) && !p->depth_exceeded) {
        AstStmt *stmt = NULL;

        if (check(p, TOK_KW_LET) || check(p, TOK_KW_VAR) ||
            check(p, TOK_KW_IF) || check(p, TOK_KW_COMPTIME) ||
            check(p, TOK_KW_WHILE) || check(p, TOK_KW_FOR) ||
            check(p, TOK_KW_BREAK) || check(p, TOK_KW_CONTINUE) ||
            check(p, TOK_KW_RETURN) || check(p, TOK_LBRACE)) {
            stmt = parse_stmt(p);
            if (stmt == NULL) {
                sync_stmt(p);
                continue;
            }
        } else if (check(p, TOK_KW_UNSAFE)) {
            AstExpr *ue = parse_prefix_expr(p);
            if (ue == NULL) {
                sync_stmt(p);
                continue;
            }
            if (match(p, TOK_SEMI)) {
                stmt = ARENA_NEW(p->arena, AstStmt);
                if (stmt == NULL) {
                    return NULL;
                }
                stmt->kind = AST_STMT_EXPR;
                stmt->span = span_merge(ue->span, p->prev.span);
                stmt->as.expr_stmt.expr = ue;
            } else if (check(p, TOK_RBRACE)) {
                tail_expr = ue;
                break;
            } else {
                stmt = ARENA_NEW(p->arena, AstStmt);
                if (stmt == NULL) {
                    return NULL;
                }
                stmt->kind = AST_STMT_EXPR;
                stmt->span = ue->span;
                stmt->as.expr_stmt.expr = ue;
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

static AstBlock *parse_block(Parser *p) {
    if (!parser_enter(p, p->cur.span)) {
        return NULL;
    }
    AstBlock *res = parse_block_inner(p);
    parser_leave(p);
    return res;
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

static bool ast_type_is_plain_trait_path(const AstType *ty) {
    return ty != NULL && ty->kind == AST_TYPE_NAMED &&
           ty->as.named.type_arg_count == 0 &&
           ty->as.named.lifetime_arg_count == 0;
}

static bool parse_comptime_extra_bounds(Parser *p, AstType *first_ty,
                                        AstType ***out_bounds,
                                        size_t *out_count, Span *io_end_span) {
    *out_bounds = NULL;
    *out_count = 0;
    if (!check(p, TOK_PLUS)) {
        return true;
    }
    if (!ast_type_is_plain_trait_path(first_ty)) {
        diag_error(p->diags, "E0201", first_ty->span,
                   "expected trait name before '+' in comptime bound");
        return false;
    }

    AstType **bounds = NULL;
    size_t count = 0;
    size_t cap = 0;
    while (match(p, TOK_PLUS)) {
        AstType *bty = parse_type(p);
        if (bty == NULL) {
            return false;
        }
        if (!ast_type_is_plain_trait_path(bty)) {
            diag_error(p->diags, "E0201", bty->span,
                       "expected trait name after '+' in comptime bound");
            return false;
        }
        if (count == cap) {
            size_t ncap = cap == 0 ? 4 : cap * 2;
            AstType **next = ARENA_NEW_ARRAY(p->arena, AstType *, ncap);
            if (next == NULL) {
                return false;
            }
            if (count > 0) {
                memcpy(next, bounds, count * sizeof(AstType *));
            }
            bounds = next;
            cap = ncap;
        }
        bounds[count++] = bty;
        *io_end_span = bty->span;
    }

    *out_bounds = bounds;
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
            AstType **extra_bounds = NULL;
            size_t extra_bound_count = 0;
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
                Span end_span = ptype->span;
                if (is_comptime) {
                    if (!parse_comptime_extra_bounds(p, ptype, &extra_bounds,
                                                     &extra_bound_count,
                                                     &end_span)) {
                        return false;
                    }
                }
                full_span = span_merge(pname_span, end_span);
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
            params[count].extra_bounds = extra_bounds;
            params[count].extra_bound_count = extra_bound_count;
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
            Span fstart = p->cur.span;
            bool is_pub = match(p, TOK_KW_PUB);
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
            fields[count].is_pub = is_pub;
            fields[count].name = fname;
            fields[count].name_span = fname_span;
            fields[count].type = ftype;
            fields[count].span = span_merge(fstart, ftype->span);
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

    AstParam *impl_params = NULL;
    size_t impl_param_count = 0;
    size_t impl_param_cap = 0;
    AstType *first_ty = NULL;

    if (match(p, TOK_LPAREN)) {
        Span lparen_span = p->prev.span;
        if (match(p, TOK_RPAREN)) {
            if (check(p, TOK_LBRACE)) {
                first_ty =
                    make_unit_type(p, span_merge(lparen_span, p->prev.span));
            } else {
                diag_error(p->diags, "E0201",
                           span_merge(lparen_span, p->prev.span),
                           "empty comptime parameter list in impl block");
                return NULL;
            }
        } else {
            for (;;) {
                Span pstart = p->cur.span;
                if (!match(p, TOK_KW_COMPTIME)) {
                    diag_error(p->diags, "E0201", p->cur.span,
                               "impl block parameters must be 'comptime'");
                    return NULL;
                }
                if (!expect(p, TOK_IDENT, "E0201")) {
                    return NULL;
                }
                SymId pname = p->prev.sym;
                Span pname_span = p->prev.span;
                if (!expect(p, TOK_COLON, "E0201")) {
                    return NULL;
                }
                AstType *ptype = parse_type(p);
                if (ptype == NULL) {
                    return NULL;
                }
                AstType **extra_bounds = NULL;
                size_t extra_bound_count = 0;
                Span end_span = ptype->span;
                if (!parse_comptime_extra_bounds(p, ptype, &extra_bounds,
                                                 &extra_bound_count,
                                                 &end_span)) {
                    return NULL;
                }
                if (impl_param_count == impl_param_cap) {
                    size_t ncap =
                        impl_param_cap == 0 ? 4 : impl_param_cap * 2;
                    AstParam *next =
                        ARENA_NEW_ARRAY(p->arena, AstParam, ncap);
                    if (next == NULL) {
                        return NULL;
                    }
                    if (impl_param_count > 0) {
                        memcpy(next, impl_params,
                               impl_param_count * sizeof(AstParam));
                    }
                    impl_params = next;
                    impl_param_cap = ncap;
                }
                impl_params[impl_param_count].is_comptime = true;
                impl_params[impl_param_count].name = pname;
                impl_params[impl_param_count].name_span = pname_span;
                impl_params[impl_param_count].type = ptype;
                impl_params[impl_param_count].extra_bounds = extra_bounds;
                impl_params[impl_param_count].extra_bound_count =
                    extra_bound_count;
                impl_params[impl_param_count].span =
                    span_merge(pstart, end_span);
                impl_param_count++;
                if (!match(p, TOK_COMMA)) {
                    break;
                }
                if (check(p, TOK_RPAREN)) {
                    break;
                }
            }
            if (!expect(p, TOK_RPAREN, "E0201")) {
                return NULL;
            }
            if (lt_param_count == 0 && check(p, TOK_LT)) {
                if (!parse_lifetime_params(p, &lt_params, &lt_param_spans,
                                           &lt_param_count)) {
                    return NULL;
                }
            }
        }
    }

    if (first_ty == NULL) {
        first_ty = parse_type(p);
        if (first_ty == NULL) {
            return NULL;
        }
    }

    SymId trait_name = SYM_INVALID;
    Span trait_span = span_make(FILE_ID_INVALID, 0, 0);
    SymId *trait_mod_path = NULL;
    Span *trait_mod_path_spans = NULL;
    size_t trait_mod_path_len = 0;

    AstType *raw_target = first_ty;
    if (match(p, TOK_KW_FOR)) {
        if (first_ty->kind != AST_TYPE_NAMED ||
            first_ty->as.named.type_arg_count > 0 ||
            first_ty->as.named.lifetime_arg_count > 0) {
            diag_error(p->diags, "E0201", first_ty->span,
                       "expected trait name before 'for' in impl block");
            return NULL;
        }
        trait_name = first_ty->as.named.name;
        trait_span = first_ty->span;
        trait_mod_path = first_ty->as.named.mod_path;
        trait_mod_path_spans = first_ty->as.named.mod_path_spans;
        trait_mod_path_len = first_ty->as.named.mod_path_len;

        raw_target = parse_type(p);
        if (raw_target == NULL) {
            return NULL;
        }
    }

    SymId target = SYM_INVALID;
    Span target_span = raw_target->span;
    SymId *target_mod_path = NULL;
    Span *target_mod_path_spans = NULL;
    size_t target_mod_path_len = 0;
    SymId *target_lts = NULL;
    Span *target_lt_spans = NULL;
    size_t target_lt_count = 0;
    AstType *target_type = NULL;

    if (impl_param_count == 0 && raw_target->kind == AST_TYPE_NAMED &&
        raw_target->as.named.type_arg_count == 0) {
        target = raw_target->as.named.name;
        target_span = raw_target->span;
        target_mod_path = raw_target->as.named.mod_path;
        target_mod_path_spans = raw_target->as.named.mod_path_spans;
        target_mod_path_len = raw_target->as.named.mod_path_len;
        target_lts = raw_target->as.named.lifetime_args;
        target_lt_spans = raw_target->as.named.lifetime_arg_spans;
        target_lt_count = raw_target->as.named.lifetime_arg_count;
    } else {
        target_type = raw_target;
        if (raw_target->kind == AST_TYPE_NAMED) {
            target = raw_target->as.named.name;
        } else if (raw_target->kind == AST_TYPE_CALL) {
            target = raw_target->as.type_call.callee;
            target_lts = raw_target->as.type_call.lifetime_args;
            target_lt_spans = raw_target->as.type_call.lifetime_arg_spans;
            target_lt_count = raw_target->as.type_call.lifetime_arg_count;
        }
    }

    if (!expect(p, TOK_LBRACE, "E0201")) {
        return NULL;
    }

    AstItem **methods = NULL;
    size_t count = 0;
    size_t cap = 0;

    while (!check(p, TOK_RBRACE) && !check(p, TOK_EOF)) {
        Span mstart = p->cur.span;
        bool is_pub = match(p, TOK_KW_PUB);
        bool is_unsafe = match(p, TOK_KW_UNSAFE);
        if (!check(p, TOK_KW_FN)) {
            if (p->cur.kind != TOK_ERROR) {
                diag_error(p->diags, "E0201", p->cur.span,
                           "expected 'fn' inside impl block, found %s",
                           token_kind_name(p->cur.kind));
            }
            advance(p);
            continue;
        }
        AstItem *m = parse_fn_item(p, false, SYM_INVALID, mstart);
        if (m == NULL) {
            while (!check(p, TOK_RBRACE) && !check(p, TOK_KW_FN) &&
                   !check(p, TOK_KW_PUB) && !check(p, TOK_KW_UNSAFE) &&
                   !check(p, TOK_EOF)) {
                advance(p);
            }
            continue;
        }
        m->is_pub = is_pub;
        m->is_unsafe = is_unsafe;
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
    item->target_mod_path = target_mod_path;
    item->target_mod_path_spans = target_mod_path_spans;
    item->target_mod_path_len = target_mod_path_len;
    item->target_type = target_type;
    item->trait_name = trait_name;
    item->trait_name_span = trait_span;
    item->trait_mod_path = trait_mod_path;
    item->trait_mod_path_spans = trait_mod_path_spans;
    item->trait_mod_path_len = trait_mod_path_len;
    item->lifetime_params = lt_params;
    item->lifetime_param_spans = lt_param_spans;
    item->lifetime_param_count = lt_param_count;
    item->params = impl_params;
    item->param_count = impl_param_count;
    item->target_lifetime_args = target_lts;
    item->target_lifetime_arg_spans = target_lt_spans;
    item->target_lifetime_arg_count = target_lt_count;
    item->methods = methods;
    item->method_count = count;
    return item;
}

static AstItem *parse_const_or_static_item(Parser *p, AstItemKind kind) {
    Span start = p->cur.span;
    advance(p); /* consume 'const' or 'static' */

    bool is_mut = false;
    if (kind == AST_ITEM_STATIC && match(p, TOK_KW_MUT)) {
        is_mut = true;
    }

    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId name = p->prev.sym;
    Span name_span = p->prev.span;

    if (!expect(p, TOK_COLON, "E0201")) {
        return NULL;
    }
    AstType *ty = parse_type(p);
    if (ty == NULL) {
        return NULL;
    }
    if (!expect(p, TOK_EQ, "E0201")) {
        return NULL;
    }
    bool saved = p->allow_struct_lit;
    p->allow_struct_lit = true;
    AstExpr *init = parse_expr(p, 0);
    p->allow_struct_lit = saved;
    if (init == NULL) {
        return NULL;
    }
    if (!expect(p, TOK_SEMI, "E0201")) {
        return NULL;
    }

    AstItem *item = ARENA_NEW(p->arena, AstItem);
    if (item == NULL) {
        return NULL;
    }
    item->kind = kind;
    item->is_mut = is_mut;
    item->span = span_merge(start, p->prev.span);
    item->name = name;
    item->name_span = name_span;
    item->ret_type = ty;
    item->init_expr = init;
    return item;
}

static AstItem *parse_type_alias_item(Parser *p, Span start_span, bool is_pub) {
    advance(p); /* consume 'type' */
    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId name = p->prev.sym;
    Span name_span = p->prev.span;

    SymId *lt_params = NULL;
    Span *lt_spans = NULL;
    size_t lt_count = 0;
    if (check(p, TOK_LT)) {
        if (!parse_lifetime_params(p, &lt_params, &lt_spans, &lt_count)) {
            return NULL;
        }
    }

    if (!expect(p, TOK_EQ, "E0201")) {
        return NULL;
    }
    AstType *target = parse_type(p);
    if (target == NULL) {
        return NULL;
    }
    if (!expect(p, TOK_SEMI, "E0201")) {
        return NULL;
    }

    AstItem *item = ARENA_NEW(p->arena, AstItem);
    if (item == NULL) {
        return NULL;
    }
    item->kind = AST_ITEM_TYPE_ALIAS;
    item->is_pub = is_pub;
    item->span = span_merge(start_span, p->prev.span);
    item->name = name;
    item->name_span = name_span;
    item->lifetime_params = lt_params;
    item->lifetime_param_spans = lt_spans;
    item->lifetime_param_count = lt_count;
    item->ret_type = target;
    return item;
}

static AstItem *parse_mod_item(Parser *p, Span start_span, bool is_pub) {
    advance(p); /* consume 'mod' */
    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId name = p->prev.sym;
    Span name_span = p->prev.span;
    if (!expect(p, TOK_SEMI, "E0201")) {
        return NULL;
    }
    AstItem *item = ARENA_NEW(p->arena, AstItem);
    if (item == NULL) {
        return NULL;
    }
    item->kind = AST_ITEM_MOD;
    item->is_pub = is_pub;
    item->span = span_merge(start_span, p->prev.span);
    item->name = name;
    item->name_span = name_span;
    return item;
}

static AstItem *parse_use_item(Parser *p, Span start_span, bool is_pub) {
    advance(p); /* consume 'use' */
    if (!expect(p, TOK_IDENT, "E0201")) {
        return NULL;
    }
    SymId path_segs[16];
    Span path_spans[16];
    size_t path_len = 0;
    path_segs[path_len] = p->prev.sym;
    path_spans[path_len] = p->prev.span;
    path_len++;

    SymId *names = NULL;
    Span *name_spans = NULL;
    SymId *aliases = NULL;
    Span *alias_spans = NULL;
    size_t name_count = 0;
    size_t name_cap = 0;

    if (!expect(p, TOK_COLON_COLON, "E0201")) {
        return NULL;
    }

    for (;;) {
        if (match(p, TOK_LBRACE)) {
            if (!check(p, TOK_RBRACE)) {
                for (;;) {
                    if (!expect(p, TOK_IDENT, "E0201")) {
                        return NULL;
                    }
                    SymId uname = p->prev.sym;
                    Span uspan = p->prev.span;
                    SymId ualias = SYM_INVALID;
                    Span uaspan = span_make(FILE_ID_INVALID, 0, 0);
                    if (match(p, TOK_KW_AS)) {
                        if (!expect(p, TOK_IDENT, "E0201")) {
                            return NULL;
                        }
                        ualias = p->prev.sym;
                        uaspan = p->prev.span;
                    }
                    if (name_count == name_cap) {
                        size_t ncap = name_cap == 0 ? 4 : name_cap * 2;
                        SymId *ns = ARENA_NEW_ARRAY(p->arena, SymId, ncap);
                        Span *nsp = ARENA_NEW_ARRAY(p->arena, Span, ncap);
                        SymId *as = ARENA_NEW_ARRAY(p->arena, SymId, ncap);
                        Span *asp = ARENA_NEW_ARRAY(p->arena, Span, ncap);
                        if (ns == NULL || nsp == NULL || as == NULL ||
                            asp == NULL) {
                            return NULL;
                        }
                        if (name_count > 0) {
                            memcpy(ns, names, name_count * sizeof(SymId));
                            memcpy(nsp, name_spans, name_count * sizeof(Span));
                            memcpy(as, aliases, name_count * sizeof(SymId));
                            memcpy(asp, alias_spans, name_count * sizeof(Span));
                        }
                        names = ns;
                        name_spans = nsp;
                        aliases = as;
                        alias_spans = asp;
                        name_cap = ncap;
                    }
                    names[name_count] = uname;
                    name_spans[name_count] = uspan;
                    aliases[name_count] = ualias;
                    alias_spans[name_count] = uaspan;
                    name_count++;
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
            if (name_count == 0) {
                diag_error(p->diags, "E0201", p->prev.span,
                           "empty import list in 'use' declaration");
                return NULL;
            }
            break;
        }
        if (!expect(p, TOK_IDENT, "E0201")) {
            return NULL;
        }
        SymId seg = p->prev.sym;
        Span seg_span = p->prev.span;
        if (match(p, TOK_COLON_COLON)) {
            if (path_len < 16) {
                path_segs[path_len] = seg;
                path_spans[path_len] = seg_span;
                path_len++;
            }
            continue;
        }
        SymId ualias = SYM_INVALID;
        Span uaspan = span_make(FILE_ID_INVALID, 0, 0);
        if (match(p, TOK_KW_AS)) {
            if (!expect(p, TOK_IDENT, "E0201")) {
                return NULL;
            }
            ualias = p->prev.sym;
            uaspan = p->prev.span;
        }
        names = ARENA_NEW_ARRAY(p->arena, SymId, 1);
        name_spans = ARENA_NEW_ARRAY(p->arena, Span, 1);
        aliases = ARENA_NEW_ARRAY(p->arena, SymId, 1);
        alias_spans = ARENA_NEW_ARRAY(p->arena, Span, 1);
        if (names == NULL || name_spans == NULL || aliases == NULL ||
            alias_spans == NULL) {
            return NULL;
        }
        names[0] = seg;
        name_spans[0] = seg_span;
        aliases[0] = ualias;
        alias_spans[0] = uaspan;
        name_count = 1;
        break;
    }

    if (!expect(p, TOK_SEMI, "E0201")) {
        return NULL;
    }

    AstItem *item = ARENA_NEW(p->arena, AstItem);
    if (item == NULL) {
        return NULL;
    }
    item->kind = AST_ITEM_USE;
    item->is_pub = is_pub;
    item->span = span_merge(start_span, p->prev.span);
    item->use_path = ARENA_NEW_ARRAY(p->arena, SymId, path_len);
    item->use_path_spans = ARENA_NEW_ARRAY(p->arena, Span, path_len);
    memcpy(item->use_path, path_segs, path_len * sizeof(SymId));
    memcpy(item->use_path_spans, path_spans, path_len * sizeof(Span));
    item->use_path_len = path_len;
    item->use_names = names;
    item->use_name_spans = name_spans;
    item->use_aliases = aliases;
    item->use_alias_spans = alias_spans;
    item->use_name_count = name_count;
    return item;
}

static AstItem *parse_item(Parser *p) {
    Span start_span = p->cur.span;
    bool is_pub = match(p, TOK_KW_PUB);

    if (check(p, TOK_KW_MOD)) {
        return parse_mod_item(p, start_span, is_pub);
    }
    if (check(p, TOK_KW_USE)) {
        return parse_use_item(p, start_span, is_pub);
    }
    if (check(p, TOK_KW_TYPE)) {
        return parse_type_alias_item(p, start_span, is_pub);
    }
    if (check(p, TOK_KW_FN)) {
        AstItem *fn = parse_fn_item(p, false, SYM_INVALID, start_span);
        if (fn != NULL) {
            fn->is_pub = is_pub;
        }
        return fn;
    }
    if (check(p, TOK_KW_UNSAFE)) {
        advance(p);
        AstItem *fn = parse_fn_item(p, false, SYM_INVALID, start_span);
        if (fn != NULL) {
            fn->is_pub = is_pub;
            fn->is_unsafe = true;
        }
        return fn;
    }
    if (check(p, TOK_KW_CONST)) {
        AstItem *c = parse_const_or_static_item(p, AST_ITEM_CONST);
        if (c != NULL) {
            c->is_pub = is_pub;
            if (is_pub) {
                c->span = span_merge(start_span, c->span);
            }
        }
        return c;
    }
    if (check(p, TOK_KW_STATIC)) {
        AstItem *s = parse_const_or_static_item(p, AST_ITEM_STATIC);
        if (s != NULL) {
            s->is_pub = is_pub;
            if (is_pub) {
                s->span = span_merge(start_span, s->span);
            }
        }
        return s;
    }
    if (check(p, TOK_KW_STRUCT)) {
        AstItem *st = parse_struct_item(p, false, SYM_INVALID, start_span);
        if (st != NULL) {
            st->is_pub = is_pub;
        }
        return st;
    }
    if (check(p, TOK_KW_ENUM)) {
        AstItem *en = parse_enum_item(p);
        if (en != NULL) {
            en->is_pub = is_pub;
            if (is_pub) {
                en->span = span_merge(start_span, en->span);
            }
        }
        return en;
    }
    if (check(p, TOK_KW_TRAIT)) {
        AstItem *tr = parse_trait_item(p);
        if (tr != NULL) {
            tr->is_pub = is_pub;
            if (is_pub) {
                tr->span = span_merge(start_span, tr->span);
            }
        }
        return tr;
    }
    if (check(p, TOK_KW_IMPL)) {
        if (is_pub) {
            diag_error(p->diags, "E0201", start_span,
                       "'pub' is not allowed on 'impl' blocks");
            return NULL;
        }
        return parse_impl_item(p);
    }
    if (check(p, TOK_KW_EXTERN)) {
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
            AstItem *st = parse_struct_item(p, true, abi_tok.sym, start_span);
            if (st != NULL) {
                st->is_pub = is_pub;
            }
            return st;
        }
        AstItem *fn = parse_fn_item(p, true, abi_tok.sym, start_span);
        if (fn != NULL) {
            fn->is_pub = is_pub;
        }
        return fn;
    }

    if (p->cur.kind != TOK_ERROR) {
        diag_error(p->diags, "E0201", p->cur.span,
                   "expected 'fn', 'struct', 'enum', 'mod', 'use', or 'extern' "
                   "item, found %s",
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
    parser->depth = 0;
    parser->depth_exceeded = false;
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
    while (!check(parser, TOK_EOF) && !parser->depth_exceeded) {
        AstItem *item = parse_item(parser);
        if (item == NULL) {
            if (parser->depth_exceeded) {
                break;
            }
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
