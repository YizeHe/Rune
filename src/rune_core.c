/*=== rune_core.c — Common definitions implementation ===*/

#include "rune_core.h"

const char *g_current_file = "<unknown>";

/*=== Error reporting ===*/
void rune_error(SrcLoc loc, const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "\033[1;31merror\033[0m");
    if (loc.file) fprintf(stderr, " [%s:%d:%d]", loc.file, loc.line, loc.col);
    fprintf(stderr, ": ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}

void rune_warning(SrcLoc loc, const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "\033[1;33mwarning\033[0m");
    if (loc.file) fprintf(stderr, " [%s:%d:%d]", loc.file, loc.line, loc.col);
    fprintf(stderr, ": ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}

void rune_note(SrcLoc loc, const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "\033[1;36mnote\033[0m");
    if (loc.file) fprintf(stderr, " [%s:%d:%d]", loc.file, loc.line, loc.col);
    fprintf(stderr, ": ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}

/*=== String builder ===*/
void sb_init(StrBuf *sb) {
    sb->cap = 256;
    sb->data = malloc(sb->cap);
    sb->data[0] = '\0';
    sb->len = 0;
}

void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = sb->cap = 0;
}

static void sb_ensure(StrBuf *sb, size_t extra) {
    if (sb->len + extra >= sb->cap) {
        while (sb->len + extra >= sb->cap) sb->cap *= 2;
        sb->data = realloc(sb->data, sb->cap);
    }
}

void sb_append(StrBuf *sb, const char *s) {
    size_t n = strlen(s);
    sb_ensure(sb, n + 1);
    memcpy(sb->data + sb->len, s, n + 1);
    sb->len += n;
}

void sb_append_char(StrBuf *sb, char c) {
    sb_ensure(sb, 2);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

void sb_append_int(StrBuf *sb, int64_t n) {
    sb_appendf(sb, "%lld", (long long)n);
}

void sb_appendf(StrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int needed = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    sb_ensure(sb, needed + 1);
    va_start(ap, fmt);
    vsnprintf(sb->data + sb->len, needed + 1, fmt, ap);
    va_end(ap);
    sb->len += needed;
}

char *sb_detach(StrBuf *sb) {
    char *s = sb->data;
    sb->data = NULL;
    sb->len = sb->cap = 0;
    return s;
}

/*=== Arena allocator ===*/
Arena *arena_new(size_t cap) {
    Arena *a = malloc(sizeof(Arena));
    a->mem = malloc(cap);
    a->used = 0;
    a->cap = cap;
    a->next = NULL;
    return a;
}

void *arena_alloc(Arena *a, size_t sz) {
    sz = (sz + 7) & ~7; // 8-byte align
    if (a->used + sz > a->cap) {
        // Allocate a new block
        size_t new_cap = a->cap * 2;
        if (new_cap < sz) new_cap = sz * 2;
        Arena *na = arena_new(new_cap);
        na->next = a->next;
        a->next = na;
        void *p = na->mem;
        na->used = sz;
        return p;
    }
    void *p = a->mem + a->used;
    a->used += sz;
    return p;
}

char *arena_strdup(Arena *a, const char *s) {
    size_t n = strlen(s) + 1;
    char *p = arena_alloc(a, n);
    memcpy(p, s, n);
    return p;
}

void arena_free_all(Arena *a) {
    while (a) {
        Arena *next = a->next;
        free(a->mem);
        free(a);
        a = next;
    }
}
