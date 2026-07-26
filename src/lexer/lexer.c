/*=== lexer.c — Lexer implementation for the Rune compiler ===*/

#include "lexer.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/*=== Forward declarations ===*/
static Token lex_token(Lexer *l);
static Token make_token(Lexer *l, TokenKind kind, int len);
static void skip_whitespace_and_comments(Lexer *l);

/*=== Keyword table (sorted alphabetically for bsearch) ===*/
typedef struct {
    const char *name;
    TokenKind   kind;
} KeywordEntry;

static const KeywordEntry keywords[] = {
    {"Self",           KW_SELF},
    {"as",             KW_AS},
    {"async",          KW_ASYNC},
    {"await",          KW_AWAIT},
    {"break",          KW_BREAK},
    {"case",           KW_CASE},
    {"catch",          KW_CATCH},
    {"continue",       KW_CONTINUE},
    {"default",        KW_DEFAULT},
    {"copy",           KW_COPY},
    {"derive",         KW_DERIVE},
    {"drop",           KW_DROP},
    {"else",           KW_ELSE},
    {"enum",           KW_ENUM},
    {"extern",         KW_EXTERN},
    {"false",          TK_BOOL_LIT},
    {"fn",             KW_FN},
    {"for",            KW_FOR},
    {"if",             KW_IF},
    {"impl",           KW_IMPL},
    {"import",         KW_IMPORT},
    {"in",             KW_IN},
    {"is",             KW_IS},
    {"let",            KW_LET},
    {"macro",          KW_MACRO},
    {"match",          KW_MATCH},
    {"mod",            KW_MOD},
    {"move",           KW_MOVE},
    {"mut",            KW_MUT},
    {"null",           KW_NULL},
    {"owned",          KW_OWNED},
    {"panic",          KW_PANIC},
    {"pub",            KW_PUB},
    {"ref",            KW_REF},
    {"resource_zone",  KW_RESOURCE_ZONE},
    {"return",         KW_RETURN},
    {"select",         KW_SELECT},
    {"self",           KW_SELF},
    {"spawn",          KW_SPAWN},
    {"struct",         KW_STRUCT},
    {"switch",         KW_SWITCH},
    {"throw",          KW_THROW},
    {"trait",          KW_TRAIT},
    {"trivial_zone",   KW_TRIVIAL_ZONE},
    {"true",           TK_BOOL_LIT},
    {"try",            KW_TRY},
    {"type",           KW_TYPE},
    {"unsafe",         KW_UNSAFE},
    {"unsafe_ptr",     KW_UNSAFE_PTR},
    {"where",          KW_WHERE},
    {"while",          KW_WHILE},
    {"zone",           KW_ZONE},
};

static const int keyword_count = sizeof(keywords) / sizeof(keywords[0]);

static int keyword_cmp(const void *key, const void *entry) {
    return strcmp((const char *)key, ((const KeywordEntry *)entry)->name);
}

static TokenKind lookup_keyword(const char *name, int len) {
    /* Build a temporary null-terminated copy */
    char buf[128];
    if (len >= (int)sizeof(buf)) return TK_IDENT;
    memcpy(buf, name, len);
    buf[len] = '\0';

    KeywordEntry *found = (KeywordEntry *)bsearch(
        buf, keywords, keyword_count, sizeof(KeywordEntry), keyword_cmp);
    return found ? found->kind : TK_IDENT;
}

/*=== Helper: current character ===*/
static int cur(Lexer *l) {
    return (unsigned char)*l->pos;
}

/*=== Helper: peek ahead n characters ===*/
static int peek_char(Lexer *l, int n) {
    return (unsigned char)l->pos[n];
}

/*=== Helper: advance by n characters, tracking line/col ===*/
static void advance(Lexer *l, int n) {
    for (int i = 0; i < n; i++) {
        if (*l->pos == '\n') {
            l->line++;
            l->col = 1;
        } else if (*l->pos == '\r') {
            /* \r without \n counts as newline too */
            if (l->pos[1] == '\n') {
                l->line++;
                l->col = 1;
                l->pos++; /* skip \n as part of the pair */
                i++; /* account for the extra char */
            } else {
                l->line++;
                l->col = 1;
            }
        } else {
            l->col++;
        }
        l->pos++;
    }
}

