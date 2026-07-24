/*=== types.c — Type system implementation for the Rune compiler ===*/

#include "types.h"
#include <inttypes.h>

/*=== Internal type table (hash table with chaining) ===*/
#define TYPE_TABLE_BITS 8
#define TYPE_TABLE_SIZE (1 << TYPE_TABLE_BITS)

typedef struct TypeEntry {
    char       *name;
    Type       *type;
    struct TypeEntry *next;
} TypeEntry;

static TypeEntry *type_table[TYPE_TABLE_SIZE];
static Arena     *type_arena = NULL;

/* djb2 hash */
static unsigned hash_str(const char *s) {
    unsigned h = 5381;
    int c;
    while ((c = (unsigned char)*s++))
        h = ((h << 5) + h) + c;
    return h;
}

static unsigned slot_of(const char *name) {
    return hash_str(name) & (TYPE_TABLE_SIZE - 1);
}

/*=== Trait implementation registry ===*/
typedef struct TraitImplEntry {
    Type       *target_type;
    char       *trait_name;
    struct TraitImplEntry *next;
} TraitImplEntry;

static TraitImplEntry *trait_impls[TYPE_TABLE_SIZE];

/*=== Method registry (for struct/enum methods) ===*/
#define METHOD_HASH_SIZE 64

typedef struct MethodEntry {
    char       *method_name;
    Type       *method_type;   /* function type */
    struct MethodEntry *next;
} MethodEntry;

typedef struct TypeMethodTable {
    Type       *owner_type;
    MethodEntry *methods[METHOD_HASH_SIZE];
    struct TypeMethodTable *next;
} TypeMethodTable;

static TypeMethodTable *method_tables = NULL;

/*=== Forward declarations ===*/
static Type *alloc_type(void);

/*=== Type table management ===*/

void type_table_init(Arena *arena) {
    type_arena = arena;
    for (int i = 0; i < TYPE_TABLE_SIZE; i++) {
        type_table[i] = NULL;
        trait_impls[i] = NULL;
    }
    method_tables = NULL;
}

Type *type_table_lookup(const char *name) {
    unsigned slot = slot_of(name);
    for (TypeEntry *e = type_table[slot]; e; e = e->next) {
        if (strcmp(e->name, name) == 0)
            return e->type;
    }
    return NULL;
}

void type_table_insert(Type *type) {
    if (!type || !type->name) return;
    unsigned slot = slot_of(type->name);
    TypeEntry *e = arena_alloc(type_arena, sizeof(TypeEntry));
    e->name = type->name;
    e->type = type;
    e->next = type_table[slot];
    type_table[slot] = e;
}

Type *type_table_get_primitive(TypeKind kind) {
    /* Look up by kind — linear scan over known primitives */
    static const char *prim_names[] = {
        "void", "bool", "i8", "i16", "i32", "i64",
        "u8", "u16", "u32", "u64",
        "f32", "f64", "str", "char", "usize",
        NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
    };
    if ((int)kind >= 0 && (int)kind < (int)(sizeof(prim_names)/sizeof(prim_names[0]))
        && prim_names[kind])
        return type_table_lookup(prim_names[kind]);
    return NULL;
}

/*=== Internal helpers ===*/

static Type *alloc_type(void) {
    Type *t = arena_alloc(type_arena, sizeof(Type));
    memset(t, 0, sizeof(Type));
    t->loc = LOC_NONE;
    return t;
}

void type_register_method(Type *owner, const char *name, Type *fn_type) {
    /* Find or create method table for this owner type */
    TypeMethodTable *mt = method_tables;
    while (mt) {
        if (mt->owner_type == owner) break;
        mt = mt->next;
    }
    if (!mt) {
        mt = arena_alloc(type_arena, sizeof(TypeMethodTable));
        memset(mt, 0, sizeof(TypeMethodTable));
        mt->owner_type = owner;
        mt->next = method_tables;
        method_tables = mt;
    }

    unsigned slot = hash_str(name) & (METHOD_HASH_SIZE - 1);
    MethodEntry *me = arena_alloc(type_arena, sizeof(MethodEntry));
    me->method_name = arena_strdup(type_arena, name);
    me->method_type = fn_type;
    me->next = mt->methods[slot];
    mt->methods[slot] = me;
}

static Type *find_method_internal(Type *t, const char *name) {
    for (TypeMethodTable *mt = method_tables; mt; mt = mt->next) {
        if (mt->owner_type == t) {
            unsigned slot = hash_str(name) & (METHOD_HASH_SIZE - 1);
            for (MethodEntry *me = mt->methods[slot]; me; me = me->next) {
                if (strcmp(me->method_name, name) == 0)
                    return me->method_type;
            }
            break;
        }
    }
    return NULL;
}

/*=== Register built-in primitive types ===*/

