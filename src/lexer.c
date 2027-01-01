#include "ward/lexer.h"

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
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

static int hex_digit_val(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

static Token make_token(TokenKind kind, FileId file_id, size_t start,
                        size_t end) {
    Token tok;
    tok.kind = kind;
    tok.span = span_make(file_id, (uint32_t)start, (uint32_t)(end - start));
    tok.sym = SYM_INVALID;
    tok.int_val = 0;
    tok.float_val = 0.0;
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

static bool skip_ws_and_comments(Lexer *lexer, Token *out_err) {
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
        if (c == '/' && lexer->pos + 1 < lexer->len &&
            lexer->src[lexer->pos + 1] == '*') {
            size_t start = lexer->pos;
            lexer->pos += 2;
            bool closed = false;
            while (lexer->pos + 1 < lexer->len) {
                if (lexer->src[lexer->pos] == '*' &&
                    lexer->src[lexer->pos + 1] == '/') {
                    lexer->pos += 2;
                    closed = true;
                    break;
                }
                lexer->pos++;
            }
            if (!closed) {
                lexer->pos = lexer->len;
                Span span = span_make(lexer->file_id, (uint32_t)start, 2);
                diag_error(lexer->diags, "E0102", span,
                           "unterminated block comment");
                if (out_err != NULL) {
                    *out_err = make_token(TOK_ERROR, lexer->file_id, start,
                                          lexer->pos);
                }
                return false;
            }
            continue;
        }
        break;
    }
    return true;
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

static Token lex_number(Lexer *lexer) {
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

    if (base == 10) {
        bool is_float = false;
        if (lexer->pos < lexer->len && lexer->src[lexer->pos] == '.' &&
            lexer->pos + 1 < lexer->len &&
            is_digit(lexer->src[lexer->pos + 1])) {
            is_float = true;
            lexer->pos++; /* consume '.' */
            while (lexer->pos < lexer->len &&
                   (is_digit(lexer->src[lexer->pos]) ||
                    lexer->src[lexer->pos] == '_')) {
                lexer->pos++;
            }
        }
        if (lexer->pos < lexer->len &&
            (lexer->src[lexer->pos] == 'e' || lexer->src[lexer->pos] == 'E')) {
            is_float = true;
            lexer->pos++;
            if (lexer->pos < lexer->len &&
                (lexer->src[lexer->pos] == '+' ||
                 lexer->src[lexer->pos] == '-')) {
                lexer->pos++;
            }
            size_t exp_digits = 0;
            while (lexer->pos < lexer->len) {
                char ec = lexer->src[lexer->pos];
                if (is_digit(ec)) {
                    exp_digits++;
                    lexer->pos++;
                } else if (ec == '_' && exp_digits > 0) {
                    lexer->pos++;
                } else {
                    break;
                }
            }
            if (exp_digits == 0) {
                Span span = span_make(lexer->file_id, (uint32_t)start,
                                      (uint32_t)(lexer->pos - start));
                diag_error(lexer->diags, "E0104", span,
                           "expected digits in floating-point exponent");
                return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
            }
        }
        if (is_float) {
            size_t raw_len = lexer->pos - start;
            char stack_buf[256];
            char *buf = stack_buf;
            if (raw_len + 1 > sizeof(stack_buf)) {
                buf = arena_alloc_aligned(lexer->arena, raw_len + 1, 1);
                if (buf == NULL) {
                    return make_token(TOK_ERROR, lexer->file_id, start,
                                      lexer->pos);
                }
            }
            size_t out_len = 0;
            for (size_t i = start; i < lexer->pos; i++) {
                if (lexer->src[i] != '_') {
                    buf[out_len++] = lexer->src[i];
                }
            }
            buf[out_len] = '\0';
            errno = 0;
            char *endp = NULL;
            double dv = strtod(buf, &endp);
            if (endp != buf + out_len ||
                (errno == ERANGE && (dv == HUGE_VAL || dv == -HUGE_VAL))) {
                Span span = span_make(lexer->file_id, (uint32_t)start,
                                      (uint32_t)(lexer->pos - start));
                diag_error(lexer->diags, "E0104", span,
                           "floating-point literal overflow");
                return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
            }
            Token tok =
                make_token(TOK_FLOAT_LIT, lexer->file_id, start, lexer->pos);
            tok.float_val = dv;
            return tok;
        }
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

static bool decode_escape(Lexer *lexer, size_t *io_pos, uint32_t *out_val) {
    size_t esc_start = *io_pos;
    if (esc_start + 1 >= lexer->len) {
        return false;
    }
    char esc = lexer->src[esc_start + 1];
    switch (esc) {
    case 'n':
        *out_val = (uint32_t)'\n';
        *io_pos = esc_start + 2;
        return true;
    case 't':
        *out_val = (uint32_t)'\t';
        *io_pos = esc_start + 2;
        return true;
    case 'r':
        *out_val = (uint32_t)'\r';
        *io_pos = esc_start + 2;
        return true;
    case '\\':
        *out_val = (uint32_t)'\\';
        *io_pos = esc_start + 2;
        return true;
    case '"':
        *out_val = (uint32_t)'"';
        *io_pos = esc_start + 2;
        return true;
    case '\'':
        *out_val = (uint32_t)'\'';
        *io_pos = esc_start + 2;
        return true;
    case '0':
        *out_val = 0u;
        *io_pos = esc_start + 2;
        return true;
    case 'x': {
        if (esc_start + 3 < lexer->len) {
            int h1 = hex_digit_val(lexer->src[esc_start + 2]);
            int h2 = hex_digit_val(lexer->src[esc_start + 3]);
            if (h1 >= 0 && h2 >= 0) {
                *out_val = (uint32_t)((h1 << 4) | h2);
                *io_pos = esc_start + 4;
                return true;
            }
        }
        Span esc_span = span_make(lexer->file_id, (uint32_t)esc_start, 2);
        diag_error(lexer->diags, "E0103", esc_span,
                   "invalid hex escape sequence '\\x'");
        *io_pos = esc_start + 2;
        return false;
    }
    default: {
        Span esc_span = span_make(lexer->file_id, (uint32_t)esc_start, 2);
        diag_error(lexer->diags, "E0103", esc_span,
                   "invalid escape sequence '\\%c'", esc);
        *io_pos = esc_start + 2;
        return false;
    }
    }
}

static bool decode_utf8_scalar(const char *s, size_t len, size_t *io_pos,
                               uint32_t *out_cp) {
    size_t p = *io_pos;
    unsigned char b0 = (unsigned char)s[p];
    if (b0 < 0x80u) {
        *out_cp = b0;
        *io_pos = p + 1;
        return true;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (p + 1 >= len) {
            return false;
        }
        unsigned char b1 = (unsigned char)s[p + 1];
        if ((b1 & 0xC0u) != 0x80u) {
            return false;
        }
        uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
        if (cp < 0x80u) {
            return false;
        }
        *out_cp = cp;
        *io_pos = p + 2;
        return true;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (p + 2 >= len) {
            return false;
        }
        unsigned char b1 = (unsigned char)s[p + 1];
        unsigned char b2 = (unsigned char)s[p + 2];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
            return false;
        }
        uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                      ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return false;
        }
        *out_cp = cp;
        *io_pos = p + 3;
        return true;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (p + 3 >= len) {
            return false;
        }
        unsigned char b1 = (unsigned char)s[p + 1];
        unsigned char b2 = (unsigned char)s[p + 2];
        unsigned char b3 = (unsigned char)s[p + 3];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u ||
            (b3 & 0xC0u) != 0x80u) {
            return false;
        }
        uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) |
                      ((uint32_t)(b1 & 0x3Fu) << 12) |
                      ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) {
            return false;
        }
        *out_cp = cp;
        *io_pos = p + 4;
        return true;
    }
    return false;
}

