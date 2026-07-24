/*=== rune_core.h — Common definitions for the Rune compiler ===*/

#ifndef RUNE_CORE_H
#define RUNE_CORE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <setjmp.h>

/*=== Source location ===*/
typedef struct {
    const char *file;
    int         line;
    int         col;
} SrcLoc;

#define LOC_NONE ((SrcLoc){NULL, 0, 0})

/*=== Compiler state flags ===*/
typedef struct {
    bool verbose;
    bool dump_ast;
    bool dump_tokens;
    bool dump_mir;
    bool dump_c;
    bool keep_c;
    bool optimize;
    const char *output;
    const char *input;
} CompileFlags;

/*=== Error/warning helpers ===*/
void rune_error(SrcLoc loc, const char *fmt, ...);
void rune_warning(SrcLoc loc, const char *fmt, ...);
void rune_note(SrcLoc loc, const char *fmt, ...);

// Current file being processed (set by lexer)
extern const char *g_current_file;

/*=== Dynamic string builder ===*/
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} StrBuf;

void   sb_init(StrBuf *sb);
void   sb_free(StrBuf *sb);
void   sb_append(StrBuf *sb, const char *s);
void   sb_append_char(StrBuf *sb, char c);
void   sb_append_int(StrBuf *sb, int64_t n);
void   sb_appendf(StrBuf *sb, const char *fmt, ...);
char  *sb_detach(StrBuf *sb);

/*=== Arena allocator (for compiler-internal allocations) ===*/
typedef struct Arena {
    char    *mem;
    size_t   used;
    size_t   cap;
    struct Arena *next;
} Arena;

Arena *arena_new(size_t cap);
void  *arena_alloc(Arena *a, size_t sz);
char  *arena_strdup(Arena *a, const char *s);
void   arena_free_all(Arena *a);

#endif /* RUNE_CORE_H */
