#ifndef WARD_PARSER_H
#define WARD_PARSER_H

#include "ward/arena.h"
#include "ward/ast.h"
#include "ward/diag.h"
#include "ward/intern.h"
#include "ward/lexer.h"

typedef struct Parser {
    Lexer lexer;
    Token cur;
    Token prev;
    Arena *arena;
    Interner *interner;
    DiagBag *diags;
    FileId file_id;
    bool allow_struct_lit;
    uint32_t depth;
    bool depth_exceeded;
} Parser;

void parser_init(Parser *parser, FileId file_id, const SourceMap *sm,
                 Arena *arena, Interner *interner, DiagBag *diags);

AstModule *parser_parse_module(Parser *parser);

#endif /* WARD_PARSER_H */
