/*=== std_rune.c — Rune standard library implementation ===*/

#include "std_rune.h"
#include "zone.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <ctype.h>
#include <time.h>

#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <windows.h>
#else
  #include <unistd.h>
  #include <sys/time.h>
#endif

/*=== IO ===*/

void std_io_print(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

void std_io_println(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

/* GLTK-compatible print: prints each argument with type dispatching */
void rune_gltk_print(const char *s, ...) {
    if (!s) return;
    /* For now, just print as string */
    printf("%s\n", s);
}

char *std_fs_read_all(const char *path, size_t *len) {
    if (len) *len = 0;

    FILE *f = fopen(path, "rb");
    if (!f) return NULL;

    /* Get file size */
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (fsize < 0) {
        fclose(f);
        return NULL;
    }

    char *buf = (char *)malloc((size_t)fsize + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }

    size_t nread = fread(buf, 1, (size_t)fsize, f);
    fclose(f);

    if (nread != (size_t)fsize && ferror(f)) {
        free(buf);
        return NULL;
    }

    buf[nread] = '\0';
    if (len) *len = nread;
    return buf;
}

bool std_fs_write_all(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;

    size_t nwritten = fwrite(data, 1, len, f);
    fclose(f);

    return nwritten == len;
}

/*=== String ===*/

RuneString rune_string_new(const char *s) {
    if (!s) return (RuneString){NULL, 0};
    size_t n = strlen(s);
    char *data = (char *)malloc(n + 1);
    if (!data) return (RuneString){NULL, 0};
    memcpy(data, s, n + 1);
    return (RuneString){data, n};
}

void rune_string_free(RuneString s) {
    free(s.data);
}

bool rune_string_eq(RuneString a, RuneString b) {
    if (a.len != b.len) return false;
    if (a.data == b.data) return true;
    if (!a.data || !b.data) return false;
    return memcmp(a.data, b.data, a.len) == 0;
}

RuneString rune_string_concat(RuneString a, RuneString b, RuneZone *z) {
    size_t total = a.len + b.len;
    char *data;

    if (z) {
        data = (char *)zone_alloc(z, total + 1);
    } else {
        data = (char *)malloc(total + 1);
    }

    if (!data) return (RuneString){NULL, 0};

    if (a.data && a.len > 0) memcpy(data, a.data, a.len);
    if (b.data && b.len > 0) memcpy(data + a.len, b.data, b.len);
    data[total] = '\0';

    return (RuneString){data, total};
}

RuneString rune_string_slice(RuneString s, size_t start, size_t end) {
    if (start > s.len) start = s.len;
    if (end > s.len) end = s.len;
    if (start > end) return (RuneString){NULL, 0};

    return (RuneString){s.data + start, end - start};
}

/*=== Dynamic Array ===*/

RuneArray *array_new(size_t elem_size) {
    RuneArray *a = (RuneArray *)calloc(1, sizeof(RuneArray));
    if (!a) return NULL;
    a->elem_size = elem_size;
    a->len = 0;
    a->cap = 4;  /* start small */
    a->zone = NULL;
    a->data = malloc(elem_size * a->cap);
    if (!a->data) {
        free(a);
        return NULL;
    }
    return a;
}

static void array_grow(RuneArray *a) {
    size_t new_cap = a->cap * 2;
    if (new_cap < 4) new_cap = 4;

    if (a->zone) {
        /* Zone-based allocation — can't realloc, must alloc new and copy */
        void *new_data = zone_alloc(a->zone, a->elem_size * new_cap);
        if (!new_data) return;
        memcpy(new_data, a->data, a->elem_size * a->len);
        a->data = new_data;
        a->cap = new_cap;
    } else {
        void *new_data = realloc(a->data, a->elem_size * new_cap);
        if (!new_data) return;
        a->data = new_data;
        a->cap = new_cap;
    }
}

void array_push(RuneArray *a, void *elem) {
    if (!a) return;
    if (a->len >= a->cap) {
        array_grow(a);
    }
    if (a->len >= a->cap) return; /* grow failed */
    char *dest = (char *)a->data + a->len * a->elem_size;
    memcpy(dest, elem, a->elem_size);
    a->len++;
}

void *array_get(RuneArray *a, size_t index) {
    if (!a || index >= a->len) return NULL;
    return (char *)a->data + index * a->elem_size;
}

void array_set(RuneArray *a, size_t index, void *elem) {
    if (!a || index >= a->len) return;
    char *dest = (char *)a->data + index * a->elem_size;
    memcpy(dest, elem, a->elem_size);
}

size_t array_len(RuneArray *a) {
    return a ? a->len : 0;
}

void *array_pop(RuneArray *a) {
    if (!a || a->len == 0) return NULL;
    a->len--;
    return (char *)a->data + a->len * a->elem_size;
}

void array_free(RuneArray *a) {
    if (!a) return;
    /* Don't free data if zone-managed */
    if (!a->zone) {
        free(a->data);
    }
    free(a);
}

/*=== Map (hash table) ===*/

/* FNV-1a hash for strings */
static size_t map_hash(const char *key, size_t bucket_count) {
    size_t hash = 14695981039346656037ULL;
    for (const char *p = key; *p; p++) {
        hash ^= (unsigned char)*p;
        hash *= 1099511628211ULL;
    }
    return hash % bucket_count;
}

RuneMap *map_new(size_t val_size) {
    RuneMap *m = (RuneMap *)calloc(1, sizeof(RuneMap));
    if (!m) return NULL;

    m->bucket_count = 16;  /* initial bucket count */
    m->val_size     = val_size;
    m->len          = 0;
    m->buckets      = (RuneMapEntry **)calloc(m->bucket_count, sizeof(RuneMapEntry *));
    if (!m->buckets) {
        free(m);
        return NULL;
    }
    return m;
}

static void map_resize(RuneMap *m) {
    size_t old_count = m->bucket_count;
    RuneMapEntry **old_buckets = m->buckets;

    m->bucket_count *= 2;
    m->buckets = (RuneMapEntry **)calloc(m->bucket_count, sizeof(RuneMapEntry *));
    if (!m->buckets) {
        /* Out of memory — keep old state */
        m->bucket_count = old_count;
        m->buckets = old_buckets;
        return;
    }

    /* Rehash all entries */
    for (size_t i = 0; i < old_count; i++) {
        RuneMapEntry *entry = old_buckets[i];
        while (entry) {
            RuneMapEntry *next = entry->next;
            size_t idx = map_hash(entry->key, m->bucket_count);
            entry->next = m->buckets[idx];
            m->buckets[idx] = entry;
            entry = next;
        }
    }

    free(old_buckets);
}

void map_put(RuneMap *m, const char *key, void *val) {
    if (!m || !key) return;

    /* Resize if load factor > 0.75 */
    if (m->len >= m->bucket_count * 3 / 4) {
        map_resize(m);
    }

    size_t idx = map_hash(key, m->bucket_count);

    /* Check for existing key */
    RuneMapEntry *entry = m->buckets[idx];
    while (entry) {
        if (strcmp(entry->key, key) == 0) {
            /* Replace value */
            memcpy(entry->val, val, m->val_size);
            return;
        }
        entry = entry->next;
    }

    /* Insert new entry */
    entry = (RuneMapEntry *)malloc(sizeof(RuneMapEntry));
    if (!entry) return;

#ifdef _MSC_VER
    entry->key  = _strdup(key);
#else
    entry->key  = strdup(key);
#endif
    entry->val  = malloc(m->val_size);
    if (!entry->key || !entry->val) {
        free(entry->key);
        free(entry->val);
        free(entry);
        return;
    }
    memcpy(entry->val, val, m->val_size);
    entry->next = m->buckets[idx];
    m->buckets[idx] = entry;
    m->len++;
}

void *map_get(RuneMap *m, const char *key) {
    if (!m || !key) return NULL;

    size_t idx = map_hash(key, m->bucket_count);
    RuneMapEntry *entry = m->buckets[idx];
    while (entry) {
        if (strcmp(entry->key, key) == 0) {
            return entry->val;
        }
        entry = entry->next;
    }
    return NULL;
}

bool map_contains(RuneMap *m, const char *key) {
    return map_get(m, key) != NULL;
}

void map_remove(RuneMap *m, const char *key) {
    if (!m || !key) return;

    size_t idx = map_hash(key, m->bucket_count);
    RuneMapEntry **pp = &m->buckets[idx];
    while (*pp) {
        if (strcmp((*pp)->key, key) == 0) {
            RuneMapEntry *entry = *pp;
            *pp = entry->next;
            free(entry->key);
            free(entry->val);
            free(entry);
            m->len--;
            return;
        }
        pp = &(*pp)->next;
    }
}

size_t map_len(RuneMap *m) {
    return m ? m->len : 0;
}

void map_free(RuneMap *m) {
    if (!m) return;
    for (size_t i = 0; i < m->bucket_count; i++) {
        RuneMapEntry *entry = m->buckets[i];
        while (entry) {
            RuneMapEntry *next = entry->next;
            free(entry->key);
            free(entry->val);
            free(entry);
            entry = next;
        }
    }
    free(m->buckets);
    free(m);
}

/*=== JSON Parser ===*/

/* Helper: skip whitespace */
static const char *json_skip_ws(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    return p;
}

/* Forward declare */
static RuneJsonValue *json_parse_value(const char **pp, const char *end, RuneZone *zone);

/* Parse a JSON string (no unicode escapes for simplicity — just basic strings) */
static RuneJsonValue *json_parse_string(const char **pp, const char *end, RuneZone *zone) {
    const char *p = *pp;

    if (p >= end || *p != '"') return NULL;
    p++; /* skip opening quote */

    const char *start = p;
    while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end) {
            p++; /* skip escaped char */
        }
        p++;
    }

    if (p >= end) return NULL; /* unterminated string */
    size_t len = (size_t)(p - start);
    p++; /* skip closing quote */

    RuneJsonValue *v = (RuneJsonValue *)zone_alloc(zone, sizeof(RuneJsonValue));
    if (!v) return NULL;

    v->type = JSON_STRING;
    v->data.string_val.data = start;
    v->data.string_val.len  = len;

    *pp = p;
    return v;
}

