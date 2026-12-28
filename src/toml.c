#include "ward/toml.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct TomlParser {
    FileId fid;
    const char *src;
    size_t len;
    size_t pos;
    Arena *arena;
    DiagBag *diags;
} TomlParser;

static Span tp_span(const TomlParser *p, size_t start, size_t end) {
    return span_make(p->fid, (uint32_t)start, (uint32_t)(end - start));
}

static void tp_skip_inline_ws(TomlParser *p) {
    while (p->pos < p->len &&
           (p->src[p->pos] == ' ' || p->src[p->pos] == '\t' ||
            p->src[p->pos] == '\r')) {
        p->pos++;
    }
}

static void tp_skip_ws_and_comments(TomlParser *p) {
    for (;;) {
        while (p->pos < p->len &&
               (p->src[p->pos] == ' ' || p->src[p->pos] == '\t' ||
                p->src[p->pos] == '\r' || p->src[p->pos] == '\n')) {
            p->pos++;
        }
        if (p->pos < p->len && p->src[p->pos] == '#') {
            while (p->pos < p->len && p->src[p->pos] != '\n') {
                p->pos++;
            }
            continue;
        }
        break;
    }
}

static bool tp_is_bare_key_char(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

static TomlVal *table_find_mut(TomlTable *tbl, const char *key) {
    if (tbl == NULL || key == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < tbl->count; i++) {
        if (strcmp(tbl->items[i].key, key) == 0) {
            return tbl->items[i].val;
        }
    }
    return NULL;
}

static bool table_insert(TomlParser *p, TomlTable *tbl, const char *key,
                         Span key_span, TomlVal *val) {
    if (table_find_mut(tbl, key) != NULL) {
        diag_error(p->diags, "E0601", key_span, "duplicate TOML key '%s'", key);
        return false;
    }
    if (tbl->count == tbl->cap) {
        size_t ncap = tbl->cap == 0 ? 8 : tbl->cap * 2;
        TomlKV *next = ARENA_NEW_ARRAY(p->arena, TomlKV, ncap);
        if (next == NULL) {
            return false;
        }
        if (tbl->count > 0) {
            memcpy(next, tbl->items, tbl->count * sizeof(TomlKV));
        }
        tbl->items = next;
        tbl->cap = ncap;
    }
    tbl->items[tbl->count].key = key;
    tbl->items[tbl->count].key_span = key_span;
    tbl->items[tbl->count].val = val;
    tbl->count++;
    return true;
}

static TomlTable *table_ensure_subtable(TomlParser *p, TomlTable *parent,
                                        const char *key, Span span) {
    TomlVal *existing = table_find_mut(parent, key);
    if (existing != NULL) {
        if (existing->kind != TOML_TABLE) {
            diag_error(p->diags, "E0601", span,
                       "TOML key '%s' was already defined as a non-table value",
                       key);
            return NULL;
        }
        return &existing->as.table;
    }
    TomlVal *v = ARENA_NEW(p->arena, TomlVal);
    if (v == NULL) {
        return NULL;
    }
    v->kind = TOML_TABLE;
    v->span = span;
    if (!table_insert(p, parent, key, span, v)) {
        return NULL;
    }
    return &v->as.table;
}

static const char *tp_parse_string(TomlParser *p, Span *out_span) {
    size_t start = p->pos;
    if (p->pos >= p->len || p->src[p->pos] != '"') {
        diag_error(p->diags, "E0601", tp_span(p, start, start + 1),
                   "expected string literal in TOML");
        return NULL;
    }
    p->pos++; /* consume '"' */

    /* First pass: compute unescaped length and validate */
    size_t scan = p->pos;
    size_t out_len = 0;
    while (scan < p->len && p->src[scan] != '"') {
        char c = p->src[scan];
        if (c == '\n') {
            diag_error(p->diags, "E0601", tp_span(p, start, scan),
                       "unterminated string literal in TOML");
            return NULL;
        }
        if (c == '\\') {
            scan++;
            if (scan >= p->len) {
                diag_error(p->diags, "E0601", tp_span(p, start, scan),
                           "unterminated escape sequence in TOML string");
                return NULL;
            }
        }
        scan++;
        out_len++;
    }
    if (scan >= p->len || p->src[scan] != '"') {
        diag_error(p->diags, "E0601", tp_span(p, start, scan),
                   "unterminated string literal in TOML");
        return NULL;
    }

    char *buf = arena_alloc_aligned(p->arena, out_len + 1, 1);
    if (buf == NULL) {
        return NULL;
    }
    size_t w = 0;
    while (p->pos < scan) {
        char c = p->src[p->pos++];
        if (c == '\\') {
            char esc = p->src[p->pos++];
            switch (esc) {
            case 'n':
                buf[w++] = '\n';
                break;
            case 't':
                buf[w++] = '\t';
                break;
            case 'r':
                buf[w++] = '\r';
                break;
            case '\\':
                buf[w++] = '\\';
                break;
            case '"':
                buf[w++] = '"';
                break;
            default:
                diag_error(p->diags, "E0601", tp_span(p, p->pos - 2, p->pos),
                           "invalid escape '\\%c' in TOML string", esc);
                return NULL;
            }
        } else {
            buf[w++] = c;
        }
    }
    buf[w] = '\0';
    p->pos++; /* consume closing '"' */
    if (out_span != NULL) {
        *out_span = tp_span(p, start, p->pos);
    }
    return buf;
}

static const char *tp_parse_key(TomlParser *p, Span *out_span) {
    tp_skip_inline_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '"') {
        return tp_parse_string(p, out_span);
    }
    size_t start = p->pos;
    while (p->pos < p->len && tp_is_bare_key_char(p->src[p->pos])) {
        p->pos++;
    }
    if (p->pos == start) {
        diag_error(p->diags, "E0601",
                   tp_span(p, start, start < p->len ? start + 1 : start),
                   "expected TOML key");
        return NULL;
    }
    if (out_span != NULL) {
        *out_span = tp_span(p, start, p->pos);
    }
    return arena_strndup(p->arena, p->src + start, p->pos - start);
}

