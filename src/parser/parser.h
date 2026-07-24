/*=== parser.h — Parser public API for Rune ===*/

#ifndef RUNE_PARSER_H
#define RUNE_PARSER_H

#include "../rune_core.h"
#include "../ast.h"

/* Parse Rune source code from a string.
   Returns a fully-populated Module AST, or NULL if parsing failed.
   All allocations are made from the provided Arena. */
Module *rune_parse(const char *source, const char *filename, Arena *arena);

/* Parse a Rune source file.
   Reads the file at 'filepath' and parses it.
   Internally creates an Arena and a Lexer.
   Returns a Module AST, or NULL on failure. */
Module *rune_parse_file(const char *filepath, Arena *arena);

#endif /* RUNE_PARSER_H */