void register_builtin_types(Arena *arena) {
    if (!type_arena) type_table_init(arena);

    struct { TypeKind kind; const char *name; size_t size; size_t align; bool is_copy; } prims[] = {
        {TY_VOID,  "void",  0, 1, true},
        {TY_BOOL,  "bool",  1, 1, true},
        {TY_I8,    "i8",    1, 1, true},
        {TY_I16,   "i16",   2, 2, true},
        {TY_I32,   "i32",   4, 4, true},
        {TY_I64,   "i64",   8, 8, true},
        {TY_U8,    "u8",    1, 1, true},
        {TY_U16,   "u16",   2, 2, true},
        {TY_U32,   "u32",   4, 4, true},
        {TY_U64,   "u64",   8, 8, true},
        {TY_F32,   "f32",   4, 4, true},
        {TY_F64,   "f64",   8, 8, true},
        {TY_STR,   "str",  16, 8, false},
        {TY_CHAR,  "char",  4, 4, true},
        {TY_USIZE, "usize", 8, 8, true},
    };
    int n = sizeof(prims) / sizeof(prims[0]);
    for (int i = 0; i < n; i++) {
        Type *t = alloc_type();
        t->kind     = prims[i].kind;
        t->name     = arena_strdup(arena, prims[i].name);
        t->size     = prims[i].size;
        t->align    = prims[i].align;
        t->is_copy  = prims[i].is_copy;
        t->needs_drop = !prims[i].is_copy;
        t->is_sync  = true;
        t->is_send  = true;
        type_table_insert(t);
    }

    /* Register well-known generic type constructors (as named types) */
    const char *builtin_generics[] = {
        "Option", "Result", "Array", "Map", "Slice", "Box"
    };
    for (int i = 0; i < 6; i++) {
        Type *t = alloc_type();
        t->kind = TY_GENERIC;
        t->name = arena_strdup(arena, builtin_generics[i]);
        t->is_copy = false;
        t->needs_drop = false;
        t->is_sync = true;
        t->is_send = true;
        type_table_insert(t);
    }
}

/*=== Register built-in traits ===*/

void register_builtin_traits(Arena *arena) {
    if (!type_arena) type_table_init(arena);

    const char *traits[] = {
        "Drop", "Copy", "Clone", "Sync", "Send",
        "Display", "Debug", "Iterator", "Comparable"
    };
    for (int i = 0; i < 9; i++) {
        /* Avoid duplicate registration */
        if (type_table_lookup(traits[i])) continue;

        Type *t = alloc_type();
        t->kind = TY_TRAIT;
        t->name = arena_strdup(arena, traits[i]);
        t->methods.names = NULL;
        t->methods.sig_types = NULL;
        t->methods.count = 0;
        type_table_insert(t);
    }
}

/*=== Type creation helpers ===*/

Type *make_primitive_type(TypeKind kind) {
    Type *existing = type_table_get_primitive(kind);
    if (existing) return existing;
    /* Fallback: create a new primitive type */
    Type *t = alloc_type();
    t->kind = kind;
    t->name = arena_strdup(type_arena, "<primitive>");
    t->is_copy = true;
    t->needs_drop = false;
    t->is_sync = true;
    t->is_send = true;
    return t;
}

Type *make_ptr_type(Type *inner) {
    Type *t = alloc_type();
    t->kind  = TY_PTR;
    t->inner = inner;
    t->size  = 8;
    t->align = 8;
    t->is_copy = true;
    t->needs_drop = false;
    t->is_sync = false;  /* raw pointers not Sync by default */
    t->is_send = true;
    return t;
}

Type *make_ref_type(Type *inner, bool is_mut) {
    Type *t = alloc_type();
    t->kind  = is_mut ? TY_MUT_REF : TY_REF;
    t->inner = inner;
    t->size  = 8;
    t->align = 8;
    t->is_copy = true;
    t->needs_drop = false;
    t->is_sync = !is_mut; /* &T is Sync, &mut T is not */
    t->is_send = !is_mut;
    return t;
}

Type *make_owned_type(Type *inner) {
    Type *t = alloc_type();
    t->kind  = TY_OWNED;
    t->inner = inner;
    t->size  = 8;
    t->align = 8;
    t->is_copy = false;
    t->needs_drop = true;  /* owned values need cleanup */
    t->is_sync = false;
    t->is_send = true;
    return t;
}

Type *make_box_type(Type *inner) {
    Type *t = alloc_type();
    t->kind  = TY_BOX;
    t->inner = inner;
    t->size  = 8;
    t->align = 8;
    t->is_copy = false;
    t->needs_drop = true;  /* Box<T> needs heap free */
    t->is_sync = false;
    t->is_send = true;
    return t;
}