static TomlVal *tp_parse_value(TomlParser *p);

static TomlVal *tp_parse_array(TomlParser *p) {
    size_t start = p->pos;
    p->pos++; /* consume '[' */

    TomlVal **items = NULL;
    size_t count = 0;
    size_t cap = 0;

    for (;;) {
        tp_skip_ws_and_comments(p);
        if (p->pos >= p->len) {
            diag_error(p->diags, "E0601", tp_span(p, start, p->pos),
                       "unterminated TOML array (expected ']')");
            return NULL;
        }
        if (p->src[p->pos] == ']') {
            p->pos++;
            break;
        }
        TomlVal *elem = tp_parse_value(p);
        if (elem == NULL) {
            return NULL;
        }
        if (count == cap) {
            size_t ncap = cap == 0 ? 4 : cap * 2;
            TomlVal **next = ARENA_NEW_ARRAY(p->arena, TomlVal *, ncap);
            if (next == NULL) {
                return NULL;
            }
            if (count > 0) {
                memcpy(next, items, count * sizeof(TomlVal *));
            }
            items = next;
            cap = ncap;
        }
        items[count++] = elem;

        tp_skip_ws_and_comments(p);
        if (p->pos < p->len && p->src[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->pos < p->len && p->src[p->pos] == ']') {
            p->pos++;
            break;
        }
        diag_error(p->diags, "E0601",
                   tp_span(p, p->pos, p->pos < p->len ? p->pos + 1 : p->pos),
                   "expected ',' or ']' in TOML array");
        return NULL;
    }

    TomlVal *v = ARENA_NEW(p->arena, TomlVal);
    if (v == NULL) {
        return NULL;
    }
    v->kind = TOML_ARRAY;
    v->span = tp_span(p, start, p->pos);
    v->as.array.items = items;
    v->as.array.count = count;
    return v;
}

static TomlVal *tp_parse_inline_table(TomlParser *p) {
    size_t start = p->pos;
    p->pos++; /* consume '{' */

    TomlVal *v = ARENA_NEW(p->arena, TomlVal);
    if (v == NULL) {
        return NULL;
    }
    v->kind = TOML_TABLE;

    for (;;) {
        tp_skip_inline_ws(p);
        if (p->pos >= p->len || p->src[p->pos] == '\n') {
            diag_error(p->diags, "E0601", tp_span(p, start, p->pos),
                       "unterminated TOML inline table (expected '}')");
            return NULL;
        }
        if (p->src[p->pos] == '}') {
            p->pos++;
            break;
        }
        Span kspan;
        const char *key = tp_parse_key(p, &kspan);
        if (key == NULL) {
            return NULL;
        }
        tp_skip_inline_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != '=') {
            diag_error(p->diags, "E0601", tp_span(p, p->pos, p->pos),
                       "expected '=' after key '%s' in TOML inline table", key);
            return NULL;
        }
        p->pos++;
        tp_skip_inline_ws(p);
        TomlVal *val = tp_parse_value(p);
        if (val == NULL) {
            return NULL;
        }
        if (!table_insert(p, &v->as.table, key, kspan, val)) {
            return NULL;
        }
        tp_skip_inline_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->pos < p->len && p->src[p->pos] == '}') {
            p->pos++;
            break;
        }
        diag_error(p->diags, "E0601", tp_span(p, p->pos, p->pos),
                   "expected ',' or '}' in TOML inline table");
        return NULL;
    }

    v->span = tp_span(p, start, p->pos);
    return v;
}

