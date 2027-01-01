#ifndef WARD_DIAG_H
#define WARD_DIAG_H

#include "ward/arena.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t FileId;

#define FILE_ID_INVALID ((FileId)0)

typedef struct Span {
    FileId file_id;
    uint32_t offset;
    uint32_t len;
} Span;

typedef struct SourceLoc {
    uint32_t line; /* 1-based */
    uint32_t col;  /* 1-based byte column */
} SourceLoc;

typedef struct SourceFile {
    FileId id;
    const char *path;
    const char *src;
    size_t len;
    uint32_t *line_starts;
    uint32_t line_count;
} SourceFile;

typedef struct SourceMap {
    Arena *arena;
    SourceFile *files;
    uint32_t count;
    uint32_t cap;
} SourceMap;

typedef enum DiagLevel {
    DIAG_ERROR = 0,
    DIAG_WARNING,
    DIAG_NOTE
} DiagLevel;

typedef struct Diagnostic {
    DiagLevel level;
    const char *code;
    Span span;
    const char *message;
} Diagnostic;

#define DIAG_MAX_ITEMS 100u
#define DIAG_MAX_LINE_DISPLAY 160u

typedef struct DiagBag {
    Arena *arena;
    Diagnostic *items;
    uint32_t count;
    uint32_t cap;
    uint32_t error_count;
    uint32_t suppressed_count;
} DiagBag;

static inline Span span_make(FileId file_id, uint32_t offset, uint32_t len) {
    Span s;
    s.file_id = file_id;
    s.offset = offset;
    s.len = len;
    return s;
}

Span span_merge(Span a, Span b);

void source_map_init(SourceMap *sm, Arena *arena);
FileId source_map_add(SourceMap *sm, const char *path, const char *src,
                      size_t len);
const SourceFile *source_map_get(const SourceMap *sm, FileId file_id);
bool source_map_loc(const SourceMap *sm, FileId file_id, uint32_t offset,
                    SourceLoc *out_loc);
const char *source_map_line_slice(const SourceMap *sm, FileId file_id,
                                  uint32_t line, size_t *out_len);

void diag_bag_init(DiagBag *bag, Arena *arena);
void diag_emit_v(DiagBag *bag, DiagLevel level, const char *code, Span span,
                 const char *fmt, va_list args);
void diag_emit(DiagBag *bag, DiagLevel level, const char *code, Span span,
               const char *fmt, ...);
void diag_error(DiagBag *bag, const char *code, Span span, const char *fmt, ...);
void diag_warning(DiagBag *bag, const char *code, Span span, const char *fmt,
                  ...);
void diag_note(DiagBag *bag, const char *code, Span span, const char *fmt, ...);
bool diag_has_errors(const DiagBag *bag);

size_t diag_format_one(const SourceMap *sm, const Diagnostic *diag, char *buf,
                       size_t buf_size);
size_t diag_format_all(const SourceMap *sm, const DiagBag *bag, char *buf,
                       size_t buf_size);

#endif /* WARD_DIAG_H */