/* Parse a JSON number */
static RuneJsonValue *json_parse_number(const char **pp, const char *end, RuneZone *zone) {
    const char *p = *pp;

    /* Simple strtod — note this will also handle negative and floats */
    char *endptr;
    double val = strtod(p, &endptr);

    if (endptr == p) return NULL; /* no digits parsed */

    RuneJsonValue *v = (RuneJsonValue *)zone_alloc(zone, sizeof(RuneJsonValue));
    if (!v) return NULL;

    v->type = JSON_NUMBER;
    v->data.number_val = val;

    *pp = endptr;
    return v;
}

/* Parse a JSON array */
static RuneJsonValue *json_parse_array(const char **pp, const char *end, RuneZone *zone) {
    const char *p = *pp;
    if (p >= end || *p != '[') return NULL;
    p++; /* skip '[' */

    RuneJsonValue *arr = (RuneJsonValue *)zone_alloc(zone, sizeof(RuneJsonValue));
    if (!arr) return NULL;
    arr->type = JSON_ARRAY;
    arr->data.array_val.items = NULL;
    arr->data.array_val.count = 0;

    p = json_skip_ws(p, end);

    if (p < end && *p == ']') {
        p++; /* empty array */
        *pp = p;
        return arr;
    }

    /* Parse elements — first pass: count, second pass: fill */
    const char *scan = p;
    size_t elem_count = 0;

    while (scan < end && *scan != ']') {
        elem_count++;
        /* Skip one value */
        int depth = 0;
        while (scan < end) {
            char c = *scan;
            if (c == '"') {
                scan++;
                while (scan < end && *scan != '"') {
                    if (*scan == '\\') scan++;
                    scan++;
                }
                if (scan < end) scan++;
            } else if (c == '[' || c == '{') {
                depth++;
                scan++;
            } else if (c == ']' || c == '}') {
                depth--;
                scan++;
                if (depth < 0) { scan--; break; }
            } else if (c == ',' && depth == 0) {
                scan++;
                break;
            } else {
                scan++;
            }
        }
        scan = json_skip_ws(scan, end);
        if (scan < end && *scan == ',') scan++;
        scan = json_skip_ws(scan, end);
    }

    arr->data.array_val.items = (RuneJsonValue *)zone_alloc(zone,
        sizeof(RuneJsonValue) * elem_count);
    arr->data.array_val.count = elem_count;

    if (!arr->data.array_val.items) {
        *pp = p;
        return arr;
    }

    for (size_t i = 0; i < elem_count; i++) {
        p = json_skip_ws(p, end);
        RuneJsonValue *elem = json_parse_value(&p, end, zone);
        if (elem) {
            arr->data.array_val.items[i] = *elem;
        } else {
            arr->data.array_val.items[i].type = JSON_NULL;
        }
        p = json_skip_ws(p, end);
        if (p < end && *p == ',') p++;
    }

    p = json_skip_ws(p, end);
    if (p < end && *p == ']') p++;

    *pp = p;
    return arr;
}

