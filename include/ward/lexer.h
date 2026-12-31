#ifndef WARD_LEXER_H
#define WARD_LEXER_H

#include "ward/arena.h"
#include "ward/diag.h"
#include "ward/intern.h"

#include <stddef.h>
#include <stdint.h>

typedef enum TokenKind {
    /* Special */
    TOK_EOF = 0,
    TOK_ERROR,

    /* Identifiers & literals */
    TOK_IDENT,
    TOK_LIFETIME, /* 'a, 'static, etc. */
    TOK_INT_LIT,
    TOK_FLOAT_LIT,
    TOK_CHAR_LIT,
    TOK_BYTE_LIT,
    TOK_STR_LIT,

    /* Keywords (note: no `null` keyword in Ward) */
    TOK_KW_FN,
    TOK_KW_EXTERN,
    TOK_KW_LET,
    TOK_KW_VAR,
    TOK_KW_IF,
    TOK_KW_ELSE,
    TOK_KW_WHILE,
    TOK_KW_BREAK,
    TOK_KW_CONTINUE,
    TOK_KW_IN,
    TOK_KW_RETURN,
    TOK_KW_TRUE,
    TOK_KW_FALSE,
    TOK_KW_CONST,
    TOK_KW_STATIC,
    TOK_KW_AS,
    TOK_KW_MUT,
    TOK_KW_STRUCT,
    TOK_KW_ENUM,
    TOK_KW_IMPL,
    TOK_KW_TRAIT,
    TOK_KW_FOR,
    TOK_KW_DYN,
    TOK_KW_MATCH,
    TOK_KW_COMPTIME,
    TOK_KW_TYPE,
    TOK_KW_UNSAFE,
    TOK_KW_MOD,
    TOK_KW_PUB,
    TOK_KW_USE,

    /* Punctuation & delimiters */
    TOK_LPAREN,      /* ( */
    TOK_RPAREN,      /* ) */
    TOK_LBRACE,      /* { */
    TOK_RBRACE,      /* } */
    TOK_LBRACKET,    /* [ */
    TOK_RBRACKET,    /* ] */
    TOK_COMMA,       /* , */
    TOK_COLON,       /* : */
    TOK_COLON_COLON, /* :: */
    TOK_DOT,         /* . */
    TOK_DOT_DOT,     /* .. */
    TOK_SEMI,        /* ; */
    TOK_ARROW,       /* -> */
    TOK_FAT_ARROW,   /* => */
    TOK_QUESTION,    /* ? */

    /* Operators */
    TOK_PLUS,      /* + */
    TOK_MINUS,     /* - */
    TOK_STAR,      /* * */
    TOK_SLASH,     /* / */
    TOK_PERCENT,   /* % */
    TOK_BANG,      /* ! */
    TOK_TILDE,     /* ~ */
    TOK_AMP,       /* & */
    TOK_PIPE,      /* | */
    TOK_CARET,     /* ^ */
    TOK_SHL,       /* << */
    TOK_SHR,       /* >> */
    TOK_EQ,        /* = */
    TOK_EQ_EQ,     /* == */
    TOK_BANG_EQ,   /* != */
    TOK_LT,        /* < */
    TOK_LT_EQ,     /* <= */
    TOK_GT,        /* > */
    TOK_GT_EQ,     /* >= */
    TOK_AMP_AMP,   /* && */
    TOK_PIPE_PIPE  /* || */
} TokenKind;

typedef struct Token {
    TokenKind kind;
    Span span;
    SymId sym;        /* Interned text for TOK_IDENT, keywords, and unescaped TOK_STR_LIT */
    uint64_t int_val; /* Parsed integer / char / byte value */
    double float_val; /* Parsed floating-point value for TOK_FLOAT_LIT */
} Token;

typedef struct Lexer {
    FileId file_id;
    const char *src;
    size_t len;
    size_t pos;
    Arena *arena;
    Interner *interner;
    DiagBag *diags;
} Lexer;

void lexer_init(Lexer *lexer, FileId file_id, const SourceMap *sm, Arena *arena,
                Interner *interner, DiagBag *diags);
Token lexer_next(Lexer *lexer);
const char *token_kind_name(TokenKind kind);

#endif /* WARD_LEXER_H */
