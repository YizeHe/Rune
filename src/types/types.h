/*=== types.h — Type system public API for the Rune compiler ===*/

#ifndef RUNE_TYPES_H
#define RUNE_TYPES_H

#include "../rune_core.h"
#include "../token.h"
#include "../ast.h"

/*=== Type table management ===*/
void    type_table_init(Arena *arena);
Type   *type_table_lookup(const char *name);
void    type_table_insert(Type *type);
Type   *type_table_get_primitive(TypeKind kind);

/*=== Type creation helpers ===*/
Type   *make_primitive_type(TypeKind kind);
Type   *make_ptr_type(Type *inner);
Type   *make_ref_type(Type *inner, bool is_mut);
Type   *make_owned_type(Type *inner);
Type   *make_box_type(Type *inner);
Type   *make_array_type(Type *inner, int64_t size);
Type   *make_slice_type(Type *inner);
Type   *make_map_type(Type *key, Type *val);
Type   *make_fn_type(Type **params, int param_count, Type *ret);
Type   *make_struct_type(const char *name,
                         char **field_names, Type **field_types, int count,
                         char **generic_params, int generic_count);
Type   *make_enum_type(const char *name,
                       char **variant_names, Type ***variant_types,
                       int *variant_type_counts, int variant_count,
                       char **generic_params, int generic_count);
Type   *make_trait_type(const char *name,
                        char **method_names, Type **method_types, int count);
Type   *make_generic_type(const char *name);
Type   *make_tuple_type(Type **types, int count);

/*=== Type operations ===*/
bool    type_eq(Type *a, Type *b);
bool    type_is_assignable(Type *from, Type *to);
bool    type_is_numeric(Type *t);
bool    type_is_integer(Type *t);
bool    type_is_signed(Type *t);
bool    type_is_copy(Type *t);
bool    type_needs_drop(Type *t);
bool    type_implements_trait(Type *t, const char *trait_name);
Type   *type_common_supertype(Type *a, Type *b);
size_t  type_size(Type *t);
size_t  type_align(Type *t);
char   *type_to_string(Type *t);
Type   *type_monomorphize(Type *generic_type, Type **arg_types, int arg_count);

/*=== Trait system ===*/
void    type_register_impl(Type *target, const char *trait_name);
Type   *type_find_method(Type *t, const char *method_name);
void    type_register_method(Type *owner, const char *name, Type *fn_type);

/*=== Registration of built-in types and traits ===*/
void    register_builtin_types(Arena *arena);
void    register_builtin_traits(Arena *arena);

/*=== Check if a type is Result<T,E> or Option<T> ===*/
bool    type_is_result(Type *t);
bool    type_is_option(Type *t);
Type   *type_unwrap_result_ok(Type *t);  /* extract T from Result<T,E> */
Type   *type_unwrap_result_err(Type *t); /* extract E from Result<T,E> */
Type   *type_unwrap_option(Type *t);     /* extract T from Option<T> */

#endif /* RUNE_TYPES_H */
