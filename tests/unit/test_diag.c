#include "test_harness.h"
#include "ward/arena.h"
#include "ward/diag.h"

#include <string.h>

TEST(test_source_map_single_and_multi_line_loc) {
    Arena arena;
    arena_init(&arena, 0);

    SourceMap sm;
    source_map_init(&sm, &arena);

    const char *src = "fn main() {\n    let x = 1;\n    return x;\n}";
    FileId fid = source_map_add(&sm, "main.wd", src, strlen(src));
    ASSERT_NE(fid, FILE_ID_INVALID);

    const SourceFile *f = source_map_get(&sm, fid);
    ASSERT_NOT_NULL(f);
    ASSERT_STREQ(f->path, "main.wd");
    ASSERT_EQ_UINT(f->line_count, 4);

    SourceLoc loc;
    /* Offset 0 -> line 1, col 1 ('f') */
    ASSERT_TRUE(source_map_loc(&sm, fid, 0, &loc));
    ASSERT_EQ_UINT(loc.line, 1);
    ASSERT_EQ_UINT(loc.col, 1);

    /* Offset 11 -> '\n' at end of line 1 -> line 1, col 12 */
    ASSERT_TRUE(source_map_loc(&sm, fid, 11, &loc));
    ASSERT_EQ_UINT(loc.line, 1);
    ASSERT_EQ_UINT(loc.col, 12);

    /* Offset 12 -> start of line 2 -> line 2, col 1 */
    ASSERT_TRUE(source_map_loc(&sm, fid, 12, &loc));
    ASSERT_EQ_UINT(loc.line, 2);
    ASSERT_EQ_UINT(loc.col, 1);

    /* Offset 20 -> 'x' on line 2 ("    let x = 1;") -> line 2, col 9 */
    ASSERT_TRUE(source_map_loc(&sm, fid, 20, &loc));
    ASSERT_EQ_UINT(loc.line, 2);
    ASSERT_EQ_UINT(loc.col, 9);

    /* Exact EOF -> line 4, col 2 (right after '}') */
    ASSERT_TRUE(source_map_loc(&sm, fid, (uint32_t)strlen(src), &loc));
    ASSERT_EQ_UINT(loc.line, 4);
    ASSERT_EQ_UINT(loc.col, 2);

    /* Past EOF or invalid FileId -> false */
    ASSERT_FALSE(source_map_loc(&sm, fid, (uint32_t)strlen(src) + 1, &loc));
    ASSERT_FALSE(source_map_loc(&sm, FILE_ID_INVALID, 0, &loc));
    ASSERT_FALSE(source_map_loc(&sm, 99, 0, &loc));

    arena_free_all(&arena);
}

TEST(test_source_map_crlf_and_empty_file) {
    Arena arena;
    arena_init(&arena, 0);

    SourceMap sm;
    source_map_init(&sm, &arena);

    const char *crlf = "line1\r\nline2\r\n";
    FileId f1 = source_map_add(&sm, "win.wd", crlf, strlen(crlf));
    ASSERT_NE(f1, FILE_ID_INVALID);

    size_t len = 0;
    const char *l1 = source_map_line_slice(&sm, f1, 1, &len);
    ASSERT_NOT_NULL(l1);
    ASSERT_EQ_SIZE(len, 5);
    ASSERT_MEMEQ(l1, "line1", 5);

    const char *l2 = source_map_line_slice(&sm, f1, 2, &len);
    ASSERT_NOT_NULL(l2);
    ASSERT_EQ_SIZE(len, 5);
    ASSERT_MEMEQ(l2, "line2", 5);

    SourceLoc loc;
    ASSERT_TRUE(source_map_loc(&sm, f1, 7, &loc));
    ASSERT_EQ_UINT(loc.line, 2);
    ASSERT_EQ_UINT(loc.col, 1);

    /* Empty file */
    FileId f_empty = source_map_add(&sm, "empty.wd", "", 0);
    ASSERT_NE(f_empty, FILE_ID_INVALID);
    ASSERT_TRUE(source_map_loc(&sm, f_empty, 0, &loc));
    ASSERT_EQ_UINT(loc.line, 1);
    ASSERT_EQ_UINT(loc.col, 1);
    ASSERT_FALSE(source_map_loc(&sm, f_empty, 1, &loc));

    arena_free_all(&arena);
}

