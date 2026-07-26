/*=== std_rune.h — Rune standard library declarations ===*/

#ifndef RUNE_STD_H
#define RUNE_STD_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

/* Forward declaration */
typedef struct RuneZone RuneZone;

/*=== IO ===*/

/* Formatted print to stdout. */
void std_io_print(const char *fmt, ...);

/* Formatted print to stdout with trailing newline. */
void std_io_println(const char *fmt, ...);

/* Read entire file into a heap-allocated string. Caller must free(*len handles the length). 
   Returns NULL on error, sets *len to 0. */
char *std_fs_read_all(const char *path, size_t *len);

/* Write data to a file. Returns true on success. */
bool  std_fs_write_all(const char *path, const char *data, size_t len);

/*=== String ===*/

typedef struct {
    char   *data;
    size_t  len;
} RuneString;

/* Create a RuneString from a C string (makes a copy). */
RuneString rune_string_new(const char *s);

/* Free the internal buffer of a RuneString. */
void       rune_string_free(RuneString s);

/* Equality check. */
bool       rune_string_eq(RuneString a, RuneString b);

/* Concatenate two strings, allocating from the given zone. 
   If zone is NULL, uses malloc. */
RuneString rune_string_concat(RuneString a, RuneString b, RuneZone *z);

/* Slice a string. Returns a view (shares data) — no allocation. */
RuneString rune_string_slice(RuneString s, size_t start, size_t end);

/* Create a null/empty RuneString. */
static inline RuneString rune_string_null(void) {
    return (RuneString){NULL, 0};
}

/*=== Dynamic Array ===*/

typedef struct {
    void     *data;
    size_t    elem_size;
    size_t    len;
    size_t    cap;
    RuneZone *zone;  /* optional zone for allocations */
} RuneArray;

/* Create a new dynamic array with given element size. */
RuneArray *array_new(size_t elem_size);

/* Push an element (copies elem_size bytes). */
void       array_push(RuneArray *a, void *elem);

/* Get pointer to element at index. Returns NULL if out of bounds. */
void      *array_get(RuneArray *a, size_t index);

/* Set element at index (copies elem_size bytes). */
void       array_set(RuneArray *a, size_t index, void *elem);

/* Get length. */
size_t     array_len(RuneArray *a);

/* Remove and return the last element. Returns NULL if empty. */
void      *array_pop(RuneArray *a);

/* Free the array (does NOT free elements themselves). */
void       array_free(RuneArray *a);

/*=== Map (hash table with string keys) ===*/

typedef struct RuneMapEntry {
    char              *key;
    void              *val;
    struct RuneMapEntry *next;  /* chaining for collisions */
} RuneMapEntry;

typedef struct RuneMap {
    RuneMapEntry **buckets;
    size_t         bucket_count;
    size_t         len;
    size_t         val_size;   /* size of stored values */
} RuneMap;

/* Create a new map. val_size is the size of each value in bytes. */
RuneMap *map_new(size_t val_size);

/* Insert a key-value pair. Copies val_size bytes from val. 
   Replaces existing value if key already present. */
void     map_put(RuneMap *m, const char *key, void *val);

/* Get pointer to value for key. Returns NULL if not found. */
void    *map_get(RuneMap *m, const char *key);

/* Check if key exists. */
bool     map_contains(RuneMap *m, const char *key);

/* Remove a key. Does nothing if key not present. */
void     map_remove(RuneMap *m, const char *key);

/* Number of entries. */
size_t   map_len(RuneMap *m);

/* Free the map and all keys/values. */
void     map_free(RuneMap *m);

/*=== JSON value (zone-based, zero heap allocation) ===*/

typedef enum {
    JSON_NULL,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT,
} RuneJsonType;

typedef struct RuneJsonValue {
    RuneJsonType type;

    union {
        bool     bool_val;
        double   number_val;
        struct {
            const char *data;
            size_t      len;
        } string_val;
        struct {
            struct RuneJsonValue *items;
            size_t                count;
        } array_val;
        struct {
            char                **keys;
            struct RuneJsonValue *values;
            size_t                count;
        } object_val;
    } data;
} RuneJsonValue;

/* Parse JSON from a buffer. All allocations come from the zone. */
RuneJsonValue *json_parse(const char *json, size_t len, RuneZone *zone);

/* Navigate an object by key. Returns NULL if not found. */
RuneJsonValue *json_get(RuneJsonValue *v, const char *key);

/* Index into an array. Returns NULL if out of bounds. */
RuneJsonValue *json_index(RuneJsonValue *v, size_t index);

/* Extract value as string. Returns NULL if not a string. */
const char    *json_as_string(RuneJsonValue *v);

/* Extract value as number. Returns 0.0 if not a number. */
double         json_as_number(RuneJsonValue *v);

/* Extract value as bool. Returns false if not a bool. */
bool           json_as_bool(RuneJsonValue *v);

/* Check if value is null. */
bool           json_is_null(RuneJsonValue *v);

/* Check if value is an object. */
bool           json_is_object(RuneJsonValue *v);

/* Check if value is an array. */
bool           json_is_array(RuneJsonValue *v);

/* Check if value is a string. */
bool           json_is_string(RuneJsonValue *v);

/* Check if value is a number. */
bool           json_is_number(RuneJsonValue *v);

/* Check if value is a bool. */
bool           json_is_bool(RuneJsonValue *v);

/*=== Time ===*/

/* Sleep for `ms` milliseconds (uses OS sleep, blocks calling thread). */
void   time_sleep_ms(int ms);

/* Get current time in milliseconds since Unix epoch. */
int64_t time_now_ms(void);

/*=== Panic ===*/

/* Unrecoverable error — prints message and aborts. */
void rune_panic(const char *msg);

/*=== GLTK Compatibility ===*/

/* GLTK-style print with automatic type detection.
   Accepts variable number of arguments (currently just prints them). */
void rune_gltk_print(const char *s, ...);

#endif /* RUNE_STD_H */
