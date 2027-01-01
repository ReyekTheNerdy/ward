#include "test_harness.h"
#include "ward/arena.h"
#include "ward/diag.h"
#include "ward/intern.h"
#include "ward/lexer.h"

#include <string.h>

typedef struct LexFixture {
    Arena arena;
    Interner interner;
    SourceMap sm;
    DiagBag diags;
    FileId fid;
    Lexer lexer;
} LexFixture;

static void fixture_init(LexFixture *fx, const char *src) {
    arena_init(&fx->arena, 0);
    interner_init(&fx->interner, &fx->arena, 64);
    source_map_init(&fx->sm, &fx->arena);
    diag_bag_init(&fx->diags, &fx->arena);
    fx->fid = source_map_add(&fx->sm, "test.wd", src, strlen(src));
    lexer_init(&fx->lexer, fx->fid, &fx->sm, &fx->arena, &fx->interner,
               &fx->diags);
}

static void fixture_free(LexFixture *fx) {
    arena_free_all(&fx->arena);
}

TEST(test_lex_keywords_and_identifiers) {
    LexFixture fx;
    fixture_init(&fx,
                 "fn extern let var if else while return true false const mut "
                 "i32 u8 bool null _foo bar123 _foo");

    const TokenKind expected_kw[] = {
        TOK_KW_FN,   TOK_KW_EXTERN, TOK_KW_LET,   TOK_KW_VAR,
        TOK_KW_IF,   TOK_KW_ELSE,   TOK_KW_WHILE, TOK_KW_RETURN,
        TOK_KW_TRUE, TOK_KW_FALSE,  TOK_KW_CONST, TOK_KW_MUT,
    };
    size_t nkw = sizeof(expected_kw) / sizeof(expected_kw[0]);

    for (size_t i = 0; i < nkw; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected_kw[i]);
        ASSERT_NE(t.sym, SYM_INVALID);
    }

    const char *expected_idents[] = {"i32", "u8", "bool", "null", "_foo",
                                     "bar123"};
    SymId foo_sym = SYM_INVALID;
    for (size_t i = 0; i < 6; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, TOK_IDENT);
        ASSERT_STREQ(interner_cstr(&fx.interner, t.sym), expected_idents[i]);
        if (i == 4) {
            foo_sym = t.sym;
        }
    }

    /* Second occurrence of `_foo` must share the exact same SymId. */
    Token foo2 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(foo2.kind, TOK_IDENT);
    ASSERT_EQ_UINT(foo2.sym, foo_sym);

    Token eof = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(eof.kind, TOK_EOF);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_operators_and_punctuation) {
    LexFixture fx;
    fixture_init(&fx, "(){},:;->+-*/! == != < <= > >= && ||");

    const TokenKind expected[] = {
        TOK_LPAREN,    TOK_RPAREN, TOK_LBRACE,  TOK_RBRACE, TOK_COMMA,
        TOK_COLON,     TOK_SEMI,   TOK_ARROW,   TOK_PLUS,   TOK_MINUS,
        TOK_STAR,      TOK_SLASH,  TOK_BANG,    TOK_EQ_EQ,  TOK_BANG_EQ,
        TOK_LT,        TOK_LT_EQ,  TOK_GT,      TOK_GT_EQ,  TOK_AMP_AMP,
        TOK_PIPE_PIPE, TOK_EOF,
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);

    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected[i]);
    }

    /* Separate `=` vs `==` and `-` vs `->`. */
    fixture_free(&fx);
    fixture_init(&fx, "x = 1 - 2 -> i32");

    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_IDENT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EQ);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_INT_LIT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_MINUS);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_INT_LIT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_ARROW);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_IDENT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_integers_and_spans) {
    LexFixture fx;
    const char *src = "let x = 0;\nlet y = 42;\nlet z = 123456789;";
    fixture_init(&fx, src);

    Token t_let = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t_let.kind, TOK_KW_LET);
    ASSERT_EQ_UINT(t_let.span.file_id, fx.fid);
    ASSERT_EQ_UINT(t_let.span.offset, 0);
    ASSERT_EQ_UINT(t_let.span.len, 3);

    Token t_x = lexer_next(&fx.lexer);
    ASSERT_EQ_UINT(t_x.span.offset, 4);
    ASSERT_EQ_UINT(t_x.span.len, 1);

    (void)lexer_next(&fx.lexer); /* = */
    Token t_0 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t_0.kind, TOK_INT_LIT);
    ASSERT_EQ_UINT(t_0.int_val, 0);
    ASSERT_EQ_UINT(t_0.span.offset, 8);
    ASSERT_EQ_UINT(t_0.span.len, 1);
    (void)lexer_next(&fx.lexer); /* ; */

    /* Line 2: "let y = 42;" starting at offset 11 */
    (void)lexer_next(&fx.lexer); /* let */
    (void)lexer_next(&fx.lexer); /* y */
    (void)lexer_next(&fx.lexer); /* = */
    Token t_42 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t_42.kind, TOK_INT_LIT);
    ASSERT_EQ_UINT(t_42.int_val, 42);
    ASSERT_EQ_UINT(t_42.span.offset, 19);
    ASSERT_EQ_UINT(t_42.span.len, 2);

    SourceLoc loc;
    ASSERT_TRUE(source_map_loc(&fx.sm, t_42.span.file_id, t_42.span.offset,
                               &loc));
    ASSERT_EQ_UINT(loc.line, 2);
    ASSERT_EQ_UINT(loc.col, 9);

    (void)lexer_next(&fx.lexer); /* ; */
    (void)lexer_next(&fx.lexer); /* let */
    (void)lexer_next(&fx.lexer); /* z */
    (void)lexer_next(&fx.lexer); /* = */
    Token t_big = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t_big.kind, TOK_INT_LIT);
    ASSERT_EQ_UINT(t_big.int_val, 123456789ULL);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_SEMI);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_strings_and_escapes) {
    LexFixture fx;
    fixture_init(&fx, "\"Hello from Ward\" \"\" \"a\\nb\\tc\\rd\\\\e\\\"f\\0g\"");

    Token s1 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(s1.kind, TOK_STR_LIT);
    ASSERT_EQ_UINT(s1.span.offset, 0);
    ASSERT_EQ_UINT(s1.span.len, 17);
    size_t len = 0;
    const char *p1 = interner_get(&fx.interner, s1.sym, &len);
    ASSERT_EQ_SIZE(len, 15);
    ASSERT_STREQ(p1, "Hello from Ward");

    Token s2 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(s2.kind, TOK_STR_LIT);
    const char *p2 = interner_get(&fx.interner, s2.sym, &len);
    ASSERT_EQ_SIZE(len, 0);
    ASSERT_STREQ(p2, "");

    Token s3 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(s3.kind, TOK_STR_LIT);
    const char *p3 = interner_get(&fx.interner, s3.sym, &len);
    const char expected_bytes[] = {'a', '\n', 'b', '\t', 'c',  '\r', 'd',
                                   '\\', 'e', '"', 'f',  '\0', 'g'};
    ASSERT_EQ_SIZE(len, sizeof(expected_bytes));
    ASSERT_MEMEQ(p3, expected_bytes, sizeof(expected_bytes));

    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_comments_and_whitespace) {
    LexFixture fx;
    fixture_init(&fx,
                 "// leading comment\r\n"
                 "let a = 10 / 2; // trailing division check\n"
                 "return a // comment at EOF without newline");

    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_KW_LET);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_IDENT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EQ);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_INT_LIT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_SLASH);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_INT_LIT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_SEMI);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_KW_RETURN);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_IDENT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_error_unterminated_string) {
    LexFixture fx;
    fixture_init(&fx, "let s = \"unterminated\nlet x = 1;");

    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_KW_LET);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_IDENT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EQ);

    Token err_tok = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(err_tok.kind, TOK_ERROR);
    ASSERT_TRUE(diag_has_errors(&fx.diags));
    ASSERT_EQ_UINT(fx.diags.error_count, 1);
    ASSERT_STREQ(fx.diags.items[0].code, "E0102");

    /* Lexer should recover cleanly on the next line. */
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_KW_LET);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_IDENT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EQ);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_INT_LIT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_SEMI);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);

    fixture_free(&fx);

    /* Unterminated string at EOF without newline. */
    fixture_init(&fx, "\"eof_unterminated");
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_ERROR);
    ASSERT_EQ_UINT(fx.diags.error_count, 1);
    ASSERT_STREQ(fx.diags.items[0].code, "E0102");
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);
    fixture_free(&fx);
}

