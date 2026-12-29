#include "ward/lexer.h"

#include <stdbool.h>
#include <string.h>

static bool is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool is_ident_continue(char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

static bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

static Token make_token(TokenKind kind, FileId file_id, size_t start,
                        size_t end) {
    Token tok;
    tok.kind = kind;
    tok.span = span_make(file_id, (uint32_t)start, (uint32_t)(end - start));
    tok.sym = SYM_INVALID;
    tok.int_val = 0;
    return tok;
}

static TokenKind classify_keyword(const char *s, size_t len) {
    switch (len) {
    case 2:
        if (memcmp(s, "fn", 2) == 0) {
            return TOK_KW_FN;
        }
        if (memcmp(s, "if", 2) == 0) {
            return TOK_KW_IF;
        }
        if (memcmp(s, "as", 2) == 0) {
            return TOK_KW_AS;
        }
        if (memcmp(s, "in", 2) == 0) {
            return TOK_KW_IN;
        }
        break;
    case 3:
        if (memcmp(s, "let", 3) == 0) {
            return TOK_KW_LET;
        }
        if (memcmp(s, "var", 3) == 0) {
            return TOK_KW_VAR;
        }
        if (memcmp(s, "mut", 3) == 0) {
            return TOK_KW_MUT;
        }
        if (memcmp(s, "for", 3) == 0) {
            return TOK_KW_FOR;
        }
        if (memcmp(s, "dyn", 3) == 0) {
            return TOK_KW_DYN;
        }
        if (memcmp(s, "mod", 3) == 0) {
            return TOK_KW_MOD;
        }
        if (memcmp(s, "pub", 3) == 0) {
            return TOK_KW_PUB;
        }
        if (memcmp(s, "use", 3) == 0) {
            return TOK_KW_USE;
        }
        break;
    case 4:
        if (memcmp(s, "else", 4) == 0) {
            return TOK_KW_ELSE;
        }
        if (memcmp(s, "true", 4) == 0) {
            return TOK_KW_TRUE;
        }
        if (memcmp(s, "enum", 4) == 0) {
            return TOK_KW_ENUM;
        }
        if (memcmp(s, "impl", 4) == 0) {
            return TOK_KW_IMPL;
        }
        if (memcmp(s, "type", 4) == 0) {
            return TOK_KW_TYPE;
        }
        break;
    case 5:
        if (memcmp(s, "while", 5) == 0) {
            return TOK_KW_WHILE;
        }
        if (memcmp(s, "false", 5) == 0) {
            return TOK_KW_FALSE;
        }
        if (memcmp(s, "const", 5) == 0) {
            return TOK_KW_CONST;
        }
        if (memcmp(s, "match", 5) == 0) {
            return TOK_KW_MATCH;
        }
        if (memcmp(s, "trait", 5) == 0) {
            return TOK_KW_TRAIT;
        }
        if (memcmp(s, "break", 5) == 0) {
            return TOK_KW_BREAK;
        }
        break;
    case 6:
        if (memcmp(s, "extern", 6) == 0) {
            return TOK_KW_EXTERN;
        }
        if (memcmp(s, "return", 6) == 0) {
            return TOK_KW_RETURN;
        }
        if (memcmp(s, "struct", 6) == 0) {
            return TOK_KW_STRUCT;
        }
        if (memcmp(s, "static", 6) == 0) {
            return TOK_KW_STATIC;
        }
        if (memcmp(s, "unsafe", 6) == 0) {
            return TOK_KW_UNSAFE;
        }
        break;
    case 8:
        if (memcmp(s, "comptime", 8) == 0) {
            return TOK_KW_COMPTIME;
        }
        if (memcmp(s, "continue", 8) == 0) {
            return TOK_KW_CONTINUE;
        }
        break;
    default:
        break;
    }
    return TOK_IDENT;
}

static void skip_ws_and_comments(Lexer *lexer) {
    while (lexer->pos < lexer->len) {
        char c = lexer->src[lexer->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            lexer->pos++;
            continue;
        }
        if (c == '/' && lexer->pos + 1 < lexer->len &&
            lexer->src[lexer->pos + 1] == '/') {
            lexer->pos += 2;
            while (lexer->pos < lexer->len && lexer->src[lexer->pos] != '\n') {
                lexer->pos++;
            }
            continue;
        }
        break;
    }
}

static Token lex_ident_or_keyword(Lexer *lexer) {
    size_t start = lexer->pos;
    lexer->pos++;
    while (lexer->pos < lexer->len &&
           is_ident_continue(lexer->src[lexer->pos])) {
        lexer->pos++;
    }
    size_t tok_len = lexer->pos - start;
    TokenKind kind = classify_keyword(lexer->src + start, tok_len);
    Token tok = make_token(kind, lexer->file_id, start, lexer->pos);
    if (lexer->interner != NULL) {
        tok.sym = interner_intern(lexer->interner, lexer->src + start, tok_len);
    }
    return tok;
}

static Token lex_int(Lexer *lexer) {
    size_t start = lexer->pos;
    uint64_t val = 0;
    uint64_t base = 10;
    bool overflow = false;

    if (lexer->src[lexer->pos] == '0' && lexer->pos + 1 < lexer->len) {
        char p = lexer->src[lexer->pos + 1];
        if (p == 'x' || p == 'X') {
            base = 16;
            lexer->pos += 2;
        } else if (p == 'b' || p == 'B') {
            base = 2;
            lexer->pos += 2;
        }
    }

    size_t digits = 0;
    while (lexer->pos < lexer->len) {
        char c = lexer->src[lexer->pos];
        if (c == '_' && (digits > 0 || base != 10)) {
            lexer->pos++;
            continue;
        }
        uint64_t digit = 0;
        if (c >= '0' && c <= '9') {
            digit = (uint64_t)(c - '0');
        } else if (base == 16 && c >= 'a' && c <= 'f') {
            digit = (uint64_t)(10 + (c - 'a'));
        } else if (base == 16 && c >= 'A' && c <= 'F') {
            digit = (uint64_t)(10 + (c - 'A'));
        } else {
            break;
        }
        if (digit >= base) {
            break;
        }
        digits++;
        if (!overflow) {
            if (val > (UINT64_MAX - digit) / base) {
                overflow = true;
            } else {
                val = val * base + digit;
            }
        }
        lexer->pos++;
    }

    if (base != 10 && digits == 0) {
        Span span = span_make(lexer->file_id, (uint32_t)start,
                              (uint32_t)(lexer->pos - start));
        diag_error(lexer->diags, "E0104", span,
                   "expected digits after integer base prefix");
        return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
    }

    if (overflow) {
        Span span =
            span_make(lexer->file_id, (uint32_t)start, (uint32_t)(lexer->pos - start));
        diag_error(lexer->diags, "E0104", span, "integer literal overflow");
        return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
    }

    Token tok = make_token(TOK_INT_LIT, lexer->file_id, start, lexer->pos);
    tok.int_val = val;
    return tok;
}

static Token lex_string(Lexer *lexer) {
    size_t start = lexer->pos;
    lexer->pos++; /* consume opening '"' */

    /* Pass 1: find end of literal and validate escapes. */
    size_t scan = lexer->pos;
    bool terminated = false;
    bool had_invalid_escape = false;
    size_t decoded_len = 0;

    while (scan < lexer->len) {
        char c = lexer->src[scan];
        if (c == '"') {
            terminated = true;
            break;
        }
        if (c == '\n' || c == '\r') {
            break;
        }
        if (c == '\\') {
            if (scan + 1 >= lexer->len || lexer->src[scan + 1] == '\n' ||
                lexer->src[scan + 1] == '\r') {
                scan++;
                break;
            }
            char esc = lexer->src[scan + 1];
            switch (esc) {
            case 'n':
            case 't':
            case 'r':
            case '\\':
            case '"':
            case '0':
                break;
            default: {
                Span esc_span = span_make(lexer->file_id, (uint32_t)scan, 2);
                diag_error(lexer->diags, "E0103", esc_span,
                           "invalid escape sequence '\\%c'", esc);
                had_invalid_escape = true;
                break;
            }
            }
            scan += 2;
            decoded_len++;
        } else {
            scan++;
            decoded_len++;
        }
    }

    if (!terminated) {
        lexer->pos = scan;
        Span span = span_make(lexer->file_id, (uint32_t)start,
                              (uint32_t)(lexer->pos - start));
        diag_error(lexer->diags, "E0102", span, "unterminated string literal");
        return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
    }

    size_t content_start = lexer->pos;
    size_t content_end = scan;
    lexer->pos = scan + 1; /* consume closing '"' */

    if (had_invalid_escape) {
        return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
    }

    char stack_buf[256];
    char *buf = stack_buf;
    if (decoded_len > sizeof(stack_buf)) {
        buf = arena_alloc_aligned(lexer->arena, decoded_len, 1);
        if (buf == NULL) {
            return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
        }
    }

    size_t out_idx = 0;
    for (size_t i = content_start; i < content_end; i++) {
        char c = lexer->src[i];
        if (c == '\\') {
            char esc = lexer->src[++i];
            switch (esc) {
            case 'n':
                buf[out_idx++] = '\n';
                break;
            case 't':
                buf[out_idx++] = '\t';
                break;
            case 'r':
                buf[out_idx++] = '\r';
                break;
            case '\\':
                buf[out_idx++] = '\\';
                break;
            case '"':
                buf[out_idx++] = '"';
                break;
            case '0':
                buf[out_idx++] = '\0';
                break;
            default:
                buf[out_idx++] = esc;
                break;
            }
        } else {
            buf[out_idx++] = c;
        }
    }

    Token tok = make_token(TOK_STR_LIT, lexer->file_id, start, lexer->pos);
    if (lexer->interner != NULL) {
        tok.sym = interner_intern(lexer->interner, buf, out_idx);
    }
    return tok;
}

void lexer_init(Lexer *lexer, FileId file_id, const SourceMap *sm, Arena *arena,
                Interner *interner, DiagBag *diags) {
    if (lexer == NULL) {
        return;
    }
    const SourceFile *file = source_map_get(sm, file_id);
    lexer->file_id = file_id;
    lexer->src = file != NULL ? file->src : "";
    lexer->len = file != NULL ? file->len : 0;
    lexer->pos = 0;
    lexer->arena = arena;
    lexer->interner = interner;
    lexer->diags = diags;
}

Token lexer_next(Lexer *lexer) {
    if (lexer == NULL) {
        return make_token(TOK_EOF, FILE_ID_INVALID, 0, 0);
    }

    skip_ws_and_comments(lexer);

    if (lexer->pos >= lexer->len) {
        return make_token(TOK_EOF, lexer->file_id, lexer->len, lexer->len);
    }

    size_t start = lexer->pos;
    char c = lexer->src[start];
    char next = (start + 1 < lexer->len) ? lexer->src[start + 1] : '\0';

    if (is_ident_start(c)) {
        return lex_ident_or_keyword(lexer);
    }
    if (is_digit(c)) {
        return lex_int(lexer);
    }
    if (c == '"') {
        return lex_string(lexer);
    }
    if (c == '\'' && is_ident_start(next)) {
        lexer->pos += 2;
        while (lexer->pos < lexer->len &&
               is_ident_continue(lexer->src[lexer->pos])) {
            lexer->pos++;
        }
        Token tok = make_token(TOK_LIFETIME, lexer->file_id, start, lexer->pos);
        if (lexer->interner != NULL) {
            tok.sym = interner_intern(lexer->interner, lexer->src + start,
                                      lexer->pos - start);
        }
        return tok;
    }

    lexer->pos++;
    switch (c) {
    case '(':
        return make_token(TOK_LPAREN, lexer->file_id, start, lexer->pos);
    case ')':
        return make_token(TOK_RPAREN, lexer->file_id, start, lexer->pos);
    case '{':
        return make_token(TOK_LBRACE, lexer->file_id, start, lexer->pos);
    case '}':
        return make_token(TOK_RBRACE, lexer->file_id, start, lexer->pos);
    case '[':
        return make_token(TOK_LBRACKET, lexer->file_id, start, lexer->pos);
    case ']':
        return make_token(TOK_RBRACKET, lexer->file_id, start, lexer->pos);
    case ',':
        return make_token(TOK_COMMA, lexer->file_id, start, lexer->pos);
    case '.':
        if (next == '.') {
            lexer->pos++;
            return make_token(TOK_DOT_DOT, lexer->file_id, start, lexer->pos);
        }
        return make_token(TOK_DOT, lexer->file_id, start, lexer->pos);
    case ':':
        if (next == ':') {
            lexer->pos++;
            return make_token(TOK_COLON_COLON, lexer->file_id, start,
                              lexer->pos);
        }
        return make_token(TOK_COLON, lexer->file_id, start, lexer->pos);
    case ';':
        return make_token(TOK_SEMI, lexer->file_id, start, lexer->pos);
    case '?':
        return make_token(TOK_QUESTION, lexer->file_id, start, lexer->pos);
    case '+':
        return make_token(TOK_PLUS, lexer->file_id, start, lexer->pos);
    case '*':
        return make_token(TOK_STAR, lexer->file_id, start, lexer->pos);
    case '/':
        return make_token(TOK_SLASH, lexer->file_id, start, lexer->pos);
    case '%':
        return make_token(TOK_PERCENT, lexer->file_id, start, lexer->pos);
    case '-':
        if (next == '>') {
            lexer->pos++;
            return make_token(TOK_ARROW, lexer->file_id, start, lexer->pos);
        }
        return make_token(TOK_MINUS, lexer->file_id, start, lexer->pos);
    case '=':
        if (next == '=') {
            lexer->pos++;
            return make_token(TOK_EQ_EQ, lexer->file_id, start, lexer->pos);
        }
        if (next == '>') {
            lexer->pos++;
            return make_token(TOK_FAT_ARROW, lexer->file_id, start, lexer->pos);
        }
        return make_token(TOK_EQ, lexer->file_id, start, lexer->pos);
    case '!':
        if (next == '=') {
            lexer->pos++;
            return make_token(TOK_BANG_EQ, lexer->file_id, start, lexer->pos);
        }
        return make_token(TOK_BANG, lexer->file_id, start, lexer->pos);
    case '<':
        if (next == '=') {
            lexer->pos++;
            return make_token(TOK_LT_EQ, lexer->file_id, start, lexer->pos);
        }
        if (next == '<') {
            lexer->pos++;
            return make_token(TOK_SHL, lexer->file_id, start, lexer->pos);
        }
        return make_token(TOK_LT, lexer->file_id, start, lexer->pos);
    case '>':
        if (next == '=') {
            lexer->pos++;
            return make_token(TOK_GT_EQ, lexer->file_id, start, lexer->pos);
        }
        if (next == '>') {
            lexer->pos++;
            return make_token(TOK_SHR, lexer->file_id, start, lexer->pos);
        }
        return make_token(TOK_GT, lexer->file_id, start, lexer->pos);
    case '&':
        if (next == '&') {
            lexer->pos++;
            return make_token(TOK_AMP_AMP, lexer->file_id, start, lexer->pos);
        }
        return make_token(TOK_AMP, lexer->file_id, start, lexer->pos);
    case '|':
        if (next == '|') {
            lexer->pos++;
            return make_token(TOK_PIPE_PIPE, lexer->file_id, start, lexer->pos);
        }
        return make_token(TOK_PIPE, lexer->file_id, start, lexer->pos);
    case '^':
        return make_token(TOK_CARET, lexer->file_id, start, lexer->pos);
    case '~':
        return make_token(TOK_TILDE, lexer->file_id, start, lexer->pos);
    default:
        break;
    }

    Span err_span = span_make(lexer->file_id, (uint32_t)start, 1);
    if ((unsigned char)c >= 0x20 && (unsigned char)c < 0x7f) {
        diag_error(lexer->diags, "E0101", err_span,
                   "unexpected character '%c'", c);
    } else {
        diag_error(lexer->diags, "E0101", err_span,
                   "unexpected byte 0x%02x", (unsigned char)c);
    }
    return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
}

const char *token_kind_name(TokenKind kind) {
    switch (kind) {
    case TOK_EOF:
        return "EOF";
    case TOK_ERROR:
        return "ERROR";
    case TOK_IDENT:
        return "identifier";
    case TOK_LIFETIME:
        return "lifetime";
    case TOK_INT_LIT:
        return "integer literal";
    case TOK_STR_LIT:
        return "string literal";
    case TOK_KW_FN:
        return "'fn'";
    case TOK_KW_EXTERN:
        return "'extern'";
    case TOK_KW_LET:
        return "'let'";
    case TOK_KW_VAR:
        return "'var'";
    case TOK_KW_IF:
        return "'if'";
    case TOK_KW_ELSE:
        return "'else'";
    case TOK_KW_WHILE:
        return "'while'";
    case TOK_KW_BREAK:
        return "'break'";
    case TOK_KW_CONTINUE:
        return "'continue'";
    case TOK_KW_IN:
        return "'in'";
    case TOK_KW_RETURN:
        return "'return'";
    case TOK_KW_TRUE:
        return "'true'";
    case TOK_KW_FALSE:
        return "'false'";
    case TOK_KW_CONST:
        return "'const'";
    case TOK_KW_STATIC:
        return "'static'";
    case TOK_KW_AS:
        return "'as'";
    case TOK_KW_MUT:
        return "'mut'";
    case TOK_KW_STRUCT:
        return "'struct'";
    case TOK_KW_ENUM:
        return "'enum'";
    case TOK_KW_IMPL:
        return "'impl'";
    case TOK_KW_TRAIT:
        return "'trait'";
    case TOK_KW_FOR:
        return "'for'";
    case TOK_KW_DYN:
        return "'dyn'";
    case TOK_COLON_COLON:
        return "'::'";
    case TOK_DOT:
        return "'.'";
    case TOK_DOT_DOT:
        return "'..'";
    case TOK_AMP:
        return "'&'";
    case TOK_KW_MATCH:
        return "'match'";
    case TOK_KW_COMPTIME:
        return "'comptime'";
    case TOK_KW_TYPE:
        return "'type'";
    case TOK_KW_UNSAFE:
        return "'unsafe'";
    case TOK_KW_MOD:
        return "'mod'";
    case TOK_KW_PUB:
        return "'pub'";
    case TOK_KW_USE:
        return "'use'";
    case TOK_FAT_ARROW:
        return "'=>'";
    case TOK_QUESTION:
        return "'?'";
    case TOK_LPAREN:
        return "'('";
    case TOK_RPAREN:
        return "')'";
    case TOK_LBRACE:
        return "'{'";
    case TOK_RBRACE:
        return "'}'";
    case TOK_LBRACKET:
        return "'['";
    case TOK_RBRACKET:
        return "']'";
    case TOK_COMMA:
        return "','";
    case TOK_COLON:
        return "':'";
    case TOK_SEMI:
        return "';'";
    case TOK_ARROW:
        return "'->'";
    case TOK_PLUS:
        return "'+'";
    case TOK_MINUS:
        return "'-'";
    case TOK_STAR:
        return "'*'";
    case TOK_SLASH:
        return "'/'";
    case TOK_PERCENT:
        return "'%'";
    case TOK_BANG:
        return "'!'";
    case TOK_TILDE:
        return "'~'";
    case TOK_PIPE:
        return "'|'";
    case TOK_CARET:
        return "'^'";
    case TOK_SHL:
        return "'<<'";
    case TOK_SHR:
        return "'>>'";
    case TOK_EQ:
        return "'='";
    case TOK_EQ_EQ:
        return "'=='";
    case TOK_BANG_EQ:
        return "'!='";
    case TOK_LT:
        return "'<'";
    case TOK_LT_EQ:
        return "'<='";
    case TOK_GT:
        return "'>'";
    case TOK_GT_EQ:
        return "'>='";
    case TOK_AMP_AMP:
        return "'&&'";
    case TOK_PIPE_PIPE:
        return "'||'";
    }
    return "<unknown>";
}