/*=== Helper: advance a single character (inline, for tight loops) ===*/
static inline void advance_one(Lexer *l) {
    if (*l->pos == '\n') {
        l->line++;
        l->col = 1;
    } else if (*l->pos == '\r') {
        if (l->pos[1] == '\n') {
            l->pos++;
        }
        l->line++;
        l->col = 1;
    } else {
        l->col++;
    }
    l->pos++;
}

/*=== Create a token with given kind and length ===*/
static Token make_token(Lexer *l, TokenKind kind, int len) {
    Token t;
    t.kind = kind;
    t.loc.file = l->filename;
    t.loc.line = l->token_start_line;
    t.loc.col  = l->token_start_col;
    t.len = len;
    t.has_newline_before = l->has_newline_before;
    l->has_newline_before = false;

    /* Zero out the value */
    t.value.int_val = 0;

    return t;
}

/*=== Skip whitespace and comments ===*/
static void skip_whitespace_and_comments(Lexer *l) {
    while (1) {
        int c = cur(l);
        if (c == ' ' || c == '\t' || c == '\f' || c == '\v') {
            advance_one(l);
        } else if (c == '\n' || c == '\r') {
            l->has_newline_before = true;
            advance_one(l);
        } else if (c == '/' && peek_char(l, 1) == '/') {
            /* Line comment: skip to end of line */
            advance(l, 2); /* skip // */
            while (cur(l) != '\n' && cur(l) != '\r' && cur(l) != '\0') {
                advance_one(l);
            }
            /* Don't consume the newline — let the whitespace loop handle it */
        } else if (c == '/' && peek_char(l, 1) == '*') {
            /* Block comment (nestable) */
            advance(l, 2); /* skip slash star */
            int depth = 1;
            while (depth > 0 && cur(l) != '\0') {
                if (cur(l) == '/' && peek_char(l, 1) == '*') {
                    advance(l, 2);
                    depth++;
                } else if (cur(l) == '*' && peek_char(l, 1) == '/') {
                    advance(l, 2);
                    depth--;
                } else if (cur(l) == '\n' || cur(l) == '\r') {
                    l->has_newline_before = true;
                    advance_one(l);
                } else {
                    advance_one(l);
                }
            }
            if (depth > 0) {
                /* Unterminated block comment */
                SrcLoc loc = {l->filename, l->line, l->col};
                rune_error(loc, "unterminated block comment");
            }
        } else {
            break;
        }
    }
}

/*=== Parse escape sequence in string/char ===*/
static int parse_escape(Lexer *l, char *out) {
    int c = cur(l);
    advance_one(l);
    switch (c) {
        case 'n':  *out = '\n'; return 1;
        case 't':  *out = '\t'; return 1;
        case 'r':  *out = '\r'; return 1;
        case '\\': *out = '\\'; return 1;
        case '\"': *out = '\"'; return 1;
        case '\'': *out = '\''; return 1;
        case '0':  *out = '\0'; return 1;
        case 'x': {
            /* hex escape: \xNN */
            int hi = cur(l);
            int lo = peek_char(l, 1);
            if (!isxdigit(hi) || !isxdigit(lo)) {
                SrcLoc loc = {l->filename, l->line, l->col};
                rune_error(loc, "invalid hex escape");
                *out = '?';
                if (isxdigit(hi)) advance_one(l);
                if (isxdigit(cur(l))) advance_one(l);
                return 1;
            }
            advance(l, 2);
            char hex[3] = {hi, lo, '\0'};
            *out = (char)strtol(hex, NULL, 16);
            return 1;
        }
        case 'u': {
            /* unicode escape: \u{XXXXXX} */
            if (cur(l) != '{') {
                SrcLoc loc = {l->filename, l->line, l->col};
                rune_error(loc, "expected '{' after \\u");
                *out = '?';
                return 1;
            }
            advance_one(l); /* skip { */
            char hexbuf[16];
            int hi = 0;
            while (cur(l) != '}' && cur(l) != '\0' && hi < 15) {
                hexbuf[hi++] = (char)cur(l);
                advance_one(l);
            }
            hexbuf[hi] = '\0';
            if (cur(l) != '}') {
                SrcLoc loc = {l->filename, l->line, l->col};
                rune_error(loc, "unterminated unicode escape");
            } else {
                advance_one(l); /* skip } */
            }
            /* For simplicity, store as single byte (ASCII subset);
             * full UTF-8 support would encode multi-byte. */
            long cp = strtol(hexbuf, NULL, 16);
            if (cp <= 0x7F) {
                *out = (char)cp;
            } else {
                /* Encode as UTF-8. We only have one char* output though.
                 * For the string case, the caller handles multi-byte via
                 * direct buffer writing. Here we return a sentinel. */
                *out = '?'; /* multi-byte sentinel in char context */
            }
            return 1;
        }
        default:
            /* Unknown escape — keep as-is (just the character after backslash) */
            *out = (char)c;
            return 1;
    }
}