Type *make_array_type(Type *inner, int64_t size) {
    Type *t = alloc_type();
    t->kind  = TY_ARRAY;
    t->inner = inner;
    t->size  = type_size(inner) * (size_t)size;
    t->align = type_align(inner);
    t->is_copy = inner->is_copy;
    t->needs_drop = inner->needs_drop;
    t->is_sync = inner->is_sync;
    t->is_send = inner->is_send;
    return t;
}

Type *make_slice_type(Type *inner) {
    Type *t = alloc_type();
    t->kind  = TY_SLICE;
    t->inner = inner;
    t->size  = 16;  /* pointer + length */
    t->align = 8;
    t->is_copy = true;
    t->needs_drop = false;
    t->is_sync = inner->is_sync;
    t->is_send = inner->is_send;
    return t;
}

Type *make_map_type(Type *key, Type *val) {
    Type *t = alloc_type();
    t->kind     = TY_MAP;
    t->key_type = key;
    t->val_type = val;
    t->size     = 8;  /* pointer to map internals */
    t->align    = 8;
    t->is_copy  = false;
    t->needs_drop = true;
    t->is_sync  = false;
    t->is_send  = key->is_send && val->is_send;
    return t;
}

Type *make_fn_type(Type **params, int param_count, Type *ret) {
    Type *t = alloc_type();
    t->kind        = TY_FN;
    t->params      = params;
    t->param_count = param_count;
    t->ret_type    = ret;
    t->size        = 8;   /* function pointer */
    t->align       = 8;
    t->is_copy     = true;
    t->needs_drop  = false;
    t->is_sync     = true;
    t->is_send     = true;
    return t;
}

Type *make_struct_type(const char *name,
                       char **field_names, Type **field_types, int count,
                       char **generic_params, int generic_count) {
    Type *existing = type_table_lookup(name);
    if (existing && existing->kind == TY_STRUCT) return existing;

    Type *t = alloc_type();
    t->kind        = TY_STRUCT;
    t->name        = arena_strdup(type_arena, name);
    t->fields.names = field_names;
    t->fields.types = field_types;
    t->fields.count = count;
    t->generic_params = generic_params;
    t->generic_count  = generic_count;
    t->is_copy = false;
    t->needs_drop = false;
    t->is_sync = true;
    t->is_send = true;

    /* Compute struct size and alignment */
    size_t total_size = 0;
    size_t max_align  = 1;
    bool   any_needs_drop = false;
    bool   all_sync = true;
    bool   all_send = true;
    for (int i = 0; i < count; i++) {
        size_t fa = type_align(field_types[i]);
        size_t fs = type_size(field_types[i]);
        if (fa > max_align) max_align = fa;
        /* Align current offset */
        total_size = (total_size + fa - 1) & ~(fa - 1);
        total_size += fs;
        if (field_types[i]->needs_drop) any_needs_drop = true;
        if (!field_types[i]->is_sync) all_sync = false;
        if (!field_types[i]->is_send) all_send = false;
    }
    /* Final alignment */
    total_size = (total_size + max_align - 1) & ~(max_align - 1);
    t->size  = total_size > 0 ? total_size : 1;
    t->align = max_align;
    t->needs_drop = any_needs_drop;
    t->is_sync = all_sync;
    t->is_send = all_send;

    type_table_insert(t);
    return t;
}

Type *make_enum_type(const char *name,
                     char **variant_names, Type ***variant_types,
                     int *variant_type_counts, int variant_count,
                     char **generic_params, int generic_count) {
    Type *existing = type_table_lookup(name);
    if (existing && existing->kind == TY_ENUM) return existing;

    Type *t = alloc_type();
    t->kind        = TY_ENUM;
    t->name        = arena_strdup(type_arena, name);
    t->generic_params = generic_params;
    t->generic_count  = generic_count;
    t->is_copy = false;
    t->needs_drop = false;

    /* Compute enum size: tag + max variant payload, aligned */
    size_t max_payload = 0;
    size_t max_align   = 4; /* tag is i32 */
    bool any_needs_drop = false;
    for (int i = 0; i < variant_count; i++) {
        size_t payload = 0;
        size_t valign  = 1;
        for (int j = 0; j < variant_type_counts[i]; j++) {
            Type *vt = variant_types[i][j];
            size_t fa = type_align(vt);
            size_t fs = type_size(vt);
            if (fa > valign) valign = fa;
            payload = (payload + fa - 1) & ~(fa - 1);
            payload += fs;
            if (vt->needs_drop) any_needs_drop = true;
        }
        payload = (payload + valign - 1) & ~(valign - 1);
        if (payload > max_payload) max_payload = payload;
        if (valign > max_align) max_align = valign;
    }
    t->size  = ((4 + max_align - 1) & ~(max_align - 1)) + max_payload;
    t->size  = (t->size + max_align - 1) & ~(max_align - 1);
    if (t->size == 0) t->size = 4;
    t->align = max_align;
    t->needs_drop = any_needs_drop;

    /* Store variant names and type counts */
    /* We use fields array as a scratch to remember variant info */
    t->fields.names = variant_names;
    t->fields.count = variant_count;
    t->fields.types = NULL; /* we'll need a different storage for variant types */
    t->fields.has_defaults = false; /* placeholder */
    t->is_sync = true;
    t->is_send = true;

    type_table_insert(t);
    return t;
}