/* Parse a JSON object */
static RuneJsonValue *json_parse_object(const char **pp, const char *end, RuneZone *zone) {
    const char *p = *pp;
    if (p >= end || *p != '{') return NULL;
    p++; /* skip '{' */

    RuneJsonValue *obj = (RuneJsonValue *)zone_alloc(zone, sizeof(RuneJsonValue));
    if (!obj) return NULL;
    obj->type = JSON_OBJECT;
    obj->data.object_val.keys   = NULL;
    obj->data.object_val.values = NULL;
    obj->data.object_val.count  = 0;

    p = json_skip_ws(p, end);

    if (p < end && *p == '}') {
        p++; /* empty object */
        *pp = p;
        return obj;
    }

    /* First pass: count key-value pairs */
    const char *scan = p;
    size_t pair_count = 0;

    while (scan < end && *scan != '}') {
        pair_count++;
        /* Skip key string */
        if (*scan == '"') {
            scan++;
            while (scan < end && *scan != '"') {
                if (*scan == '\\') scan++;
                scan++;
            }
            if (scan < end) scan++;
        }
        scan = json_skip_ws(scan, end);
        if (scan < end && *scan == ':') scan++;
        scan = json_skip_ws(scan, end);

        /* Skip value */
        int depth = 0;
        while (scan < end) {
            char c = *scan;
            if (c == '"') {
                scan++;
                while (scan < end && *scan != '"') {
                    if (*scan == '\\') scan++;
                    scan++;
                }
                if (scan < end) scan++;
            } else if (c == '[' || c == '{') {
                depth++;
                scan++;
            } else if (c == ']' || c == '}') {
                depth--;
                scan++;
                if (depth < 0) { scan--; break; }
            } else if (c == ',' && depth == 0) {
                scan++;
                break;
            } else {
                scan++;
            }
        }
        scan = json_skip_ws(scan, end);
        if (scan < end && *scan == ',') scan++;
        scan = json_skip_ws(scan, end);
    }

    obj->data.object_val.keys   = (char **)zone_alloc(zone, sizeof(char *) * pair_count);
    obj->data.object_val.values = (RuneJsonValue *)zone_alloc(zone, sizeof(RuneJsonValue) * pair_count);
    obj->data.object_val.count  = pair_count;

    if (!obj->data.object_val.keys || !obj->data.object_val.values) {
        *pp = p;
        return obj;
    }

    for (size_t i = 0; i < pair_count; i++) {
        p = json_skip_ws(p, end);

        /* Parse key */
        RuneJsonValue *key_v = json_parse_string(&p, end, zone);
        if (key_v) {
            /* Copy key string into zone (slice is into original buffer which may go away) */
            size_t klen = key_v->data.string_val.len;
            char *key_copy = (char *)zone_alloc(zone, klen + 1);
            if (key_copy) {
                memcpy(key_copy, key_v->data.string_val.data, klen);
                key_copy[klen] = '\0';
            }
            obj->data.object_val.keys[i] = key_copy;
        } else {
            obj->data.object_val.keys[i] = NULL;
        }

        p = json_skip_ws(p, end);
        if (p < end && *p == ':') p++;
        p = json_skip_ws(p, end);

        /* Parse value */
        RuneJsonValue *val = json_parse_value(&p, end, zone);
        if (val) {
            obj->data.object_val.values[i] = *val;
        } else {
            obj->data.object_val.values[i].type = JSON_NULL;
        }

        p = json_skip_ws(p, end);
        if (p < end && *p == ',') p++;
    }

    p = json_skip_ws(p, end);
    if (p < end && *p == '}') p++;

    *pp = p;
    return obj;
}

