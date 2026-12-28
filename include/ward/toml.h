#ifndef WARD_TOML_H
#define WARD_TOML_H

#include "ward/arena.h"
#include "ward/diag.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum TomlValKind {
    TOML_STRING = 0,
    TOML_BOOL,
    TOML_INT,
    TOML_ARRAY,
    TOML_TABLE
} TomlValKind;

typedef struct TomlVal TomlVal;
typedef struct TomlKV TomlKV;
typedef struct TomlTable TomlTable;

struct TomlKV {
    const char *key;
    Span key_span;
    TomlVal *val;
};

struct TomlTable {
    TomlKV *items;
    size_t count;
    size_t cap;
};

struct TomlVal {
    TomlValKind kind;
    Span span;
    union {
        const char *str;
        bool bool_val;
        int64_t int_val;
        struct {
            TomlVal **items;
            size_t count;
        } array;
        TomlTable table;
    } as;
};

/* Parse a TOML document from SourceMap file `fid` into an arena-allocated root
 * table. Emits diagnostics (`E0601`) into `diags` and returns NULL on syntax
 * error. */
TomlTable *toml_parse(FileId fid, const SourceMap *sm, Arena *arena,
                      DiagBag *diags);

/* Lookup helpers */
const TomlVal *toml_table_get(const TomlTable *tbl, const char *key);
const TomlTable *toml_table_get_table(const TomlTable *tbl, const char *key);
const char *toml_table_get_str(const TomlTable *tbl, const char *key);

#endif /* WARD_TOML_H */
