/*=== token.h — Token types for the Rune lexer ===*/

#ifndef RUNE_TOKEN_H
#define RUNE_TOKEN_H

#include "rune_core.h"

/* Token kinds */
typedef enum {
    /* EOF */
    TK_EOF = 0,

    /* Literals */
    TK_INT_LIT,
    TK_FLOAT_LIT,
    TK_STR_LIT,
    TK_CHAR_LIT,
    TK_BOOL_LIT,

    /* Identifiers */
    TK_IDENT,

    /* Keywords */
    KW_LET, KW_MUT, KW_FN, KW_RETURN, KW_IF, KW_ELSE,
    KW_WHILE, KW_FOR, KW_IN, KW_MATCH, KW_ZONE,
    KW_STRUCT, KW_ENUM, KW_TRAIT, KW_IMPL, KW_TYPE,
    KW_UNSAFE, KW_SPAWN, KW_AWAIT, KW_SELECT,
    KW_EXTERN, KW_UNSAFE_PTR, KW_OWNED, KW_MOVE,
    KW_REF, KW_COPY, KW_TRUE, KW_FALSE, KW_NULL,
    KW_SELF, KW_WHERE, KW_DERIVE, KW_MACRO,
    KW_IMPORT, KW_MOD, KW_PUB, KW_ASYNC,
    KW_TRY, KW_CATCH, KW_PANIC, KW_DROP,
    KW_RESOURCE_ZONE, KW_TRIVIAL_ZONE,
    KW_AS, KW_IS,

    /* GLTK compatibility keywords */
    KW_SWITCH, KW_CASE, KW_DEFAULT,
    KW_BREAK, KW_CONTINUE,
    KW_THROW,

    /* Operators */
    OP_PLUS, OP_MINUS, OP_STAR, OP_SLASH, OP_PERCENT,
    OP_EQ, OP_EQ_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE,
    OP_AND, OP_OR, OP_NOT, OP_BIT_AND, OP_BIT_OR,
    OP_BIT_XOR, OP_BIT_NOT, OP_SHL, OP_SHR,
    OP_PLUS_EQ, OP_MINUS_EQ, OP_STAR_EQ, OP_SLASH_EQ,
    OP_ARROW, OP_FAT_ARROW, OP_DOT, OP_DOT_DOT,
    OP_QUESTION, OP_COLON, OP_COLON_COLON,
    OP_AMPERSAND, OP_PIPE,

    /* Delimiters */
    DL_LPAREN, DL_RPAREN, DL_LBRACE, DL_RBRACE,
    DL_LBRACKET, DL_RBRACKET,
    DL_COMMA, DL_SEMICOLON, DL_AT,
    DL_HASH_LBRACKET,

    /* Special */
    TK_NEWLINE, // significant in some contexts
} TokenKind;

/* Token value */
typedef union {
    int64_t  int_val;
    double   float_val;
    char    *str_val;
    bool     bool_val;
} TokenValue;

/* A single token */
typedef struct {
    TokenKind  kind;
    TokenValue value;
    SrcLoc     loc;
    int        len; // length of source text
    bool       has_newline_before; // for significant whitespace
} Token;

/* Token names for debugging */
const char *token_kind_name(TokenKind k);
const char *token_kind_spelling(TokenKind k);

#endif /* RUNE_TOKEN_H */