/* Parse any JSON value */
static RuneJsonValue *json_parse_value(const char **pp, const char *end, RuneZone *zone) {
    const char *p = *pp;
    p = json_skip_ws(p, end);

    if (p >= end) return NULL;

    RuneJsonValue *v;

    if (*p == '"') {
        return json_parse_string(&p, end, zone);
    } else if (*p == '{') {
        return json_parse_object(&p, end, zone);
    } else if (*p == '[') {
        return json_parse_array(&p, end, zone);
    } else if (*p == '-' || (*p >= '0' && *p <= '9')) {
        return json_parse_number(&p, end, zone);
    } else if (strncmp(p, "true", 4) == 0) {
        v = (RuneJsonValue *)zone_alloc(zone, sizeof(RuneJsonValue));
        if (v) { v->type = JSON_BOOL; v->data.bool_val = true; }
        p += 4;
        *pp = p;
        return v;
    } else if (strncmp(p, "false", 5) == 0) {
        v = (RuneJsonValue *)zone_alloc(zone, sizeof(RuneJsonValue));
        if (v) { v->type = JSON_BOOL; v->data.bool_val = false; }
        p += 5;
        *pp = p;
        return v;
    } else if (strncmp(p, "null", 4) == 0) {
        v = (RuneJsonValue *)zone_alloc(zone, sizeof(RuneJsonValue));
        if (v) { v->type = JSON_NULL; }
        p += 4;
        *pp = p;
        return v;
    }

    return NULL;
}