TEST(test_source_map_multiple_files_and_span_merge) {
    Arena arena;
    arena_init(&arena, 0);

    SourceMap sm;
    source_map_init(&sm, &arena);

    FileId fa = source_map_add(&sm, "a.wd", "let a = 1;", 10);
    FileId fb = source_map_add(&sm, "b.wd", "let b = 2;", 10);
    ASSERT_NE(fa, FILE_ID_INVALID);
    ASSERT_NE(fb, FILE_ID_INVALID);
    ASSERT_NE(fa, fb);

    ASSERT_STREQ(source_map_get(&sm, fa)->path, "a.wd");
    ASSERT_STREQ(source_map_get(&sm, fb)->path, "b.wd");

    Span s1 = span_make(fa, 4, 1);
    Span s2 = span_make(fa, 8, 2);
    Span m1 = span_merge(s1, s2);
    ASSERT_EQ_UINT(m1.file_id, fa);
    ASSERT_EQ_UINT(m1.offset, 4);
    ASSERT_EQ_UINT(m1.len, 6);

    /* Reversed order merges identically. */
    Span m2 = span_merge(s2, s1);
    ASSERT_EQ_UINT(m2.file_id, fa);
    ASSERT_EQ_UINT(m2.offset, 4);
    ASSERT_EQ_UINT(m2.len, 6);

    arena_free_all(&arena);
}

TEST(test_diag_format_error_with_code_and_caret) {
    Arena arena;
    arena_init(&arena, 0);

    SourceMap sm;
    source_map_init(&sm, &arena);

    const char *src = "fn main() {\n    let foo = bar;\n}\n";
    FileId fid = source_map_add(&sm, "main.wd", src, strlen(src));

    /* Span covering "bar" at offset 26, len 3 -> line 2, col 15 */
    Span bar_span = span_make(fid, 26, 3);

    DiagBag bag;
    diag_bag_init(&bag, &arena);
    diag_error(&bag, "E0001", bar_span, "unresolved identifier '%s'", "bar");

    ASSERT_TRUE(diag_has_errors(&bag));
    ASSERT_EQ_UINT(bag.count, 1);
    ASSERT_EQ_UINT(bag.error_count, 1);

    char buf[512];
    size_t n = diag_format_one(&sm, &bag.items[0], buf, sizeof(buf));
    ASSERT_TRUE(n > 0);
    ASSERT_EQ_SIZE(n, strlen(buf));

    const char *expected =
        "error[E0001]: unresolved identifier 'bar'\n"
        " --> main.wd:2:15\n"
        "  |\n"
        "2 |     let foo = bar;\n"
        "  |               ^^^\n";
    ASSERT_STREQ(buf, expected);

    arena_free_all(&arena);
}

TEST(test_diag_warning_note_and_multiline_clamp) {
    Arena arena;
    arena_init(&arena, 0);

    SourceMap sm;
    source_map_init(&sm, &arena);

    const char *src = "let x = 1;\nlet y = 2;\n";
    FileId fid = source_map_add(&sm, "warn.wd", src, strlen(src));

    DiagBag bag;
    diag_bag_init(&bag, &arena);

    /* Span starting at '1' (offset 8) with length 10 crosses newline into line 2. */
    diag_warning(&bag, NULL, span_make(fid, 8, 10), "unused variable");
    diag_note(&bag, NULL, span_make(FILE_ID_INVALID, 0, 0),
              "consider prefixing with '_'");

    ASSERT_FALSE(diag_has_errors(&bag));
    ASSERT_EQ_UINT(bag.count, 2);

    char buf[512];
    diag_format_one(&sm, &bag.items[0], buf, sizeof(buf));
    const char *expected_warn =
        "warning: unused variable\n"
        " --> warn.wd:1:9\n"
        "  |\n"
        "1 | let x = 1;\n"
        "  |         ^^\n";
    ASSERT_STREQ(buf, expected_warn);

    diag_format_one(&sm, &bag.items[1], buf, sizeof(buf));
    ASSERT_STREQ(buf, "note: consider prefixing with '_'\n");

    arena_free_all(&arena);
}