static Token lex_char_or_byte(Lexer *lexer, bool is_byte) {
    size_t start = lexer->pos;
    lexer->pos += is_byte ? 2 : 1; /* consume b' or ' */

    if (lexer->pos >= lexer->len || lexer->src[lexer->pos] == '\n' ||
        lexer->src[lexer->pos] == '\r') {
        Span span = span_make(lexer->file_id, (uint32_t)start,
                              (uint32_t)(lexer->pos - start));
        diag_error(lexer->diags, "E0102", span,
                   is_byte ? "unterminated byte literal"
                           : "unterminated character literal");
        return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
    }

    if (lexer->src[lexer->pos] == '\'') {
        lexer->pos++;
        Span span = span_make(lexer->file_id, (uint32_t)start,
                              (uint32_t)(lexer->pos - start));
        diag_error(lexer->diags, "E0104", span,
                   is_byte ? "empty byte literal" : "empty character literal");
        return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
    }

    uint32_t val = 0;
    bool ok = true;
    if (lexer->src[lexer->pos] == '\\') {
        if (lexer->pos + 1 >= lexer->len ||
            lexer->src[lexer->pos + 1] == '\n' ||
            lexer->src[lexer->pos + 1] == '\r') {
            lexer->pos++;
            Span span = span_make(lexer->file_id, (uint32_t)start,
                                  (uint32_t)(lexer->pos - start));
            diag_error(lexer->diags, "E0102", span,
                       is_byte ? "unterminated byte literal"
                               : "unterminated character literal");
            return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
        }
        ok = decode_escape(lexer, &lexer->pos, &val);
    } else if ((unsigned char)lexer->src[lexer->pos] < 0x80u) {
        val = (uint32_t)(unsigned char)lexer->src[lexer->pos++];
    } else if (is_byte) {
        Span bspan = span_make(lexer->file_id, (uint32_t)lexer->pos, 1);
        diag_error(lexer->diags, "E0103", bspan,
                   "non-ASCII character in byte literal");
        ok = false;
        while (lexer->pos < lexer->len &&
               ((unsigned char)lexer->src[lexer->pos] >= 0x80u)) {
            lexer->pos++;
        }
    } else {
        if (!decode_utf8_scalar(lexer->src, lexer->len, &lexer->pos, &val)) {
            Span uspan = span_make(lexer->file_id, (uint32_t)lexer->pos, 1);
            diag_error(lexer->diags, "E0103", uspan,
                       "invalid UTF-8 sequence in character literal");
            ok = false;
            lexer->pos++;
        }
    }

    if (lexer->pos < lexer->len && lexer->src[lexer->pos] == '\'') {
        lexer->pos++;
        if (!ok) {
            return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
        }
        Token tok = make_token(is_byte ? TOK_BYTE_LIT : TOK_CHAR_LIT,
                               lexer->file_id, start, lexer->pos);
        tok.int_val = (uint64_t)val;
        return tok;
    }

    /* Either multi-character literal or unterminated literal. */
    size_t scan = lexer->pos;
    bool found_close = false;
    while (scan < lexer->len && lexer->src[scan] != '\n' &&
           lexer->src[scan] != '\r') {
        if (lexer->src[scan] == '\\' && scan + 1 < lexer->len) {
            scan += 2;
            continue;
        }
        if (lexer->src[scan] == '\'') {
            found_close = true;
            scan++;
            break;
        }
        scan++;
    }
    lexer->pos = scan;
    if (ok) {
        Span span = span_make(lexer->file_id, (uint32_t)start,
                              (uint32_t)(lexer->pos - start));
        if (found_close) {
            diag_error(
                lexer->diags, "E0104", span,
                is_byte ? "byte literal may only contain one byte"
                        : "character literal may only contain one character");
        } else {
            diag_error(lexer->diags, "E0102", span,
                       is_byte ? "unterminated byte literal"
                               : "unterminated character literal");
        }
    }
    return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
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
            case '\'':
            case '0':
                scan += 2;
                decoded_len++;
                break;
            case 'x':
                if (scan + 3 < lexer->len &&
                    hex_digit_val(lexer->src[scan + 2]) >= 0 &&
                    hex_digit_val(lexer->src[scan + 3]) >= 0) {
                    scan += 4;
                    decoded_len++;
                } else {
                    Span esc_span =
                        span_make(lexer->file_id, (uint32_t)scan, 2);
                    diag_error(lexer->diags, "E0103", esc_span,
                               "invalid hex escape sequence '\\x'");
                    had_invalid_escape = true;
                    scan += 2;
                    decoded_len++;
                }
                break;
            default: {
                Span esc_span = span_make(lexer->file_id, (uint32_t)scan, 2);
                diag_error(lexer->diags, "E0103", esc_span,
                           "invalid escape sequence '\\%c'", esc);
                had_invalid_escape = true;
                scan += 2;
                decoded_len++;
                break;
            }
            }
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
            case '\'':
                buf[out_idx++] = '\'';
                break;
            case '0':
                buf[out_idx++] = '\0';
                break;
            case 'x': {
                int h1 = hex_digit_val(lexer->src[i + 1]);
                int h2 = hex_digit_val(lexer->src[i + 2]);
                buf[out_idx++] = (char)((h1 << 4) | h2);
                i += 2;
                break;
            }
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

    Token err_tok;
    if (!skip_ws_and_comments(lexer, &err_tok)) {
        return err_tok;
    }

    if (lexer->pos >= lexer->len) {
        return make_token(TOK_EOF, lexer->file_id, lexer->len, lexer->len);
    }

    size_t start = lexer->pos;
    char c = lexer->src[start];
    char next = (start + 1 < lexer->len) ? lexer->src[start + 1] : '\0';

    if (c == 'b' && next == '\'') {
        return lex_char_or_byte(lexer, true);
    }
    if (is_ident_start(c)) {
        return lex_ident_or_keyword(lexer);
    }
    if (is_digit(c)) {
        return lex_number(lexer);
    }
    if (c == '"') {
        return lex_string(lexer);
    }
    if (c == '\'') {
        char next2 = (start + 2 < lexer->len) ? lexer->src[start + 2] : '\0';
        if (is_ident_start(next) && next2 != '\'') {
            size_t scan = start + 2;
            while (scan < lexer->len && is_ident_continue(lexer->src[scan])) {
                scan++;
            }
            if (scan < lexer->len && lexer->src[scan] == '\'') {
                lexer->pos = scan + 1;
                Span span = span_make(lexer->file_id, (uint32_t)start,
                                      (uint32_t)(lexer->pos - start));
                diag_error(lexer->diags, "E0104", span,
                           "character literal may only contain one character");
                return make_token(TOK_ERROR, lexer->file_id, start, lexer->pos);
            }
            lexer->pos = scan;
            Token tok =
                make_token(TOK_LIFETIME, lexer->file_id, start, lexer->pos);
            if (lexer->interner != NULL) {
                tok.sym = interner_intern(lexer->interner, lexer->src + start,
                                          lexer->pos - start);
            }
            return tok;
        }
        return lex_char_or_byte(lexer, false);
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
    case TOK_FLOAT_LIT:
        return "float literal";
    case TOK_CHAR_LIT:
        return "character literal";
    case TOK_BYTE_LIT:
        return "byte literal";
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
