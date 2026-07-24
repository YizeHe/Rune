/*=== lexer.h — Lexer public API for the Rune compiler ===*/

#ifndef RUNE_LEXER_H
#define RUNE_LEXER_H

#include "../rune_core.h"
#include "../token.h"

/*=== Lexer struct ===*/
typedef struct Lexer {
    const char *source;          // source buffer (null-terminated)
    const char *pos;             // current position in source
    const char *filename;        // for source locations
    int         line;            // current line (1-based)
    int         col;             // current column (1-based)
    int         token_start_line;  // line of token being lexed
    int         token_start_col;   // column of token being lexed
    Token       current;         // last token returned by lexer_next
    Token       peek_buf[2];     // peek-ahead buffer
    int         peek_count;      // how many tokens in peek_buf are valid (0-2)
    bool        has_newline_before; // newline occurred before next token
    Arena      *arena;           // arena for string allocations
} Lexer;

/*=== Public API ===*/

/* Create a new lexer for the given source and filename.
 * The source must remain alive for the lexer's lifetime. */
Lexer *lexer_new(const char *source, const char *filename);

/* Free the lexer and its arena. */
void lexer_free(Lexer *lexer);

/* Advance and return the next token. */
Token lexer_next(Lexer *l);

/* Look ahead one token without consuming it. */
Token lexer_peek(Lexer *l);

/* Look ahead two tokens without consuming. */
Token lexer_peek2(Lexer *l);

/* Return the current source location (where the next token will start). */
SrcLoc lexer_loc(Lexer *l);

#endif /* RUNE_LEXER_H */
