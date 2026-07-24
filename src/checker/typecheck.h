/*=== typecheck.h — Type checker public API for the Rune compiler ===*/

#ifndef RUNE_TYPECHECK_H
#define RUNE_TYPECHECK_H

#include "../rune_core.h"
#include "../token.h"
#include "../ast.h"

/*=== Main entry point ===*/
int  typecheck_module(Module *mod);  /* returns 0 on success, non-zero on error */
void typecheck_init(Arena *arena);

/*=== Scope management (used internally) ===*/
void typecheck_push_scope(void);
void typecheck_pop_scope(void);
void typecheck_define(const char *name, Type *type, bool is_mut, SrcLoc loc);
Type *typecheck_lookup(const char *name);
bool  typecheck_is_mut(const char *name);

/*=== Context tracking ===*/
void typecheck_set_return_type(Type *ret_type);
Type *typecheck_get_return_type(void);
int  typecheck_error_count(void);

#endif /* RUNE_TYPECHECK_H */