TEST(test_diag_format_all_and_truncation) {
    Arena arena;
    arena_init(&arena, 0);

    SourceMap sm;
    source_map_init(&sm, &arena);
    FileId fid = source_map_add(&sm, "t.wd", "abc\n", 4);

    DiagBag bag;
    diag_bag_init(&bag, &arena);
    diag_error(&bag, "E0001", span_make(fid, 0, 1), "first error");
    diag_error(&bag, "E0002", span_make(fid, 2, 1), "second error");

    /* Query exact size with NULL buffer. */
    size_t needed = diag_format_all(&sm, &bag, NULL, 0);
    ASSERT_TRUE(needed > 0);

    char full[512];
    size_t written = diag_format_all(&sm, &bag, full, sizeof(full));
    ASSERT_EQ_SIZE(written, needed);
    ASSERT_EQ_SIZE(strlen(full), needed);
    ASSERT_STR_CONTAINS(full, "error[E0001]: first error");
    ASSERT_STR_CONTAINS(full, "error[E0002]: second error");

    /* Small buffer must truncate safely, NUL-terminate, and report full length. */
    char small[16];
    size_t trunc = diag_format_all(&sm, &bag, small, sizeof(small));
    ASSERT_EQ_SIZE(trunc, needed);
    ASSERT_EQ_SIZE(strlen(small), 15);
    ASSERT_MEMEQ(small, full, 15);

    arena_free_all(&arena);
}

TEST(test_diag_ward06_cap_and_long_line_truncation) {
    Arena arena;
    arena_init(&arena, 0);

    SourceMap sm;
    source_map_init(&sm, &arena);

    /* 20 KB single-line source */
    const size_t LINE_SZ = 20000;
    char *long_src = arena_alloc_aligned(&arena, LINE_SZ + 1, 1);
    ASSERT_NOT_NULL(long_src);
    memset(long_src, 'a', LINE_SZ);
    long_src[10000] = 'X';
    long_src[10001] = 'Y';
    long_src[10002] = 'Z';
    long_src[LINE_SZ] = '\0';
    FileId fid = source_map_add(&sm, "huge.wd", long_src, LINE_SZ);

    DiagBag bag;
    diag_bag_init(&bag, &arena);
    for (uint32_t i = 0; i < 500; i++) {
        diag_error(&bag, "E0101", span_make(fid, 10000, 3), "invalid token");
    }

    ASSERT_TRUE(diag_has_errors(&bag));
    ASSERT_EQ_UINT(bag.error_count, 500);
    ASSERT_TRUE(bag.count <= 100);

    /* Formatted single diagnostic must truncate the 20 KB line to a compact window */
    char one[1024];
    size_t one_n = diag_format_one(&sm, &bag.items[0], one, sizeof(one));
    ASSERT_TRUE(one_n > 0);
    ASSERT_TRUE(one_n < sizeof(one));
    ASSERT_STR_CONTAINS(one, "...");
    ASSERT_STR_CONTAINS(one, "XYZ");
    ASSERT_STR_CONTAINS(one, "^^^");

    /* Formatted bag must stay compact and report suppressed diagnostics */
    size_t all_needed = diag_format_all(&sm, &bag, NULL, 0);
    ASSERT_TRUE(all_needed < 65536);
    char *all_buf = arena_alloc_aligned(&arena, all_needed + 1, 1);
    ASSERT_NOT_NULL(all_buf);
    (void)diag_format_all(&sm, &bag, all_buf, all_needed + 1);
    ASSERT_STR_CONTAINS(all_buf, "suppressed");

    arena_free_all(&arena);
}

int main(void) {
    RUN_TEST(test_source_map_single_and_multi_line_loc);
    RUN_TEST(test_source_map_crlf_and_empty_file);
    RUN_TEST(test_source_map_multiple_files_and_span_merge);
    RUN_TEST(test_diag_format_error_with_code_and_caret);
    RUN_TEST(test_diag_warning_note_and_multiline_clamp);
    RUN_TEST(test_diag_format_all_and_truncation);
    RUN_TEST(test_diag_ward06_cap_and_long_line_truncation);
    return TEST_REPORT("diag");
}
