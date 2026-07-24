/*=== zone.h — Zone allocator (Rune memory model core) ===*/

#ifndef RUNE_ZONE_H
#define RUNE_ZONE_H

#include <stddef.h>
#include <stdbool.h>

/* Forward declarations */
typedef struct RuneZone   RuneZone;
typedef struct DropRecord DropRecord;

/* Drop function type — called when a zone is freed */
typedef void (*RuneDropFn)(void *ptr);

/* Linked-list node for objects that need Drop */
struct DropRecord {
    void       *ptr;      /* the allocated object */
    RuneDropFn  drop_fn;  /* destructor to call */
    DropRecord *prev;     /* singly-linked list, LIFO */
};

/* Zone — arena allocator with Drop support */
struct RuneZone {
    char       *memory;       /* the arena buffer */
    size_t      capacity;     /* total buffer size */
    size_t      used;         /* bytes consumed */
    DropRecord *drop_list;    /* linked list of objects needing Drop */
    bool        is_resource;  /* true = resource_zone, false = trivial_zone */
    RuneZone   *parent;       /* parent zone (NULL for root) */
    RuneZone   *child;        /* first child zone */
    RuneZone   *next_sibling; /* linked list of sibling zones */
};

/*=== Zone lifecycle ===*/

/* Create a new zone. If parent != NULL, the zone is parented and freed with the parent. */
RuneZone *zone_create(size_t capacity, bool is_resource, RuneZone *parent);

/* Free a zone and all its children. Drops all Drop records in LIFO order. */
void      zone_free(RuneZone *z);

/*=== Allocation ===*/

/* Bump-pointer allocate from a zone. Returns NULL if out of memory. */
void     *zone_alloc(RuneZone *z, size_t size);

/* Allocate and register a Drop function. drop_fn will be called when zone is freed. */
void     *zone_alloc_with_drop(RuneZone *z, size_t size, RuneDropFn drop_fn);

/*=== Hierarchical zones ===*/

/* Create a child zone. The child is automatically freed when the parent is freed. */
RuneZone *zone_create_child(RuneZone *parent, size_t capacity, bool is_resource);

/* Manually free a specific child zone (detaches from parent's child list). */
void      zone_free_child(RuneZone *parent, RuneZone *child);

/*=== Utils ===*/

/* Returns bytes remaining in the zone. */
static inline size_t zone_available(RuneZone *z) {
    return z->capacity - z->used;
}

/* Reset a zone to empty (does NOT call drops — use zone_free for that). */
static inline void zone_reset(RuneZone *z) {
    z->used = 0;
    z->drop_list = NULL;
}

/* Total used bytes across this zone and all children (recursive). */
size_t zone_total_used(RuneZone *z);

#endif /* RUNE_ZONE_H */