static TomlVal *tp_parse_value(TomlParser *p) {
    tp_skip_inline_ws(p);
    if (p->pos >= p->len) {
        diag_error(p->diags, "E0601", tp_span(p, p->pos, p->pos),
                   "expected TOML value");
        return NULL;
    }
    char c = p->src[p->pos];
    if (c == '"') {
        Span sp;
        const char *s = tp_parse_string(p, &sp);
        if (s == NULL) {
            return NULL;
        }
        TomlVal *v = ARENA_NEW(p->arena, TomlVal);
        if (v == NULL) {
            return NULL;
        }
        v->kind = TOML_STRING;
        v->span = sp;
        v->as.str = s;
        return v;
    }
    if (c == '[') {
        return tp_parse_array(p);
    }
    if (c == '{') {
        return tp_parse_inline_table(p);
    }
    if (p->pos + 4 <= p->len && memcmp(p->src + p->pos, "true", 4) == 0 &&
        (p->pos + 4 == p->len || !tp_is_bare_key_char(p->src[p->pos + 4]))) {
        TomlVal *v = ARENA_NEW(p->arena, TomlVal);
        if (v == NULL) {
            return NULL;
        }
        v->kind = TOML_BOOL;
        v->span = tp_span(p, p->pos, p->pos + 4);
        v->as.bool_val = true;
        p->pos += 4;
        return v;
    }
    if (p->pos + 5 <= p->len && memcmp(p->src + p->pos, "false", 5) == 0 &&
        (p->pos + 5 == p->len || !tp_is_bare_key_char(p->src[p->pos + 5]))) {
        TomlVal *v = ARENA_NEW(p->arena, TomlVal);
        if (v == NULL) {
            return NULL;
        }
        v->kind = TOML_BOOL;
        v->span = tp_span(p, p->pos, p->pos + 5);
        v->as.bool_val = false;
        p->pos += 5;
        return v;
    }
    if (isdigit((unsigned char)c) ||
        ((c == '-' || c == '+') && p->pos + 1 < p->len &&
         isdigit((unsigned char)p->src[p->pos + 1]))) {
        size_t start = p->pos;
        if (c == '-' || c == '+') {
            p->pos++;
        }
        while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) {
            p->pos++;
        }
        char num_buf[64];
        size_t nlen = p->pos - start;
        if (nlen >= sizeof(num_buf)) {
            diag_error(p->diags, "E0601", tp_span(p, start, p->pos),
                       "integer literal too long in TOML");
            return NULL;
        }
        memcpy(num_buf, p->src + start, nlen);
        num_buf[nlen] = '\0';
        char *endp = NULL;
        long long iv = strtoll(num_buf, &endp, 10);
        TomlVal *v = ARENA_NEW(p->arena, TomlVal);
        if (v == NULL) {
            return NULL;
        }
        v->kind = TOML_INT;
        v->span = tp_span(p, start, p->pos);
        v->as.int_val = (int64_t)iv;
        return v;
    }

    diag_error(p->diags, "E0601", tp_span(p, p->pos, p->pos + 1),
               "unexpected character '%c' in TOML value", c);
    return NULL;
}