Type *make_trait_type(const char *name,
                      char **method_names, Type **method_types, int count) {
    Type *existing = type_table_lookup(name);
    if (existing && existing->kind == TY_TRAIT) return existing;

    Type *t = alloc_type();
    t->kind        = TY_TRAIT;
    t->name        = arena_strdup(type_arena, name);
    t->methods.names     = method_names;
    t->methods.sig_types = method_types;
    t->methods.count     = count;
    t->size  = 0;
    t->align = 1;
    t->is_copy = true;
    t->needs_drop = false;
    type_table_insert(t);
    return t;
}

Type *make_generic_type(const char *name) {
    Type *existing = type_table_lookup(name);
    if (existing && existing->kind == TY_GENERIC) return existing;

    Type *t = alloc_type();
    t->kind = TY_GENERIC;
    t->name = arena_strdup(type_arena, name);
    t->size = 0;
    t->align = 1;
    t->is_copy = false;
    t->needs_drop = false;
    type_table_insert(t);
    return t;
}

Type *make_tuple_type(Type **types, int count) {
    Type *t = alloc_type();
    t->kind = TY_TUPLE;
    t->params = types;
    t->param_count = count;

    /* Compute tuple layout: same as struct with anonymous fields */
    size_t total_size = 0;
    size_t max_align  = 1;
    bool any_needs_drop = false;
    bool all_sync = true, all_send = true;
    for (int i = 0; i < count; i++) {
        size_t fa = type_align(types[i]);
        size_t fs = type_size(types[i]);
        if (fa > max_align) max_align = fa;
        total_size = (total_size + fa - 1) & ~(fa - 1);
        total_size += fs;
        if (types[i]->needs_drop) any_needs_drop = true;
        if (!types[i]->is_sync) all_sync = false;
        if (!types[i]->is_send) all_send = false;
    }
    total_size = (total_size + max_align - 1) & ~(max_align - 1);
    t->size  = total_size > 0 ? total_size : 1;
    t->align = max_align;
    t->needs_drop = any_needs_drop;
    t->is_sync = all_sync;
    t->is_send = all_send;
    return t;
}

/*=== Type eq comparison ===*/

bool type_eq(Type *a, Type *b) {
    if (!a || !b) return a == b;
    if (a == b) return true;

    /* Named types: compare by kind+name for structural/semantic types */
    if (a->kind != b->kind) return false;

    switch (a->kind) {
    case TY_VOID: case TY_BOOL:
    case TY_I8: case TY_I16: case TY_I32: case TY_I64:
    case TY_U8: case TY_U16: case TY_U32: case TY_U64:
    case TY_F32: case TY_F64: case TY_STR: case TY_CHAR:
    case TY_USIZE: case TY_NULL:
        return true;

    case TY_PTR:
    case TY_REF:
    case TY_MUT_REF:
    case TY_OWNED:
    case TY_BOX:
        return type_eq(a->inner, b->inner);

    case TY_ARRAY:
        if (a->size != b->size) return false;
        return type_eq(a->inner, b->inner);

    case TY_SLICE:
        return type_eq(a->inner, b->inner);

    case TY_MAP:
        return type_eq(a->key_type, b->key_type) && type_eq(a->val_type, b->val_type);

    case TY_FN: {
        if (a->param_count != b->param_count) return false;
        for (int i = 0; i < a->param_count; i++) {
            if (!type_eq(a->params[i], b->params[i])) return false;
        }
        return type_eq(a->ret_type, b->ret_type);
    }

    case TY_STRUCT:
    case TY_ENUM:
    case TY_TRAIT:
    case TY_GENERIC:
        /* Named types: compare by name pointer equality */
        if (a->name && b->name) return strcmp(a->name, b->name) == 0;
        return a == b;

    case TY_TUPLE:
        if (a->param_count != b->param_count) return false;
        for (int i = 0; i < a->param_count; i++) {
            if (!type_eq(a->params[i], b->params[i])) return false;
        }
        return true;

    case TY_ERROR:
    case TY_UNKNOWN:
        return true; /* error types unify with anything for recovery */

    default:
        return a == b;
    }
}

/*=== Type assignability ===*/