/*=== Lex a string literal ===*/
static Token lex_string(Lexer *l) {
    int start_line = l->token_start_line;
    int start_col  = l->token_start_col;
    int start_len  = 1; /* opening quote */
    advance_one(l); /* skip opening " */

    StrBuf sb;
    sb_init(&sb);

    while (cur(l) != '\"' && cur(l) != '\0' && cur(l) != '\n' && cur(l) != '\r') {
        if (cur(l) == '\\') {
            advance_one(l); /* skip backslash */
            start_len++;
            char escaped;
            parse_escape(l, &escaped);
            sb_append_char(&sb, escaped);
        } else {
            sb_append_char(&sb, (char)cur(l));
            advance_one(l);
        }
        start_len = 0; /* only track starting length for the opening " */
    }

    if (cur(l) != '\"') {
        SrcLoc loc = {l->filename, start_line, start_col};
        rune_error(loc, "unterminated string literal");
    } else {
        advance_one(l); /* skip closing " */
    }

    Token t = make_token(l, TK_STR_LIT, start_len);
    t.loc.line = start_line;
    t.loc.col  = start_col;
    t.value.str_val = arena_strdup(l->arena, sb.data);
    sb_free(&sb);
    return t;
}

/*=== Lex a character literal ===*/
static Token lex_char(Lexer *l) {
    advance_one(l); /* skip opening ' */

    char ch;
    if (cur(l) == '\0' || cur(l) == '\n' || cur(l) == '\r') {
        SrcLoc loc = {l->filename, l->token_start_line, l->token_start_col};
        rune_error(loc, "unterminated character literal");
        ch = '\0';
    } else if (cur(l) == '\\') {
        advance_one(l);
        parse_escape(l, &ch);
    } else {
        ch = (char)cur(l);
        advance_one(l);
    }

    if (cur(l) != '\'') {
        SrcLoc loc = {l->filename, l->token_start_line, l->token_start_col};
        rune_error(loc, "expected closing quote in character literal");
        /* Try to recover: skip until we find ' or whitespace */
        while (cur(l) != '\'' && cur(l) != '\0' && cur(l) != '\n' && cur(l) != '\r' && cur(l) != ' ') {
            advance_one(l);
        }
    }
    if (cur(l) == '\'') {
        advance_one(l); /* skip closing ' */
    }

    Token t = make_token(l, TK_CHAR_LIT, 0);
    t.value.int_val = (int64_t)(unsigned char)ch;
    return t;
}