RuneJsonValue *json_parse(const char *json, size_t len, RuneZone *zone) {
    if (!json || !zone) return NULL;

    const char *end = json + len;
    const char *p   = json;

    RuneJsonValue *v = json_parse_value(&p, end, zone);
    if (!v) return NULL;

    /* Check for trailing garbage */
    p = json_skip_ws(p, end);
    /* Allowing trailing whitespace is fine */

    return v;
}

RuneJsonValue *json_get(RuneJsonValue *v, const char *key) {
    if (!v || v->type != JSON_OBJECT || !key) return NULL;

    for (size_t i = 0; i < v->data.object_val.count; i++) {
        if (v->data.object_val.keys[i] &&
            strcmp(v->data.object_val.keys[i], key) == 0) {
            return &v->data.object_val.values[i];
        }
    }
    return NULL;
}

RuneJsonValue *json_index(RuneJsonValue *v, size_t index) {
    if (!v || v->type != JSON_ARRAY) return NULL;
    if (index >= v->data.array_val.count) return NULL;
    return &v->data.array_val.items[index];
}

const char *json_as_string(RuneJsonValue *v) {
    if (!v || v->type != JSON_STRING) return NULL;

    /* We need a null-terminated string. The original buffer may still be around,
       but we return a pointer into it. Caller must ensure lifetime. */
    /* For safety, we could alloc from zone, but the spec says zero-copy slices.
       We return the slice pointer — caller is responsible. */
    return v->data.string_val.data;
}

double json_as_number(RuneJsonValue *v) {
    if (!v || v->type != JSON_NUMBER) return 0.0;
    return v->data.number_val;
}

bool json_as_bool(RuneJsonValue *v) {
    if (!v || v->type != JSON_BOOL) return false;
    return v->data.bool_val;
}

bool json_is_null(RuneJsonValue *v) {
    return v && v->type == JSON_NULL;
}

bool json_is_object(RuneJsonValue *v) {
    return v && v->type == JSON_OBJECT;
}

bool json_is_array(RuneJsonValue *v) {
    return v && v->type == JSON_ARRAY;
}

bool json_is_string(RuneJsonValue *v) {
    return v && v->type == JSON_STRING;
}

bool json_is_number(RuneJsonValue *v) {
    return v && v->type == JSON_NUMBER;
}

bool json_is_bool(RuneJsonValue *v) {
    return v && v->type == JSON_BOOL;
}

/*=== Time ===*/

void time_sleep_ms(int ms) {
    if (ms <= 0) return;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)(ms * 1000));
#endif
}

int64_t time_now_ms(void) {
#ifdef _WIN32
    /* Windows: use GetSystemTimeAsFileTime for high precision */
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli;
    uli.LowPart  = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    /* Convert from 100ns intervals since 1601-01-01 to ms since Unix epoch */
    return (int64_t)((uli.QuadPart - 116444736000000000ULL) / 10000ULL);
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
#endif
}

/*=== Panic ===*/

void rune_panic(const char *msg) {
    fprintf(stderr, "\033[1;31mrune panic\033[0m: %s\n", msg ? msg : "unknown error");
    fflush(stderr);
    abort();
}