bool type_is_assignable(Type *from, Type *to) {
    if (!from || !to) return true; /* error types */
    if (type_eq(from, to)) return true;
    if (from->kind == TY_ERROR || to->kind == TY_ERROR) return true;
    if (from->kind == TY_UNKNOWN || to->kind == TY_UNKNOWN) return true;
    if (from->kind == TY_NULL) return to->kind == TY_PTR || to->kind == TY_OWNED || to->kind == TY_BOX;

    /* Numeric widening */
    /* i8 -> i16 -> i32 -> i64 -> f32 -> f64 */
    /* u8 -> u16 -> u32 -> u64 -> f32 -> f64 */
    /* Unsigned to signed of larger size is allowed */
    if (type_is_numeric(from) && type_is_numeric(to)) {
        /* Same signedness: must be widening */
        if (type_is_signed(from) == type_is_signed(to)) {
            return type_size(from) <= type_size(to);
        }
        /* Unsigned to signed: only if signed is strictly larger */
        if (!type_is_signed(from) && type_is_signed(to)) {
            /* u32 can go to i64 (same size is risky but allowed for convenience) */
            return type_size(from) <= type_size(to);
        }
        /* Signed to unsigned: not allowed implicitly */
        return false;
    }

    /* Reference coercion: &mut T -> &T */
    if (from->kind == TY_MUT_REF && to->kind == TY_REF) {
        return type_eq(from->inner, to->inner);
    }

    /* owned T -> &T */
    if (from->kind == TY_OWNED && to->kind == TY_REF) {
        return type_eq(from->inner, to->inner);
    }

    /* Box<T> -> &T (auto-deref) */
    if (from->kind == TY_BOX && to->kind == TY_REF) {
        return type_eq(from->inner, to->inner);
    }

    /* &T -> *const T (unsafe context, but allowed) */
    if (from->kind == TY_REF && to->kind == TY_PTR) {
        return type_eq(from->inner, to->inner);
    }

    return false;
}

/*=== Type predicates ===*/

bool type_is_numeric(Type *t) {
    if (!t) return false;
    switch (t->kind) {
    case TY_I8: case TY_I16: case TY_I32: case TY_I64:
    case TY_U8: case TY_U16: case TY_U32: case TY_U64:
    case TY_F32: case TY_F64:
    case TY_USIZE:
        return true;
    default:
        return false;
    }
}

bool type_is_integer(Type *t) {
    if (!t) return false;
    switch (t->kind) {
    case TY_I8: case TY_I16: case TY_I32: case TY_I64:
    case TY_U8: case TY_U16: case TY_U32: case TY_U64:
    case TY_USIZE:
        return true;
    default:
        return false;
    }
}

bool type_is_signed(Type *t) {
    if (!t) return false;
    switch (t->kind) {
    case TY_I8: case TY_I16: case TY_I32: case TY_I64:
    case TY_F32: case TY_F64:
        return true;
    default:
        return false;
    }
}

bool type_is_copy(Type *t) {
    if (!t) return false;
    return t->is_copy;
}

bool type_needs_drop(Type *t) {
    if (!t) return false;
    return t->needs_drop;
}

/*=== Trait implementation checking ===*/

bool type_implements_trait(Type *t, const char *trait_name) {
    if (!t || !trait_name) return false;

    /* Built-in trait shortcuts */
    if (strcmp(trait_name, "Copy") == 0) return t->is_copy;
    if (strcmp(trait_name, "Drop") == 0) return t->needs_drop;
    if (strcmp(trait_name, "Sync") == 0)  return t->is_sync;
    if (strcmp(trait_name, "Send") == 0)  return t->is_send;

    /* Auto-implementations for primitive types */
    if (strcmp(trait_name, "Debug") == 0) return true;  /* all types have Debug */
    if (strcmp(trait_name, "Display") == 0) return true; /* all types have Display */
    if (strcmp(trait_name, "Clone") == 0) return true;  /* all types have Clone */

    /* Check registered impls */
    unsigned slot = hash_str(t->name ? t->name : "") & (TYPE_TABLE_SIZE - 1);
    for (TraitImplEntry *e = trait_impls[slot]; e; e = e->next) {
        if (e->target_type == t && strcmp(e->trait_name, trait_name) == 0)
            return true;
    }

    return false;
}

Type *type_common_supertype(Type *a, Type *b) {
    if (!a || !b) return NULL;
    if (type_eq(a, b)) return a;

    if (type_is_numeric(a) && type_is_numeric(b)) {
        /* Return the wider type */
        if (type_size(a) >= type_size(b)) return a;
        return b;
    }

    return NULL;
}

/*=== Type size and alignment ===*/

size_t type_size(Type *t) {
    if (!t) return 0;
    return t->size;
}

size_t type_align(Type *t) {
    if (!t) return 1;
    return t->align;
}

/*=== Type to string conversion ===*/