/*=== Lex a number (integer or float) ===*/
static Token lex_number(Lexer *l) {
    int base = 10;
    bool is_float = false;

    /* Check for base prefix */
    if (cur(l) == '0') {
        int next = peek_char(l, 1);
        if (next == 'x' || next == 'X') {
            advance(l, 2); /* skip 0x */
            base = 16;
        } else if (next == 'b' || next == 'B') {
            advance(l, 2); /* skip 0b */
            base = 2;
        } else if (next == 'o' || next == 'O') {
            advance(l, 2); /* skip 0o */
            base = 8;
        }
    }

    /* Build the number string (without underscores) */
    StrBuf num_buf;
    sb_init(&num_buf);

    /* Integer part */
    bool has_digits = false;
    bool last_was_underscore = false;

    while (1) {
        int c = cur(l);
        if (c == '_') {
            if (last_was_underscore) {
                SrcLoc loc = {l->filename, l->line, l->col};
                rune_error(loc, "consecutive underscores in number literal");
            }
            last_was_underscore = true;
            advance_one(l);
            continue;
        }
        last_was_underscore = false;

        bool valid = false;
        if (base == 16) {
            valid = isxdigit(c);
        } else if (base == 2) {
            valid = (c == '0' || c == '1');
        } else if (base == 8) {
            valid = (c >= '0' && c <= '7');
        } else {
            valid = isdigit(c);
        }

        if (!valid) break;
        sb_append_char(&num_buf, (char)c);
        has_digits = true;
        advance_one(l);
    }

    if (last_was_underscore) {
        SrcLoc loc = {l->filename, l->line, l->col};
        rune_error(loc, "trailing underscore in number literal");
    }

    /* Check for fractional part (only for base 10) */
    if (base == 10 && cur(l) == '.' && isdigit(peek_char(l, 1))) {
        is_float = true;
        sb_append_char(&num_buf, '.');
        advance_one(l); /* skip dot */

        while (1) {
            int c = cur(l);
            if (c == '_') { advance_one(l); continue; } /* skip underscores in fractional part */
            if (!isdigit(c)) break;
            sb_append_char(&num_buf, (char)c);
            advance_one(l);
        }
    }

    /* Check for exponent (only for base 10) */
    if (base == 10 && (cur(l) == 'e' || cur(l) == 'E')) {
        int next = peek_char(l, 1);
        int next2 = peek_char(l, 2);
        if (isdigit(next) || 
            ((next == '+' || next == '-') && isdigit(next2))) {
            is_float = true;
            sb_append_char(&num_buf, 'e');
            advance_one(l); /* skip e/E */
            if (cur(l) == '+' || cur(l) == '-') {
                sb_append_char(&num_buf, (char)cur(l));
                advance_one(l);
            }
            while (isdigit(cur(l))) {
                sb_append_char(&num_buf, (char)cur(l));
                advance_one(l);
            }
        }
    }

    if (!has_digits) {
        /* e.g., 0x followed by nothing */
        SrcLoc loc = {l->filename, l->line, l->col};
        rune_error(loc, "invalid number literal: expected digits after base prefix");
        sb_append_char(&num_buf, '0');
    }

    Token t = make_token(l, is_float ? TK_FLOAT_LIT : TK_INT_LIT, 0);
    if (is_float) {
        t.value.float_val = strtod(num_buf.data, NULL);
    } else {
        t.value.int_val = strtoll(num_buf.data, NULL, base);
    }
    sb_free(&num_buf);
    return t;
}

/*=== Lex an identifier or keyword ===*/
static Token lex_ident(Lexer *l) {
    const char *start = l->pos;

    /* First char is already known to be [a-zA-Z_$] */
    advance_one(l);

    /* Subsequent chars: [a-zA-Z0-9_] */
    while (isalnum(cur(l)) || cur(l) == '_') {
        advance_one(l);
    }

    int len = (int)(l->pos - start);
    TokenKind kind = lookup_keyword(start, len);

    Token t = make_token(l, kind, len);
    if (kind == TK_IDENT) {
        /* Allocate the identifier string in the arena */
        char *name = arena_alloc(l->arena, len + 1);
        memcpy(name, start, len);
        name[len] = '\0';
        t.value.str_val = name;
    } else if (kind == TK_BOOL_LIT) {
        /* Set bool_val based on the keyword text */
        t.value.bool_val = (start[0] == 't');
    }
    return t;
}

/*=== Helper: check if two-char operator matches ===*/
static bool match2(Lexer *l, char c1, char c2) {
    return cur(l) == c1 && peek_char(l, 1) == c2;
}