TEST(test_lex_error_invalid_chars_escapes_and_overflow) {
    LexFixture fx;
    fixture_init(&fx, "@ $ # \"bad\\q\" 99999999999999999999999999 ok");

    Token t1 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t1.kind, TOK_ERROR);
    ASSERT_EQ_UINT(t1.span.offset, 0);
    ASSERT_EQ_UINT(t1.span.len, 1);

    Token t2 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t2.kind, TOK_ERROR);

    Token t3 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t3.kind, TOK_ERROR);

    Token t4 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t4.kind, TOK_ERROR);

    Token t5 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t5.kind, TOK_ERROR);

    Token ok = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(ok.kind, TOK_IDENT);
    ASSERT_STREQ(interner_cstr(&fx.interner, ok.sym), "ok");
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);

    ASSERT_EQ_UINT(fx.diags.error_count, 5);
    ASSERT_STREQ(fx.diags.items[0].code, "E0101");
    ASSERT_STREQ(fx.diags.items[1].code, "E0101");
    ASSERT_STREQ(fx.diags.items[2].code, "E0101");
    ASSERT_STREQ(fx.diags.items[3].code, "E0103");
    ASSERT_STREQ(fx.diags.items[4].code, "E0104");

    fixture_free(&fx);
}

TEST(test_lex_m2_structs_enums_and_refs) {
    LexFixture fx;
    fixture_init(&fx, "struct enum impl & &mut && . : ::");

    const TokenKind expected[] = {
        TOK_KW_STRUCT, TOK_KW_ENUM, TOK_KW_IMPL,    TOK_AMP,
        TOK_AMP,       TOK_KW_MUT,  TOK_AMP_AMP,    TOK_DOT,
        TOK_COLON,     TOK_COLON_COLON, TOK_EOF,
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);
    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected[i]);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_m2_match_fat_arrow_and_question) {
    LexFixture fx;
    fixture_init(&fx, "match x => y? = == =>");

    const TokenKind expected[] = {
        TOK_KW_MATCH, TOK_IDENT,     TOK_FAT_ARROW, TOK_IDENT,
        TOK_QUESTION, TOK_EQ,        TOK_EQ_EQ,     TOK_FAT_ARROW,
        TOK_EOF,
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);
    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected[i]);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_m4_comptime_and_type_keywords) {
    LexFixture fx;
    fixture_init(&fx, "comptime type fn max(comptime T: type) -> type");

    const TokenKind expected[] = {
        TOK_KW_COMPTIME, TOK_KW_TYPE,   TOK_KW_FN,    TOK_IDENT,
        TOK_LPAREN,      TOK_KW_COMPTIME, TOK_IDENT,  TOK_COLON,
        TOK_KW_TYPE,     TOK_RPAREN,    TOK_ARROW,    TOK_KW_TYPE,
        TOK_EOF,
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);
    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected[i]);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_m5_trait_for_dyn_keywords) {
    LexFixture fx;
    fixture_init(&fx, "trait Formatter impl Formatter for Counter &dyn Formatter &mut dyn Formatter");

    const TokenKind expected[] = {
        TOK_KW_TRAIT, TOK_IDENT,  TOK_KW_IMPL, TOK_IDENT,  TOK_KW_FOR,
        TOK_IDENT,    TOK_AMP,    TOK_KW_DYN,  TOK_IDENT,  TOK_AMP,
        TOK_KW_MUT,   TOK_KW_DYN, TOK_IDENT,   TOK_EOF,
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);
    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected[i]);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_v02_bitwise_as_static_and_hex) {
    LexFixture fx;
    fixture_init(&fx,
                 "const static as & | ^ ~ << >> 0xFF 0b1010_0101 'static");

    const TokenKind expected[] = {
        TOK_KW_CONST, TOK_KW_STATIC, TOK_KW_AS,   TOK_AMP,
        TOK_PIPE,     TOK_CARET,     TOK_TILDE,   TOK_SHL,
        TOK_SHR,      TOK_INT_LIT,   TOK_INT_LIT, TOK_LIFETIME,
        TOK_EOF,
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);
    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected[i]);
        if (i == 9) {
            ASSERT_EQ_UINT(t.int_val, 0xFFULL);
        } else if (i == 10) {
            ASSERT_EQ_UINT(t.int_val, 0xA5ULL);
        } else if (i == 11) {
            ASSERT_STREQ(interner_cstr(&fx.interner, t.sym), "'static");
        }
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_v02_break_continue_in_and_dot_dot) {
    LexFixture fx;
    fixture_init(&fx, "for i in 0..10 { if i == 3 { continue; } break; } a.b");

    const TokenKind expected[] = {
        TOK_KW_FOR,      TOK_IDENT,   TOK_KW_IN,    TOK_INT_LIT, TOK_DOT_DOT,
        TOK_INT_LIT,     TOK_LBRACE,  TOK_KW_IF,    TOK_IDENT,   TOK_EQ_EQ,
        TOK_INT_LIT,     TOK_LBRACE,  TOK_KW_CONTINUE, TOK_SEMI, TOK_RBRACE,
        TOK_KW_BREAK,    TOK_SEMI,    TOK_RBRACE,   TOK_IDENT,   TOK_DOT,
        TOK_IDENT,       TOK_EOF,
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);
    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected[i]);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_v02_unsafe_keyword) {
    LexFixture fx;
    fixture_init(&fx, "unsafe fn danger() { unsafe { *p } }");

    const TokenKind expected[] = {
        TOK_KW_UNSAFE, TOK_KW_FN,  TOK_IDENT,  TOK_LPAREN, TOK_RPAREN,
        TOK_LBRACE,    TOK_KW_UNSAFE, TOK_LBRACE, TOK_STAR, TOK_IDENT,
        TOK_RBRACE,    TOK_RBRACE, TOK_EOF,
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);
    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected[i]);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_v02_mod_pub_use_keywords) {
    LexFixture fx;
    fixture_init(&fx, "mod foo; pub use foo::{A, B}; pub struct S { pub x: i32 }");

    const TokenKind expected[] = {
        TOK_KW_MOD,   TOK_IDENT,    TOK_SEMI,        TOK_KW_PUB,
        TOK_KW_USE,   TOK_IDENT,    TOK_COLON_COLON, TOK_LBRACE,
        TOK_IDENT,    TOK_COMMA,    TOK_IDENT,       TOK_RBRACE,
        TOK_SEMI,     TOK_KW_PUB,   TOK_KW_STRUCT,   TOK_IDENT,
        TOK_LBRACE,   TOK_KW_PUB,   TOK_IDENT,       TOK_COLON,
        TOK_IDENT,    TOK_RBRACE,   TOK_EOF,
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);
    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t.kind, expected[i]);
    }
    ASSERT_FALSE(diag_has_errors(&fx.diags));

    fixture_free(&fx);
}

