/*=== rune_rt.h — Rune runtime public API ===*/

#ifndef RUNE_RT_H
#define RUNE_RT_H

/* Include all runtime subsystems */
#include "zone.h"
#include "fiber.h"

/*=== Runtime lifecycle ===*/

/* Initialize the Rune runtime. Must be called once at program start,
   before any other runtime function. */
void rune_rt_init(void);

/* Clean up the Rune runtime. Call once at program end. */
void rune_rt_cleanup(void);

/*=== Memory operations (cross-platform wrappers) ===*/

/* Allocate memory from the system heap. */
void *rune_malloc(size_t size);

/* Free memory previously allocated with rune_malloc. */
void  rune_free(void *ptr);

/* Copy n bytes from src to dst. Returns dst. */
void *rune_memcpy(void *dst, const void *src, size_t n);

/* Set n bytes of s to value c. Returns s. */
void *rune_memset(void *s, int c, size_t n);

/*=== Runtime version ===*/

#define RUNE_RT_VERSION_MAJOR 0
#define RUNE_RT_VERSION_MINOR 1
#define RUNE_RT_VERSION_PATCH 0

const char *rune_rt_version(void);

#endif /* RUNE_RT_H */