/*=== Main lexer: produce the next token ===*/
static Token lex_token(Lexer *l) {
    skip_whitespace_and_comments(l);

    /* Record start position */
    l->token_start_line = l->line;
    l->token_start_col  = l->col;

    int c = cur(l);

    /* EOF */
    if (c == '\0') {
        return make_token(l, TK_EOF, 0);
    }

    /* Identifiers and keywords */
    if (isalpha(c) || c == '_') {
        return lex_ident(l);
    }

    /* $identifier (macro parameter reference) */
    if (c == '$' && (isalpha(peek_char(l, 1)) || peek_char(l, 1) == '_')) {
        return lex_ident(l); /* lex_ident will include the $ as first char */
    }

    /* Numbers */
    if (isdigit(c)) {
        return lex_number(l);
    }

    /* Dot: could be .., or a float starting with dot, or just . */
    if (c == '.') {
        if (peek_char(l, 1) == '.') {
            Token t = make_token(l, OP_DOT_DOT, 2);
            advance(l, 2);
            return t;
        }
        Token t = make_token(l, OP_DOT, 1);
        advance_one(l);
        return t;
    }

    /* String literal */
    if (c == '\"') {
        return lex_string(l);
    }

    /* Char literal */
    if (c == '\'') {
        return lex_char(l);
    }

    /* Operators and delimiters */
    /* Multi-char operators first, then single-char */

    /* == */
    if (match2(l, '=', '=')) {
        Token t = make_token(l, OP_EQ_EQ, 2);
        advance(l, 2);
        return t;
    }

    /* => */
    if (match2(l, '=', '>')) {
        Token t = make_token(l, OP_FAT_ARROW, 2);
        advance(l, 2);
        return t;
    }

    /* != */
    if (match2(l, '!', '=')) {
        Token t = make_token(l, OP_NE, 2);
        advance(l, 2);
        return t;
    }

    /* <= */
    if (match2(l, '<', '=')) {
        Token t = make_token(l, OP_LE, 2);
        advance(l, 2);
        return t;
    }

    /* << */
    if (match2(l, '<', '<')) {
        Token t = make_token(l, OP_SHL, 2);
        advance(l, 2);
        return t;
    }

    /* >= */
    if (match2(l, '>', '=')) {
        Token t = make_token(l, OP_GE, 2);
        advance(l, 2);
        return t;
    }

    /* >> */
    if (match2(l, '>', '>')) {
        Token t = make_token(l, OP_SHR, 2);
        advance(l, 2);
        return t;
    }

    /* && */
    if (match2(l, '&', '&')) {
        Token t = make_token(l, OP_AND, 2);
        advance(l, 2);
        return t;
    }

    /* || */
    if (match2(l, '|', '|')) {
        Token t = make_token(l, OP_OR, 2);
        advance(l, 2);
        return t;
    }

    /* += */
    if (match2(l, '+', '=')) {
        Token t = make_token(l, OP_PLUS_EQ, 2);
        advance(l, 2);
        return t;
    }

    /* -= */
    if (match2(l, '-', '=')) {
        Token t = make_token(l, OP_MINUS_EQ, 2);
        advance(l, 2);
        return t;
    }

    /* *= */
    if (match2(l, '*', '=')) {
        Token t = make_token(l, OP_STAR_EQ, 2);
        advance(l, 2);
        return t;
    }

    /* /= */
    if (match2(l, '/', '=')) {
        Token t = make_token(l, OP_SLASH_EQ, 2);
        advance(l, 2);
        return t;
    }

    /* -> */
    if (match2(l, '-', '>')) {
        Token t = make_token(l, OP_ARROW, 2);
        advance(l, 2);
        return t;
    }

    /* :: */
    if (match2(l, ':', ':')) {
        Token t = make_token(l, OP_COLON_COLON, 2);
        advance(l, 2);
        return t;
    }

    /* #[ */
    if (match2(l, '#', '[')) {
        Token t = make_token(l, DL_HASH_LBRACKET, 2);
        advance(l, 2);
        return t;
    }

    /* Single-char tokens */
    switch (c) {
        case '+': { Token t = make_token(l, OP_PLUS, 1); advance_one(l); return t; }
        case '-': { Token t = make_token(l, OP_MINUS, 1); advance_one(l); return t; }
        case '*': { Token t = make_token(l, OP_STAR, 1); advance_one(l); return t; }
        case '/': { Token t = make_token(l, OP_SLASH, 1); advance_one(l); return t; }
        case '%': { Token t = make_token(l, OP_PERCENT, 1); advance_one(l); return t; }
        case '=': { Token t = make_token(l, OP_EQ, 1); advance_one(l); return t; }
        case '<': { Token t = make_token(l, OP_LT, 1); advance_one(l); return t; }
        case '>': { Token t = make_token(l, OP_GT, 1); advance_one(l); return t; }
        case '!': { Token t = make_token(l, OP_NOT, 1); advance_one(l); return t; }
        case '&': { Token t = make_token(l, OP_AMPERSAND, 1); advance_one(l); return t; }
        case '|': { Token t = make_token(l, OP_PIPE, 1); advance_one(l); return t; }
        case '^': { Token t = make_token(l, OP_BIT_XOR, 1); advance_one(l); return t; }
        case '~': { Token t = make_token(l, OP_BIT_NOT, 1); advance_one(l); return t; }
        case '?': { Token t = make_token(l, OP_QUESTION, 1); advance_one(l); return t; }
        case '@': { Token t = make_token(l, DL_AT, 1); advance_one(l); return t; }
        case '(': { Token t = make_token(l, DL_LPAREN, 1); advance_one(l); return t; }
        case ')': { Token t = make_token(l, DL_RPAREN, 1); advance_one(l); return t; }
        case '{': { Token t = make_token(l, DL_LBRACE, 1); advance_one(l); return t; }
        case '}': { Token t = make_token(l, DL_RBRACE, 1); advance_one(l); return t; }
        case '[': { Token t = make_token(l, DL_LBRACKET, 1); advance_one(l); return t; }
        case ']': { Token t = make_token(l, DL_RBRACKET, 1); advance_one(l); return t; }
        case ':': { Token t = make_token(l, OP_COLON, 1); advance_one(l); return t; }
        case ',': { Token t = make_token(l, DL_COMMA, 1); advance_one(l); return t; }
        case ';': { Token t = make_token(l, DL_SEMICOLON, 1); advance_one(l); return t; }
        default: {
            /* Unknown character */
            SrcLoc loc = {l->filename, l->line, l->col};
            char buf[2] = {(char)c, '\0'};
            if (c >= 32 && c < 127) {
                rune_error(loc, "unexpected character '%s'", buf);
            } else {
                rune_error(loc, "unexpected character (ASCII %d)", c);
            }
            advance_one(l);
            /* Recover by re-entering lex_token */
            return lex_token(l);
        }
    }
}