static void type_to_string_inner(StrBuf *sb, Type *t) {
    if (!t) { sb_append(sb, "<null>"); return; }

    switch (t->kind) {
    case TY_VOID:   sb_append(sb, "void");  break;
    case TY_BOOL:   sb_append(sb, "bool");  break;
    case TY_I8:     sb_append(sb, "i8");    break;
    case TY_I16:    sb_append(sb, "i16");   break;
    case TY_I32:    sb_append(sb, "i32");   break;
    case TY_I64:    sb_append(sb, "i64");   break;
    case TY_U8:     sb_append(sb, "u8");    break;
    case TY_U16:    sb_append(sb, "u16");   break;
    case TY_U32:    sb_append(sb, "u32");   break;
    case TY_U64:    sb_append(sb, "u64");   break;
    case TY_F32:    sb_append(sb, "f32");   break;
    case TY_F64:    sb_append(sb, "f64");   break;
    case TY_STR:    sb_append(sb, "str");   break;
    case TY_CHAR:   sb_append(sb, "char");  break;
    case TY_USIZE:  sb_append(sb, "usize"); break;
    case TY_NULL:   sb_append(sb, "null");  break;
    case TY_ERROR:  sb_append(sb, "<error>"); break;
    case TY_UNKNOWN: sb_append(sb, "<unknown>"); break;

    case TY_PTR:
        sb_append(sb, "*");
        type_to_string_inner(sb, t->inner);
        break;

    case TY_REF:
        sb_append(sb, "&");
        type_to_string_inner(sb, t->inner);
        break;

    case TY_MUT_REF:
        sb_append(sb, "&mut ");
        type_to_string_inner(sb, t->inner);
        break;

    case TY_OWNED:
        sb_append(sb, "owned ");
        type_to_string_inner(sb, t->inner);
        break;

    case TY_BOX:
        sb_append(sb, "Box<");
        type_to_string_inner(sb, t->inner);
        sb_append(sb, ">");
        break;

    case TY_ARRAY:
        sb_append(sb, "[");
        {
            /* Calculate array size from type */
            int64_t count = (t->inner && t->inner->size > 0)
                ? (int64_t)(t->size / t->inner->size) : 0;
            type_to_string_inner(sb, t->inner);
            sb_append(sb, "; ");
            sb_append_int(sb, count);
            sb_append(sb, "]");
        }
        break;

    case TY_SLICE:
        sb_append(sb, "[]");
        type_to_string_inner(sb, t->inner);
        break;

    case TY_MAP:
        sb_append(sb, "Map<");
        type_to_string_inner(sb, t->key_type);
        sb_append(sb, ", ");
        type_to_string_inner(sb, t->val_type);
        sb_append(sb, ">");
        break;

    case TY_FN:
        sb_append(sb, "fn(");
        for (int i = 0; i < t->param_count; i++) {
            if (i > 0) sb_append(sb, ", ");
            type_to_string_inner(sb, t->params[i]);
        }
        sb_append(sb, ")");
        if (t->ret_type && t->ret_type->kind != TY_VOID) {
            sb_append(sb, " -> ");
            type_to_string_inner(sb, t->ret_type);
        }
        break;

    case TY_STRUCT:
    case TY_ENUM:
    case TY_TRAIT:
    case TY_GENERIC:
        if (t->name) {
            sb_append(sb, t->name);
            if (t->generic_count > 0) {
                sb_append(sb, "<");
                for (int i = 0; i < t->generic_count; i++) {
                    if (i > 0) sb_append(sb, ", ");
                    sb_append(sb, t->generic_params[i]);
                }
                sb_append(sb, ">");
            }
        } else {
            sb_append(sb, "<anon>");
        }
        break;

    case TY_TUPLE:
        sb_append(sb, "(");
        for (int i = 0; i < t->param_count; i++) {
            if (i > 0) sb_append(sb, ", ");
            type_to_string_inner(sb, t->params[i]);
        }
        if (t->param_count == 1) sb_append(sb, ",");
        sb_append(sb, ")");
        break;

    default:
        sb_append(sb, "<?>");
        break;
    }
}

char *type_to_string(Type *t) {
    StrBuf sb;
    sb_init(&sb);
    type_to_string_inner(&sb, t);
    char *result = arena_strdup(type_arena, sb.data);
    sb_free(&sb);
    return result;
}

/*=== Monomorphization: substitute generic parameters with concrete types ===*/

