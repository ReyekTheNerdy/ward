#include "ward/diag.h"

#include <stdio.h>
#include <string.h>

typedef struct BufWriter {
    char *buf;
    size_t cap;
    size_t len;
} BufWriter;

static void bw_init(BufWriter *bw, char *buf, size_t cap) {
    bw->buf = buf;
    bw->cap = cap;
    bw->len = 0;
    if (buf != NULL && cap > 0) {
        buf[0] = '\0';
    }
}

static void bw_putc(BufWriter *bw, char c) {
    if (bw->buf != NULL && bw->cap > 0 && bw->len + 1 < bw->cap) {
        bw->buf[bw->len] = c;
    }
    bw->len++;
}

static void bw_putn(BufWriter *bw, const char *s, size_t n) {
    if (bw->buf != NULL && bw->cap > 0 && bw->len + 1 < bw->cap) {
        size_t avail = bw->cap - 1 - bw->len;
        size_t to_copy = n < avail ? n : avail;
        if (to_copy > 0) {
            memcpy(bw->buf + bw->len, s, to_copy);
        }
    }
    bw->len += n;
}

static void bw_puts(BufWriter *bw, const char *s) {
    bw_putn(bw, s, strlen(s));
}

static void bw_repeat(BufWriter *bw, char c, size_t count) {
    for (size_t i = 0; i < count; i++) {
        bw_putc(bw, c);
    }
}

static void bw_printf(BufWriter *bw, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);

    char *dst = NULL;
    size_t avail = 0;
    if (bw->buf != NULL && bw->cap > 0 && bw->len < bw->cap) {
        dst = bw->buf + bw->len;
        avail = bw->cap - bw->len;
    }

    int written = vsnprintf(dst, avail, fmt, args);
    va_end(args);

    if (written > 0) {
        bw->len += (size_t)written;
    }
}

static void bw_finish(BufWriter *bw) {
    if (bw->buf != NULL && bw->cap > 0) {
        size_t end = bw->len < bw->cap - 1 ? bw->len : bw->cap - 1;
        bw->buf[end] = '\0';
    }
}

static uint32_t num_digits(uint32_t n) {
    uint32_t d = 1;
    while (n >= 10) {
        n /= 10;
        d++;
    }
    return d;
}

static const char *diag_level_str(DiagLevel level) {
    switch (level) {
    case DIAG_ERROR:
        return "error";
    case DIAG_WARNING:
        return "warning";
    case DIAG_NOTE:
        return "note";
    }
    return "error";
}

Span span_merge(Span a, Span b) {
    if (a.file_id == FILE_ID_INVALID) {
        return b;
    }
    if (b.file_id == FILE_ID_INVALID || a.file_id != b.file_id) {
        return a;
    }

    uint32_t start = a.offset < b.offset ? a.offset : b.offset;
    uint64_t end_a = (uint64_t)a.offset + (uint64_t)a.len;
    uint64_t end_b = (uint64_t)b.offset + (uint64_t)b.len;
    uint64_t end = end_a > end_b ? end_a : end_b;
    uint64_t len = end - (uint64_t)start;

    Span out;
    out.file_id = a.file_id;
    out.offset = start;
    out.len = len > UINT32_MAX ? UINT32_MAX : (uint32_t)len;
    return out;
}

void source_map_init(SourceMap *sm, Arena *arena) {
    if (sm == NULL) {
        return;
    }
    sm->arena = arena;
    sm->files = NULL;
    sm->count = 0;
    sm->cap = 0;
}

FileId source_map_add(SourceMap *sm, const char *path, const char *src,
                      size_t len) {
    if (sm == NULL || sm->arena == NULL || path == NULL ||
        (src == NULL && len > 0) || len > (size_t)UINT32_MAX ||
        sm->count == UINT32_MAX) {
        return FILE_ID_INVALID;
    }

    if (sm->count == sm->cap) {
        uint32_t new_cap = sm->cap == 0 ? 8 : sm->cap * 2;
        SourceFile *new_files =
            ARENA_NEW_ARRAY(sm->arena, SourceFile, new_cap);
        if (new_files == NULL) {
            return FILE_ID_INVALID;
        }
        if (sm->count > 0) {
            memcpy(new_files, sm->files,
                   (size_t)sm->count * sizeof(SourceFile));
        }
        sm->files = new_files;
        sm->cap = new_cap;
    }

    char *path_copy = arena_strndup(sm->arena, path, strlen(path));
    char *src_copy = arena_strndup(sm->arena, src != NULL ? src : "", len);
    if (path_copy == NULL || src_copy == NULL) {
        return FILE_ID_INVALID;
    }

    uint32_t line_count = 1;
    for (size_t i = 0; i < len; i++) {
        if (src_copy[i] == '\n') {
            line_count++;
        }
    }

    uint32_t *line_starts = ARENA_NEW_ARRAY(sm->arena, uint32_t, line_count);
    if (line_starts == NULL) {
        return FILE_ID_INVALID;
    }

    line_starts[0] = 0;
    uint32_t cur_line = 1;
    for (size_t i = 0; i < len; i++) {
        if (src_copy[i] == '\n') {
            line_starts[cur_line++] = (uint32_t)(i + 1);
        }
    }

    uint32_t slot = sm->count++;
    FileId id = slot + 1;
    sm->files[slot].id = id;
    sm->files[slot].path = path_copy;
    sm->files[slot].src = src_copy;
    sm->files[slot].len = len;
    sm->files[slot].line_starts = line_starts;
    sm->files[slot].line_count = line_count;
    return id;
}