/*=== Public API ===*/

Lexer *lexer_new(const char *source, const char *filename) {
    Lexer *l = malloc(sizeof(Lexer));
    l->source   = source;
    l->pos      = source;
    l->filename = filename;
    l->line     = 1;
    l->col      = 1;
    l->token_start_line = 1;
    l->token_start_col  = 1;
    l->peek_count = 0;
    l->has_newline_before = false;
    l->arena = arena_new(4096);

    /* Set global current file for error reporting */
    g_current_file = filename;

    return l;
}

void lexer_free(Lexer *lexer) {
    if (lexer) {
        arena_free_all(lexer->arena);
        free(lexer);
    }
}

Token lexer_next(Lexer *l) {
    if (l->peek_count > 0) {
        /* Return from peek buffer */
        Token t = l->peek_buf[0];
        if (l->peek_count == 2) {
            l->peek_buf[0] = l->peek_buf[1];
        }
        l->peek_count--;
        l->current = t;
        return t;
    }

    Token t = lex_token(l);
    l->current = t;
    return t;
}

Token lexer_peek(Lexer *l) {
    if (l->peek_count >= 1) {
        return l->peek_buf[0];
    }
    /* Read one token ahead */
    l->peek_buf[0] = lex_token(l);
    l->peek_count = 1;
    return l->peek_buf[0];
}

Token lexer_peek2(Lexer *l) {
    if (l->peek_count >= 2) {
        return l->peek_buf[1];
    }
    if (l->peek_count == 0) {
        l->peek_buf[0] = lex_token(l);
    }
    l->peek_buf[1] = lex_token(l);
    l->peek_count = 2;
    return l->peek_buf[1];
}

SrcLoc lexer_loc(Lexer *l) {
    SrcLoc loc;
    loc.file = l->filename;
    loc.line = l->line;
    loc.col  = l->col;
    return loc;
}
