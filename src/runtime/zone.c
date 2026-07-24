/*=== zone.c — Zone allocator implementation ===*/

#include "zone.h"
#include <stdlib.h>
#include <string.h>

/* Minimum zone capacity */
#define ZONE_MIN_CAP 4096

/* Align to 8 bytes */
#define ZONE_ALIGN 8
#define ALIGN_UP(n) (((n) + (ZONE_ALIGN - 1)) & ~(size_t)(ZONE_ALIGN - 1))

/*=== Zone lifecycle ===*/

RuneZone *zone_create(size_t capacity, bool is_resource, RuneZone *parent) {
    if (capacity < ZONE_MIN_CAP) capacity = ZONE_MIN_CAP;

    RuneZone *z = (RuneZone *)malloc(sizeof(RuneZone));
    if (!z) return NULL;

    z->memory       = (char *)malloc(capacity);
    if (!z->memory) {
        free(z);
        return NULL;
    }

    z->capacity     = capacity;
    z->used         = 0;
    z->drop_list    = NULL;
    z->is_resource  = is_resource;
    z->parent       = parent;
    z->child        = NULL;
    z->next_sibling = NULL;

    /* Link into parent's child list */
    if (parent) {
        z->next_sibling = parent->child;
        parent->child    = z;
    }

    return z;
}

void zone_free(RuneZone *z) {
    if (!z) return;

    /* 1. Free children recursively */
    RuneZone *child = z->child;
    while (child) {
        RuneZone *next = child->next_sibling;
        zone_free(child);
        child = next;
    }

    /* 2. Iterate drop_list in reverse (LIFO, prepend order) */
    DropRecord *dr = z->drop_list;
    while (dr) {
        DropRecord *prev = dr->prev;
        if (dr->drop_fn) {
            dr->drop_fn(dr->ptr);
        }
        /* DropRecord itself is in the arena memory, no separate free needed */
        dr = prev;
    }

    /* 3. Detach from parent's child list */
    if (z->parent) {
        RuneZone **p = &z->parent->child;
        while (*p) {
            if (*p == z) {
                *p = z->next_sibling;
                break;
            }
            p = &(*p)->next_sibling;
        }
    }

    /* 4. Free arena memory and zone struct */
    free(z->memory);
    free(z);
}

/*=== Allocation ===*/

void *zone_alloc(RuneZone *z, size_t size) {
    if (!z || size == 0) return NULL;

    size = ALIGN_UP(size);

    if (z->used + size > z->capacity) {
        /* Out of space — the compiler/codegen should ensure zones are sized
           appropriately, or the user code should handle OOM. Return NULL. */
        return NULL;
    }

    void *p = z->memory + z->used;
    z->used += size;
    return p;
}

void *zone_alloc_with_drop(RuneZone *z, size_t size, RuneDropFn drop_fn) {
    if (!z || size == 0) return NULL;

    /* Allocate: sizeof(DropRecord) + user data, both from the arena */
    size_t total_size = ALIGN_UP(sizeof(DropRecord)) + ALIGN_UP(size);

    if (z->used + total_size > z->capacity) {
        return NULL;
    }

    /* DropRecord goes at the start */
    DropRecord *dr = (DropRecord *)(z->memory + z->used);
    dr->drop_fn = drop_fn;

    /* User data follows immediately after DropRecord */
    void *user_ptr = z->memory + z->used + ALIGN_UP(sizeof(DropRecord));
    dr->ptr = user_ptr;

    /* Prepend to drop_list (LIFO) */
    dr->prev = z->drop_list;
    z->drop_list = dr;

    z->used += total_size;
    return user_ptr;
}

/*=== Hierarchical zones ===*/

RuneZone *zone_create_child(RuneZone *parent, size_t capacity, bool is_resource) {
    if (!parent) return NULL;
    return zone_create(capacity, is_resource, parent);
}

void zone_free_child(RuneZone *parent, RuneZone *child) {
    if (!parent || !child) return;

    /* Detach from parent's child list */
    RuneZone **p = &parent->child;
    while (*p) {
        if (*p == child) {
            *p = child->next_sibling;
            break;
        }
        p = &(*p)->next_sibling;
    }

    /* Clear the parent link so zone_free doesn't try to detach again */
    child->parent   = NULL;
    child->next_sibling = NULL;

    zone_free(child);
}

/*=== Utils ===*/

size_t zone_total_used(RuneZone *z) {
    if (!z) return 0;
    size_t total = z->used;
    for (RuneZone *c = z->child; c; c = c->next_sibling) {
        total += zone_total_used(c);
    }
    return total;
}