static bool tp_expect_eol_or_eof(TomlParser *p) {
    tp_skip_inline_ws(p);
    if (p->pos >= p->len) {
        return true;
    }
    if (p->src[p->pos] == '#') {
        while (p->pos < p->len && p->src[p->pos] != '\n') {
            p->pos++;
        }
    }
    if (p->pos >= p->len) {
        return true;
    }
    if (p->src[p->pos] == '\n') {
        p->pos++;
        return true;
    }
    diag_error(p->diags, "E0601", tp_span(p, p->pos, p->pos + 1),
               "unexpected trailing token '%c' in TOML", p->src[p->pos]);
    return false;
}

TomlTable *toml_parse(FileId fid, const SourceMap *sm, Arena *arena,
                      DiagBag *diags) {
    if (sm == NULL || arena == NULL || diags == NULL) {
        return NULL;
    }
    const SourceFile *sf = source_map_get(sm, fid);
    if (sf == NULL) {
        return NULL;
    }

    TomlParser p;
    memset(&p, 0, sizeof(p));
    p.fid = fid;
    p.src = sf->src;
    p.len = sf->len;
    p.pos = 0;
    p.arena = arena;
    p.diags = diags;

    TomlTable *root = ARENA_NEW(arena, TomlTable);
    if (root == NULL) {
        return NULL;
    }
    TomlTable *cur = root;

    for (;;) {
        tp_skip_ws_and_comments(&p);
        if (p.pos >= p.len) {
            break;
        }

        if (p.src[p.pos] == '[') {
            size_t hstart = p.pos++;
            TomlTable *target = root;
            for (;;) {
                Span kspan;
                const char *seg = tp_parse_key(&p, &kspan);
                if (seg == NULL) {
                    return NULL;
                }
                target = table_ensure_subtable(&p, target, seg, kspan);
                if (target == NULL) {
                    return NULL;
                }
                tp_skip_inline_ws(&p);
                if (p.pos < p.len && p.src[p.pos] == '.') {
                    p.pos++;
                    continue;
                }
                if (p.pos < p.len && p.src[p.pos] == ']') {
                    p.pos++;
                    break;
                }
                diag_error(diags, "E0601", tp_span(&p, hstart, p.pos),
                           "unterminated TOML section header (expected ']')");
                return NULL;
            }
            if (!tp_expect_eol_or_eof(&p)) {
                return NULL;
            }
            cur = target;
            continue;
        }

        Span kspan;
        const char *key = tp_parse_key(&p, &kspan);
        if (key == NULL) {
            return NULL;
        }
        tp_skip_inline_ws(&p);
        if (p.pos >= p.len || p.src[p.pos] != '=') {
            diag_error(diags, "E0601",
                       tp_span(&p, p.pos, p.pos < p.len ? p.pos + 1 : p.pos),
                       "expected '=' after TOML key '%s'", key);
            return NULL;
        }
        p.pos++;
        TomlVal *val = tp_parse_value(&p);
        if (val == NULL) {
            return NULL;
        }
        if (!table_insert(&p, cur, key, kspan, val)) {
            return NULL;
        }
        if (!tp_expect_eol_or_eof(&p)) {
            return NULL;
        }
    }

    return root;
}

const TomlVal *toml_table_get(const TomlTable *tbl, const char *key) {
    if (tbl == NULL || key == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < tbl->count; i++) {
        if (strcmp(tbl->items[i].key, key) == 0) {
            return tbl->items[i].val;
        }
    }
    return NULL;
}

const TomlTable *toml_table_get_table(const TomlTable *tbl, const char *key) {
    const TomlVal *v = toml_table_get(tbl, key);
    if (v != NULL && v->kind == TOML_TABLE) {
        return &v->as.table;
    }
    return NULL;
}

const char *toml_table_get_str(const TomlTable *tbl, const char *key) {
    const TomlVal *v = toml_table_get(tbl, key);
    if (v != NULL && v->kind == TOML_STRING) {
        return v->as.str;
    }
    return NULL;
}