TEST(test_lex_char_byte_float_and_lifetime_disambiguation) {
    LexFixture fx;
    fixture_init(
        &fx,
        "'a 'static 'a' '\\n' '\\'' '\\x41' '\xCE\xBB' "
        "b'a' b'\\n' b'\\x7f' b'\\0' b 0..10 3.14 1_000.25 1e5 2.5e-3");

    Token t0 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t0.kind, TOK_LIFETIME);
    ASSERT_STREQ(interner_cstr(&fx.interner, t0.sym), "'a");

    Token t1 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t1.kind, TOK_LIFETIME);
    ASSERT_STREQ(interner_cstr(&fx.interner, t1.sym), "'static");

    Token t2 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t2.kind, TOK_CHAR_LIT);
    ASSERT_EQ_UINT(t2.int_val, (uint64_t)'a');

    Token t3 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t3.kind, TOK_CHAR_LIT);
    ASSERT_EQ_UINT(t3.int_val, (uint64_t)'\n');

    Token t4 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t4.kind, TOK_CHAR_LIT);
    ASSERT_EQ_UINT(t4.int_val, (uint64_t)'\'');

    Token t5 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t5.kind, TOK_CHAR_LIT);
    ASSERT_EQ_UINT(t5.int_val, 0x41ULL);

    Token t6 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t6.kind, TOK_CHAR_LIT);
    ASSERT_EQ_UINT(t6.int_val, 0x03BBULL); /* Greek small letter lambda */

    Token t7 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t7.kind, TOK_BYTE_LIT);
    ASSERT_EQ_UINT(t7.int_val, (uint64_t)'a');

    Token t8 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t8.kind, TOK_BYTE_LIT);
    ASSERT_EQ_UINT(t8.int_val, (uint64_t)'\n');

    Token t9 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t9.kind, TOK_BYTE_LIT);
    ASSERT_EQ_UINT(t9.int_val, 0x7FULL);

    Token t10 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t10.kind, TOK_BYTE_LIT);
    ASSERT_EQ_UINT(t10.int_val, 0ULL);

    /* Bare `b` is still an identifier, and `0..10` is still range tokens. */
    Token t11 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(t11.kind, TOK_IDENT);
    ASSERT_STREQ(interner_cstr(&fx.interner, t11.sym), "b");

    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_INT_LIT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_DOT_DOT);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_INT_LIT);

    Token f1 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(f1.kind, TOK_FLOAT_LIT);
    ASSERT_TRUE(f1.float_val > 3.139 && f1.float_val < 3.141);

    Token f2 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(f2.kind, TOK_FLOAT_LIT);
    ASSERT_TRUE(f2.float_val == 1000.25);

    Token f3 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(f3.kind, TOK_FLOAT_LIT);
    ASSERT_TRUE(f3.float_val == 100000.0);

    Token f4 = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(f4.kind, TOK_FLOAT_LIT);
    ASSERT_TRUE(f4.float_val > 0.00249 && f4.float_val < 0.00251);

    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);
    ASSERT_FALSE(diag_has_errors(&fx.diags));
    fixture_free(&fx);

    /* Error cases: empty char, multi-char, non-ASCII byte, bad float exp */
    fixture_init(&fx, "'' 'ab' b'\xCE\xBB' 1e+ ok");
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_ERROR);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_ERROR);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_ERROR);
    ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_ERROR);
    Token tok_ok = lexer_next(&fx.lexer);
    ASSERT_EQ_INT(tok_ok.kind, TOK_IDENT);
    ASSERT_STREQ(interner_cstr(&fx.interner, tok_ok.sym), "ok");
    ASSERT_EQ_UINT(fx.diags.error_count, 4);
    ASSERT_STREQ(fx.diags.items[0].code, "E0104");
    ASSERT_STREQ(fx.diags.items[1].code, "E0104");
    ASSERT_STREQ(fx.diags.items[2].code, "E0103");
    ASSERT_STREQ(fx.diags.items[3].code, "E0104");
    fixture_free(&fx);
}