static Type *monomorphize_subst(Type *t, char **param_names, Type **arg_types, int count) {
    if (!t) return NULL;

    /* If t is a generic parameter, substitute */
    if (t->kind == TY_GENERIC && t->name) {
        for (int i = 0; i < count; i++) {
            if (strcmp(t->name, param_names[i]) == 0)
                return arg_types[i];
        }
    }

    /* For compound types, recursively monomorphize sub-types */
    switch (t->kind) {
    case TY_PTR:
    case TY_REF:
    case TY_MUT_REF:
    case TY_OWNED:
    case TY_BOX: {
        Type *new_inner = monomorphize_subst(t->inner, param_names, arg_types, count);
        if (new_inner == t->inner) return t; /* No change */
        switch (t->kind) {
        case TY_PTR:     return make_ptr_type(new_inner);
        case TY_REF:     return make_ref_type(new_inner, false);
        case TY_MUT_REF: return make_ref_type(new_inner, true);
        case TY_OWNED:   return make_owned_type(new_inner);
        case TY_BOX:     return make_box_type(new_inner);
        default: break;
        }
        break;
    }

    case TY_ARRAY: {
        Type *new_inner = monomorphize_subst(t->inner, param_names, arg_types, count);
        if (new_inner == t->inner) return t;
        int64_t elem_count = (t->inner->size > 0) ? (int64_t)(t->size / t->inner->size) : 0;
        return make_array_type(new_inner, elem_count);
    }

    case TY_SLICE: {
        Type *new_inner = monomorphize_subst(t->inner, param_names, arg_types, count);
        if (new_inner == t->inner) return t;
        return make_slice_type(new_inner);
    }

    case TY_MAP: {
        Type *new_key = monomorphize_subst(t->key_type, param_names, arg_types, count);
        Type *new_val = monomorphize_subst(t->val_type, param_names, arg_types, count);
        if (new_key == t->key_type && new_val == t->val_type) return t;
        return make_map_type(new_key, new_val);
    }

    case TY_FN: {
        bool changed = false;
        Type **new_params = arena_alloc(type_arena, sizeof(Type*) * t->param_count);
        for (int i = 0; i < t->param_count; i++) {
            new_params[i] = monomorphize_subst(t->params[i], param_names, arg_types, count);
            if (new_params[i] != t->params[i]) changed = true;
        }
        Type *new_ret = monomorphize_subst(t->ret_type, param_names, arg_types, count);
        if (new_ret != t->ret_type) changed = true;
        if (!changed) return t;
        return make_fn_type(new_params, t->param_count, new_ret);
    }

    case TY_TUPLE: {
        bool changed = false;
        Type **new_types = arena_alloc(type_arena, sizeof(Type*) * t->param_count);
        for (int i = 0; i < t->param_count; i++) {
            new_types[i] = monomorphize_subst(t->params[i], param_names, arg_types, count);
            if (new_types[i] != t->params[i]) changed = true;
        }
        if (!changed) return t;
        return make_tuple_type(new_types, t->param_count);
    }

    case TY_STRUCT: {
        /* Monomorphize struct fields */
        if (t->generic_count == 0) return t;
        bool changed = false;
        Type **new_field_types = arena_alloc(type_arena, sizeof(Type*) * t->fields.count);
        for (int i = 0; i < t->fields.count; i++) {
            new_field_types[i] = monomorphize_subst(t->fields.types[i], param_names, arg_types, count);
            if (new_field_types[i] != t->fields.types[i]) changed = true;
        }
        if (!changed) return t;

        /* Create a new monomorphized struct name */
        StrBuf name_sb;
        sb_init(&name_sb);
        sb_append(&name_sb, t->name);
        sb_append(&name_sb, "<");
        for (int i = 0; i < count; i++) {
            if (i > 0) sb_append(&name_sb, ",");
            char *ts = type_to_string(arg_types[i]);
            sb_append(&name_sb, ts);
        }
        sb_append(&name_sb, ">");
        char *new_name = arena_strdup(type_arena, name_sb.data);
        sb_free(&name_sb);

        return make_struct_type(new_name,
                                t->fields.names, new_field_types, t->fields.count,
                                NULL, 0);
    }

    case TY_ENUM: {
        if (t->generic_count == 0) return t;
        /* Monomorphize enum variant types — for now, return as-is
           (full variant type monomorphization requires deeper AST changes) */
        return t;
    }

    default:
        break;
    }

    return t;
}