const SourceFile *source_map_get(const SourceMap *sm, FileId file_id) {
    if (sm == NULL || file_id == FILE_ID_INVALID || file_id > sm->count) {
        return NULL;
    }
    return &sm->files[file_id - 1];
}

bool source_map_loc(const SourceMap *sm, FileId file_id, uint32_t offset,
                    SourceLoc *out_loc) {
    const SourceFile *file = source_map_get(sm, file_id);
    if (file == NULL || out_loc == NULL || (size_t)offset > file->len) {
        return false;
    }

    /* Binary search for largest line_starts[lo] <= offset. */
    uint32_t lo = 0;
    uint32_t hi = file->line_count;
    while (lo + 1 < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (file->line_starts[mid] <= offset) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    out_loc->line = lo + 1;
    out_loc->col = (offset - file->line_starts[lo]) + 1;
    return true;
}

const char *source_map_line_slice(const SourceMap *sm, FileId file_id,
                                  uint32_t line, size_t *out_len) {
    const SourceFile *file = source_map_get(sm, file_id);
    if (file == NULL || line == 0 || line > file->line_count) {
        if (out_len != NULL) {
            *out_len = 0;
        }
        return NULL;
    }

    uint32_t start = file->line_starts[line - 1];
    size_t end = (line < file->line_count) ? (size_t)file->line_starts[line]
                                           : file->len;
    if (end > start && file->src[end - 1] == '\n') {
        end--;
    }
    if (end > start && file->src[end - 1] == '\r') {
        end--;
    }

    if (out_len != NULL) {
        *out_len = end - (size_t)start;
    }
    return file->src + start;
}

void diag_bag_init(DiagBag *bag, Arena *arena) {
    if (bag == NULL) {
        return;
    }
    bag->arena = arena;
    bag->items = NULL;
    bag->count = 0;
    bag->cap = 0;
    bag->error_count = 0;
    bag->suppressed_count = 0;
}

void diag_emit_v(DiagBag *bag, DiagLevel level, const char *code, Span span,
                 const char *fmt, va_list args) {
    if (bag == NULL || bag->arena == NULL || fmt == NULL ||
        bag->count == UINT32_MAX) {
        return;
    }

    if (bag->count >= DIAG_MAX_ITEMS) {
        if (level == DIAG_ERROR && bag->error_count < UINT32_MAX) {
            bag->error_count++;
        }
        if (bag->suppressed_count < UINT32_MAX) {
            bag->suppressed_count++;
        }
        return;
    }

    va_list args_copy;
    va_copy(args_copy, args);
    int needed = vsnprintf(NULL, 0, fmt, args_copy);
    va_end(args_copy);
    if (needed < 0) {
        return;
    }

    char *msg = arena_alloc_aligned(bag->arena, (size_t)needed + 1, 1);
    if (msg == NULL) {
        return;
    }
    (void)vsnprintf(msg, (size_t)needed + 1, fmt, args);

    const char *code_copy = NULL;
    if (code != NULL) {
        code_copy = arena_strndup(bag->arena, code, strlen(code));
        if (code_copy == NULL) {
            return;
        }
    }

    if (bag->count == bag->cap) {
        uint32_t new_cap = bag->cap == 0 ? 8 : bag->cap * 2;
        Diagnostic *new_items =
            ARENA_NEW_ARRAY(bag->arena, Diagnostic, new_cap);
        if (new_items == NULL) {
            return;
        }
        if (bag->count > 0) {
            memcpy(new_items, bag->items,
                   (size_t)bag->count * sizeof(Diagnostic));
        }
        bag->items = new_items;
        bag->cap = new_cap;
    }

    Diagnostic *d = &bag->items[bag->count++];
    d->level = level;
    d->code = code_copy;
    d->span = span;
    d->message = msg;

    if (level == DIAG_ERROR) {
        bag->error_count++;
    }
}

void diag_emit(DiagBag *bag, DiagLevel level, const char *code, Span span,
               const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    diag_emit_v(bag, level, code, span, fmt, args);
    va_end(args);
}

void diag_error(DiagBag *bag, const char *code, Span span, const char *fmt,
                ...) {
    va_list args;
    va_start(args, fmt);
    diag_emit_v(bag, DIAG_ERROR, code, span, fmt, args);
    va_end(args);
}

void diag_warning(DiagBag *bag, const char *code, Span span, const char *fmt,
                  ...) {
    va_list args;
    va_start(args, fmt);
    diag_emit_v(bag, DIAG_WARNING, code, span, fmt, args);
    va_end(args);
}

void diag_note(DiagBag *bag, const char *code, Span span, const char *fmt,
               ...) {
    va_list args;
    va_start(args, fmt);
    diag_emit_v(bag, DIAG_NOTE, code, span, fmt, args);
    va_end(args);
}

bool diag_has_errors(const DiagBag *bag) {
    return bag != NULL && bag->error_count > 0;
}

static void diag_format_into(const SourceMap *sm, const Diagnostic *diag,
                             BufWriter *bw) {
    if (diag == NULL) {
        return;
    }

    bw_puts(bw, diag_level_str(diag->level));
    if (diag->code != NULL && diag->code[0] != '\0') {
        bw_putc(bw, '[');
        bw_puts(bw, diag->code);
        bw_putc(bw, ']');
    }
    bw_puts(bw, ": ");
    bw_puts(bw, diag->message != NULL ? diag->message : "");
    bw_putc(bw, '\n');

    SourceLoc loc;
    if (sm != NULL &&
        source_map_loc(sm, diag->span.file_id, diag->span.offset, &loc)) {
        const SourceFile *file = source_map_get(sm, diag->span.file_id);
        size_t line_len = 0;
        const char *line_ptr =
            source_map_line_slice(sm, diag->span.file_id, loc.line, &line_len);

        uint32_t gutter = num_digits(loc.line);
        bw_repeat(bw, ' ', gutter);
        bw_printf(bw, "--> %s:%u:%u\n", file->path, loc.line, loc.col);

        bw_repeat(bw, ' ', gutter);
        bw_puts(bw, " |\n");

        size_t col0 = (size_t)(loc.col - 1);
        size_t win_start = 0;
        size_t win_end = line_len;
        bool trunc_left = false;
        bool trunc_right = false;
        if (line_len > DIAG_MAX_LINE_DISPLAY) {
            size_t focus = col0 < line_len ? col0 : line_len;
            win_start = focus > 40 ? focus - 40 : 0;
            win_end = win_start + DIAG_MAX_LINE_DISPLAY;
            if (win_end > line_len) {
                win_end = line_len;
                win_start = win_end > DIAG_MAX_LINE_DISPLAY
                                ? win_end - DIAG_MAX_LINE_DISPLAY
                                : 0;
            }
            trunc_left = (win_start > 0);
            trunc_right = (win_end < line_len);
        }

        bw_printf(bw, "%u | ", loc.line);
        if (trunc_left) {
            bw_puts(bw, "...");
        }
        if (line_ptr != NULL && win_end > win_start) {
            bw_putn(bw, line_ptr + win_start, win_end - win_start);
        }
        if (trunc_right) {
            bw_puts(bw, "...");
        }
        bw_putc(bw, '\n');

        bw_repeat(bw, ' ', gutter);
        bw_puts(bw, " | ");

        if (trunc_left) {
            bw_puts(bw, "   ");
        }
        size_t vis_col0 = col0 >= win_start ? col0 - win_start : 0;
        if (vis_col0 > win_end - win_start) {
            vis_col0 = win_end - win_start;
        }
        for (size_t i = 0; i < vis_col0; i++) {
            size_t src_i = win_start + i;
            char pad = (line_ptr != NULL && src_i < line_len &&
                        line_ptr[src_i] == '\t')
                           ? '\t'
                           : ' ';
            bw_putc(bw, pad);
        }

        size_t caret_len = diag->span.len == 0 ? 1 : (size_t)diag->span.len;
        if (col0 < win_end) {
            size_t avail_on_line = win_end - col0;
            if (caret_len > avail_on_line) {
                caret_len = avail_on_line;
            }
        } else {
            caret_len = 1;
        }
        if (caret_len == 0) {
            caret_len = 1;
        }

        bw_repeat(bw, '^', caret_len);
        bw_putc(bw, '\n');
    }
}

size_t diag_format_one(const SourceMap *sm, const Diagnostic *diag, char *buf,
                       size_t buf_size) {
    BufWriter bw;
    bw_init(&bw, buf, buf_size);
    diag_format_into(sm, diag, &bw);
    bw_finish(&bw);
    return bw.len;
}

size_t diag_format_all(const SourceMap *sm, const DiagBag *bag, char *buf,
                       size_t buf_size) {
    BufWriter bw;
    bw_init(&bw, buf, buf_size);
    if (bag != NULL) {
        for (uint32_t i = 0; i < bag->count; i++) {
            diag_format_into(sm, &bag->items[i], &bw);
        }
        if (bag->suppressed_count > 0) {
            bw_printf(&bw, "note: %u additional diagnostic(s) suppressed\n",
                      bag->suppressed_count);
        }
    }
    bw_finish(&bw);
    return bw.len;
}
