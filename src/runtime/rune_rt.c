/*=== rune_rt.c — Rune runtime implementation ===*/

#include "rune_rt.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/*=== Runtime lifecycle ===*/

void rune_rt_init(void) {
    /* Initialize the fiber scheduler */
    fiber_init();

    fprintf(stderr, "[rune_rt] runtime initialized (v%d.%d.%d)\n",
            RUNE_RT_VERSION_MAJOR, RUNE_RT_VERSION_MINOR, RUNE_RT_VERSION_PATCH);
}

void rune_rt_cleanup(void) {
    /* The fiber scheduler doesn't need explicit cleanup — fibers are freed
       as they complete. Any cleanup would happen here. */
}

/*=== Memory operations ===*/

void *rune_malloc(size_t size) {
    return malloc(size);
}

void rune_free(void *ptr) {
    free(ptr);
}

void *rune_memcpy(void *dst, const void *src, size_t n) {
    return memcpy(dst, src, n);
}

void *rune_memset(void *s, int c, size_t n) {
    return memset(s, c, n);
}

/*=== Runtime version ===*/

const char *rune_rt_version(void) {
    return "0.1.0";
}