Type *type_monomorphize(Type *generic_type, Type **arg_types, int arg_count) {
    if (!generic_type) return NULL;
    if (generic_type->generic_count == 0 && generic_type->kind != TY_GENERIC)
        return generic_type;

    /* If generic_type itself is a generic parameter, it should have been resolved */
    if (generic_type->kind == TY_GENERIC && generic_type->generic_count == 0) {
        /* Look up by name with args */
        StrBuf sb;
        sb_init(&sb);
        sb_append(&sb, generic_type->name);
        sb_append(&sb, "<");
        for (int i = 0; i < arg_count; i++) {
            if (i > 0) sb_append(&sb, ",");
            char *ts = type_to_string(arg_types[i]);
            sb_append(&sb, ts);
        }
        sb_append(&sb, ">");
        char *name = arena_strdup(type_arena, sb.data);
        sb_free(&sb);
        Type *existing = type_table_lookup(name);
        if (existing) return existing;

        /* For built-in generic types, create the specialization */
        if (strcmp(generic_type->name, "Option") == 0 && arg_count == 1) {
            /* Create Option<T> as a specialized enum-like type */
            /* We approximate it as a struct with discriminant + value */
            Type *t = alloc_type();
            t->kind = TY_STRUCT;
            t->name = name;
            t->size = type_size(arg_types[0]) + 8; /* discriminant + value */
            t->align = type_align(arg_types[0]) > 8 ? type_align(arg_types[0]) : 8;
            t->is_copy = arg_types[0]->is_copy;
            t->needs_drop = arg_types[0]->needs_drop;
            t->is_sync = arg_types[0]->is_sync;
            t->is_send = arg_types[0]->is_send;
            type_table_insert(t);
            return t;
        }
        if (strcmp(generic_type->name, "Result") == 0 && arg_count == 2) {
            Type *t = alloc_type();
            t->kind = TY_STRUCT;
            t->name = name;
            t->size = (type_size(arg_types[0]) > type_size(arg_types[1])
                       ? type_size(arg_types[0]) : type_size(arg_types[1])) + 8;
            t->align = type_align(arg_types[0]) > type_align(arg_types[1])
                       ? type_align(arg_types[0]) : type_align(arg_types[1]);
            if (t->align < 8) t->align = 8;
            t->is_copy = arg_types[0]->is_copy && arg_types[1]->is_copy;
            t->needs_drop = arg_types[0]->needs_drop || arg_types[1]->needs_drop;
            t->is_sync = arg_types[0]->is_sync && arg_types[1]->is_sync;
            t->is_send = arg_types[0]->is_send && arg_types[1]->is_send;
            type_table_insert(t);
            return t;
        }
        if (strcmp(generic_type->name, "Box") == 0 && arg_count == 1) {
            Type *t = alloc_type();
            t->kind = TY_BOX;
            t->name = name;
            t->inner = arg_types[0];
            t->size = 8;
            t->align = 8;
            t->is_copy = false;
            t->needs_drop = true;
            t->is_sync = false;
            t->is_send = arg_types[0]->is_send;
            type_table_insert(t);
            return t;
        }
        if (strcmp(generic_type->name, "Slice") == 0 && arg_count == 1) {
            return make_slice_type(arg_types[0]);
        }
        if (strcmp(generic_type->name, "Array") == 0 && arg_count == 1) {
            /* Array<T> is generic, but we need a size... default to 0-length */
            return make_array_type(arg_types[0], 0);
        }
        if (strcmp(generic_type->name, "Map") == 0 && arg_count == 2) {
            return make_map_type(arg_types[0], arg_types[1]);
        }
    }

    /* If the generic type has its own generic_params, substitute them */
    if (generic_type->generic_count > 0) {
        return monomorphize_subst(generic_type,
                                  generic_type->generic_params,
                                  arg_types, arg_count);
    }

    return generic_type;
}

/*=== Trait system ===*/

void type_register_impl(Type *target, const char *trait_name) {
    if (!target || !trait_name) return;

    unsigned slot = hash_str(target->name ? target->name : "") & (TYPE_TABLE_SIZE - 1);
    TraitImplEntry *e = arena_alloc(type_arena, sizeof(TraitImplEntry));
    e->target_type = target;
    e->trait_name  = arena_strdup(type_arena, trait_name);
    e->next = trait_impls[slot];
    trait_impls[slot] = e;

    /* If implementing Drop, mark the type */
    if (strcmp(trait_name, "Drop") == 0) {
        target->needs_drop = true;
    }
    if (strcmp(trait_name, "Copy") == 0) {
        target->is_copy = true;
    }
    if (strcmp(trait_name, "Sync") == 0) {
        target->is_sync = true;
    }
    if (strcmp(trait_name, "Send") == 0) {
        target->is_send = true;
    }
}

Type *type_find_method(Type *t, const char *method_name) {
    if (!t || !method_name) return NULL;
    return find_method_internal(t, method_name);
}

/*=== Result and Option type checking helpers ===*/

bool type_is_result(Type *t) {
    if (!t || !t->name) return false;
    /* Check if the type's base name starts with "Result<" */
    return strncmp(t->name, "Result<", 7) == 0;
}

bool type_is_option(Type *t) {
    if (!t || !t->name) return false;
    return strncmp(t->name, "Option<", 7) == 0;
}

Type *type_unwrap_result_ok(Type *t) {
    if (!t) return NULL;
    /* For Result<T,E>, we store T as inner type */
    if (t->inner) return t->inner;
    /* Fallback: try to parse from stored params */
    if (t->params && t->param_count >= 1) return t->params[0];
    return NULL;
}

Type *type_unwrap_result_err(Type *t) {
    if (!t) return NULL;
    if (t->param_count >= 2 && t->params) return t->params[1];
    return NULL;
}

Type *type_unwrap_option(Type *t) {
    if (!t) return NULL;
    if (t->inner) return t->inner;
    if (t->params && t->param_count >= 1) return t->params[0];
    return NULL;
}