TEST(test_lex_block_comments_non_nesting) {
    /* Inline, empty, multi-line, extra stars, interaction with //, and spans */
    {
        const char *src =
            "/* leading\n"
            " * multi-line comment\n"
            " */\n"
            "let/*sep*/x = /**/ 10 /***/ / /* * / */ 2;\n"
            "// /* block start inside line comment\n"
            "let y = /* // line comment inside block\n"
            "*/ 3;\n";
        LexFixture fx;
        fixture_init(&fx, src);

        Token t_let = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t_let.kind, TOK_KW_LET);
        SourceLoc loc;
        ASSERT_TRUE(source_map_loc(&fx.sm, t_let.span.file_id,
                                   t_let.span.offset, &loc));
        ASSERT_EQ_UINT(loc.line, 4);
        ASSERT_EQ_UINT(loc.col, 1);

        Token t_x = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t_x.kind, TOK_IDENT);
        ASSERT_STREQ(interner_cstr(&fx.interner, t_x.sym), "x");

        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EQ);
        Token t_10 = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t_10.kind, TOK_INT_LIT);
        ASSERT_EQ_UINT(t_10.int_val, 10);
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_SLASH);
        Token t_2 = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t_2.kind, TOK_INT_LIT);
        ASSERT_EQ_UINT(t_2.int_val, 2);
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_SEMI);

        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_KW_LET);
        Token t_y = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t_y.kind, TOK_IDENT);
        ASSERT_STREQ(interner_cstr(&fx.interner, t_y.sym), "y");
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EQ);
        Token t_3 = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t_3.kind, TOK_INT_LIT);
        ASSERT_EQ_UINT(t_3.int_val, 3);
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_SEMI);
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        fixture_free(&fx);
    }

    /* Strictly non-nesting: closes at the first closing delimiter */
    {
        LexFixture fx;
        fixture_init(&fx, "/* outer /* inner */ let ok = 1; /* a /* b */ */");

        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_KW_LET);
        Token t_ok = lexer_next(&fx.lexer);
        ASSERT_EQ_INT(t_ok.kind, TOK_IDENT);
        ASSERT_STREQ(interner_cstr(&fx.interner, t_ok.sym), "ok");
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EQ);
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_INT_LIT);
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_SEMI);
        /* Trailing `* /` after non-nested close lexes as STAR + SLASH */
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_STAR);
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_SLASH);
        ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);
        ASSERT_FALSE(diag_has_errors(&fx.diags));
        fixture_free(&fx);
    }

    /* Unterminated block comments (EOF, slash-star-slash, bare opener, trailing star) */
    {
        const char *cases[] = {
            "let a = 1; /* unterminated\nstill going",
            "/*/",
            "/*",
            "/* *",
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            LexFixture fx;
            fixture_init(&fx, cases[i]);
            Token tok;
            do {
                tok = lexer_next(&fx.lexer);
            } while (tok.kind != TOK_ERROR && tok.kind != TOK_EOF);
            ASSERT_EQ_INT(tok.kind, TOK_ERROR);
            ASSERT_TRUE(diag_has_errors(&fx.diags));
            ASSERT_EQ_UINT(fx.diags.error_count, 1);
            ASSERT_STREQ(fx.diags.items[0].code, "E0102");
            ASSERT_STR_CONTAINS(fx.diags.items[0].message, "block comment");
            ASSERT_EQ_UINT(fx.diags.items[0].span.len, 2);
            ASSERT_EQ_INT(lexer_next(&fx.lexer).kind, TOK_EOF);
            fixture_free(&fx);
        }
    }
}

int main(void) {
    RUN_TEST(test_lex_keywords_and_identifiers);
    RUN_TEST(test_lex_operators_and_punctuation);
    RUN_TEST(test_lex_integers_and_spans);
    RUN_TEST(test_lex_strings_and_escapes);
    RUN_TEST(test_lex_comments_and_whitespace);
    RUN_TEST(test_lex_error_unterminated_string);
    RUN_TEST(test_lex_error_invalid_chars_escapes_and_overflow);
    RUN_TEST(test_lex_m2_structs_enums_and_refs);
    RUN_TEST(test_lex_m2_match_fat_arrow_and_question);
    RUN_TEST(test_lex_m4_comptime_and_type_keywords);
    RUN_TEST(test_lex_m5_trait_for_dyn_keywords);
    RUN_TEST(test_lex_v02_bitwise_as_static_and_hex);
    RUN_TEST(test_lex_v02_break_continue_in_and_dot_dot);
    RUN_TEST(test_lex_v02_unsafe_keyword);
    RUN_TEST(test_lex_v02_mod_pub_use_keywords);
    RUN_TEST(test_lex_char_byte_float_and_lifetime_disambiguation);
    RUN_TEST(test_lex_block_comments_non_nesting);
    return TEST_REPORT("lexer");
}
