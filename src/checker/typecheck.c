/*=== typecheck.c — Type checker implementation for the Rune compiler ===*/

#include "typecheck.h"
#include "../types/types.h"
#include "../token.h"

/*=== Internal data structures ===*/

#define SCOPE_HASH_SIZE 64

typedef struct ScopeEntry {
    char       *name;
    Type       *type;
    bool        is_mut;
    SrcLoc      decl_loc;
    struct ScopeEntry *next;
} ScopeEntry;

typedef struct Scope {
    ScopeEntry  *entries[SCOPE_HASH_SIZE];
    struct Scope *parent;
} Scope;

/*=== Forward declarations of internal helpers ===*/
static Type *alloc_type_internal(void);

/*=== Forward declarations of check functions ===*/
static Type *check_expr(Expr *e);
static void  check_stmt(Stmt *s);
static Type *check_pattern(Pattern *pat, Type *target_type, char ***bound_names, Type ***bound_types, int *bound_count);

/*=== Checker state ===*/
static struct {
    Arena  *arena;
    Scope  *current_scope;
    Type   *current_fn_ret;     /* function return type for return checking */
    Type   *current_fn_type;    /* full function type for ? operator unwrapping */
    int     error_count;
    Module *current_module;
    bool    in_loop;            /* for break/continue - currently unused */
    bool    in_unsafe;          /* for unsafe blocks */
} checker = {0};

/*=== Hash helper ===*/
static unsigned hash_str(const char *s) {
    unsigned h = 5381;
    int c;
    while ((c = (unsigned char)*s++))
        h = ((h << 5) + h) + c;
    return h;
}

/*=== Scope management ===*/

void typecheck_push_scope(void) {
    Scope *s = arena_alloc(checker.arena, sizeof(Scope));
    memset(s, 0, sizeof(Scope));
    s->parent = checker.current_scope;
    checker.current_scope = s;
}

void typecheck_pop_scope(void) {
    if (checker.current_scope)
        checker.current_scope = checker.current_scope->parent;
}

void typecheck_define(const char *name, Type *type, bool is_mut, SrcLoc loc) {
    if (!checker.current_scope || !name || !type) return;

    unsigned slot = hash_str(name) & (SCOPE_HASH_SIZE - 1);

    /* Check for redefinition in current scope */
    for (ScopeEntry *e = checker.current_scope->entries[slot]; e; e = e->next) {
        if (strcmp(e->name, name) == 0) {
            rune_error(loc, "redefinition of '%s'", name);
            checker.error_count++;
            return;
        }
    }

    ScopeEntry *entry = arena_alloc(checker.arena, sizeof(ScopeEntry));
    entry->name     = arena_strdup(checker.arena, name);
    entry->type     = type;
    entry->is_mut   = is_mut;
    entry->decl_loc = loc;
    entry->next     = checker.current_scope->entries[slot];
    checker.current_scope->entries[slot] = entry;
}

Type *typecheck_lookup(const char *name) {
    for (Scope *s = checker.current_scope; s; s = s->parent) {
        unsigned slot = hash_str(name) & (SCOPE_HASH_SIZE - 1);
        for (ScopeEntry *e = s->entries[slot]; e; e = e->next) {
            if (strcmp(e->name, name) == 0)
                return e->type;
        }
    }
    return NULL;
}

bool typecheck_is_mut(const char *name) {
    for (Scope *s = checker.current_scope; s; s = s->parent) {
        unsigned slot = hash_str(name) & (SCOPE_HASH_SIZE - 1);
        for (ScopeEntry *e = s->entries[slot]; e; e = e->next) {
            if (strcmp(e->name, name) == 0)
                return e->is_mut;
        }
    }
    return false;
}

/*=== Context tracking ===*/

void typecheck_set_return_type(Type *ret_type) {
    checker.current_fn_ret = ret_type;
}

Type *typecheck_get_return_type(void) {
    return checker.current_fn_ret;
}

int typecheck_error_count(void) {
    return checker.error_count;
}

/*=== Expression type checking ===*/

static Type *type_for_unary_op(TokenKind op, Type *operand_type, Expr *operand, SrcLoc loc) {
    (void)operand; /* may be used for lvalue checking in the future */
    switch (op) {
    case OP_MINUS:
        if (!type_is_numeric(operand_type)) {
            rune_error(loc, "unary '-' requires numeric operand, found '%s'",
                       type_to_string(operand_type));
            checker.error_count++;
            return operand_type;
        }
        return operand_type;

    case OP_NOT:
        if (operand_type->kind != TY_BOOL) {
            rune_error(loc, "unary '!' requires bool operand, found '%s'",
                       type_to_string(operand_type));
            checker.error_count++;
        }
        return type_table_get_primitive(TY_BOOL);

    case OP_BIT_NOT:
        if (!type_is_integer(operand_type)) {
            rune_error(loc, "unary '~' requires integer operand, found '%s'",
                       type_to_string(operand_type));
            checker.error_count++;
        }
        return operand_type;

    case OP_STAR: { /* dereference */
        if (operand_type->kind != TY_PTR && operand_type->kind != TY_REF &&
            operand_type->kind != TY_MUT_REF && operand_type->kind != TY_OWNED &&
            operand_type->kind != TY_BOX) {
            rune_error(loc, "cannot dereference non-pointer type '%s'",
                       type_to_string(operand_type));
            checker.error_count++;
            return operand_type;
        }
        return operand_type->inner;
    }

    case OP_AMPERSAND: { /* address-of */
        return make_ref_type(operand_type, false);
    }

    default:
        rune_error(loc, "unknown unary operator");
        checker.error_count++;
        return operand_type;
    }
}

static Type *type_for_binary_op(TokenKind op, Type *lt, Type *rt, SrcLoc loc) {
    switch (op) {
    /* Arithmetic */
    case OP_PLUS:
    case OP_MINUS:
    case OP_STAR:
    case OP_SLASH:
    case OP_PERCENT:
        if (!type_is_numeric(lt) || !type_is_numeric(rt)) {
            rune_error(loc, "arithmetic operator requires numeric operands, found '%s' and '%s'",
                       type_to_string(lt), type_to_string(rt));
            checker.error_count++;
            return lt;
        }
        return type_common_supertype(lt, rt) ? type_common_supertype(lt, rt) : lt;

    /* Bitwise */
    case OP_BIT_AND:
    case OP_BIT_OR:
    case OP_BIT_XOR:
    case OP_SHL:
    case OP_SHR:
        if (!type_is_integer(lt) || !type_is_integer(rt)) {
            rune_error(loc, "bitwise operator requires integer operands, found '%s' and '%s'",
                       type_to_string(lt), type_to_string(rt));
            checker.error_count++;
            return lt;
        }
        return type_common_supertype(lt, rt) ? type_common_supertype(lt, rt) : lt;

    /* Comparison */
    case OP_EQ_EQ:
    case OP_NE:
        /* Can compare any two compatible types */
        if (!type_is_assignable(lt, rt) && !type_is_assignable(rt, lt)) {
            rune_error(loc, "cannot compare '%s' and '%s'",
                       type_to_string(lt), type_to_string(rt));
            checker.error_count++;
        }
        return type_table_get_primitive(TY_BOOL);

    case OP_LT:
    case OP_LE:
    case OP_GT:
    case OP_GE:
        if (!type_is_numeric(lt) || !type_is_numeric(rt)) {
            rune_error(loc, "comparison operator requires numeric operands, found '%s' and '%s'",
                       type_to_string(lt), type_to_string(rt));
            checker.error_count++;
        }
        return type_table_get_primitive(TY_BOOL);

    /* Logical */
    case OP_AND:
    case OP_OR:
        if (lt->kind != TY_BOOL || rt->kind != TY_BOOL) {
            rune_error(loc, "logical operator requires bool operands, found '%s' and '%s'",
                       type_to_string(lt), type_to_string(rt));
            checker.error_count++;
        }
        return type_table_get_primitive(TY_BOOL);

    /* Assignment ops */
    case OP_EQ:
        if (!type_is_assignable(rt, lt)) {
            rune_error(loc, "cannot assign '%s' to '%s'",
                       type_to_string(rt), type_to_string(lt));
            checker.error_count++;
        }
        return lt;

    case OP_PLUS_EQ:
    case OP_MINUS_EQ:
    case OP_STAR_EQ:
    case OP_SLASH_EQ:
        if (!type_is_numeric(lt) || !type_is_numeric(rt)) {
            rune_error(loc, "compound assignment requires numeric operands");
            checker.error_count++;
        }
        return lt;

    default:
        rune_error(loc, "unknown binary operator");
        checker.error_count++;
        return lt;
    }
}

static Type *check_expr(Expr *e) {
    if (!e) return NULL;

    AstKind kind = e->base.kind;
    SrcLoc loc = e->base.loc;

    switch (kind) {
    /*=== Literals ===*/
    case EXPR_INT: {
        /* Default to i32 for integer literals */
        Type *t = type_table_get_primitive(TY_I32);
        e->base.resolved_type = t;
        return t;
    }
    case EXPR_FLOAT: {
        Type *t = type_table_get_primitive(TY_F64);
        e->base.resolved_type = t;
        return t;
    }
    case EXPR_STR: {
        Type *t = type_table_get_primitive(TY_STR);
        e->base.resolved_type = t;
        return t;
    }
    case EXPR_CHAR: {
        Type *t = type_table_get_primitive(TY_CHAR);
        e->base.resolved_type = t;
        return t;
    }
    case EXPR_BOOL: {
        Type *t = type_table_get_primitive(TY_BOOL);
        e->base.resolved_type = t;
        return t;
    }
    case EXPR_NULL: {
        Type *t = alloc_type_internal();
        t->kind = TY_NULL;
        t->name = arena_strdup(checker.arena, "null");
        t->size = 0;
        t->align = 1;
        t->is_copy = true;
        t->needs_drop = false;
        e->base.resolved_type = t;
        return t;
    }

    /*=== Identifier ===*/
    case EXPR_IDENT: {
        const char *name = e->data.ident_expr.name;
        Type *t = typecheck_lookup(name);
        if (!t) {
            /* Also check type table (for struct/enum names used as constructors) */
            t = type_table_lookup(name);
        }
        if (!t) {
            rune_error(loc, "use of undeclared identifier '%s'", name);
            checker.error_count++;
            t = alloc_type_internal();
            t->kind = TY_ERROR;
            e->base.resolved_type = t;
            return t;
        }
        e->base.resolved_type = t;
        return t;
    }

    /*=== Unary expression ===*/
    case EXPR_UNARY: {
        Type *operand_type = check_expr(e->data.unary_expr.operand);
        Type *result = type_for_unary_op(e->data.unary_expr.op, operand_type,
                                         e->data.unary_expr.operand, loc);
        e->base.resolved_type = result;
        return result;
    }

    /*=== Binary expression ===*/
    case EXPR_BINARY: {
        Type *lt = check_expr(e->data.binary_expr.left);
        Type *rt = check_expr(e->data.binary_expr.right);
        Type *result = type_for_binary_op(e->data.binary_expr.op, lt, rt, loc);
        e->base.resolved_type = result;
        return result;
    }

    /*=== Function call ===*/
    case EXPR_CALL: {
        Type *callee_type = check_expr(e->data.call_expr.callee);
        if (callee_type->kind != TY_FN) {
            rune_error(loc, "called expression is not a function, found '%s'",
                       type_to_string(callee_type));
            checker.error_count++;
            Type *err = alloc_type_internal();
            err->kind = TY_ERROR;
            e->base.resolved_type = err;
            return err;
        }

        int arg_count = e->data.call_expr.arg_count;
        int param_count = callee_type->param_count;

        if (arg_count != param_count) {
            rune_error(loc, "function expects %d arguments, but %d were provided",
                       param_count, arg_count);
            checker.error_count++;
        }

        int check_count = arg_count < param_count ? arg_count : param_count;
        for (int i = 0; i < check_count; i++) {
            Type *arg_type = check_expr(e->data.call_expr.args[i]);
            Type *param_type = callee_type->params[i];
            if (!type_is_assignable(arg_type, param_type)) {
                rune_error(e->data.call_expr.args[i]->base.loc,
                           "argument %d: expected '%s', found '%s'",
                           i + 1, type_to_string(param_type), type_to_string(arg_type));
                checker.error_count++;
            }
        }

        /* Check remaining args if too many were provided */
        for (int i = check_count; i < arg_count; i++) {
            check_expr(e->data.call_expr.args[i]);
        }

        Type *ret = callee_type->ret_type;
        if (!ret) ret = type_table_get_primitive(TY_VOID);
        e->base.resolved_type = ret;
        return ret;
    }

    /*=== Dot access (struct field or method) ===*/
    case EXPR_DOT: {
        Type *obj_type = check_expr(e->data.dot_expr.object);
        const char *member = e->data.dot_expr.member;

        /* Auto-deref: if obj is &T, &mut T, or owned T, look through it */
        Type *lookup_type = obj_type;
        if (lookup_type->kind == TY_REF || lookup_type->kind == TY_MUT_REF ||
            lookup_type->kind == TY_OWNED || lookup_type->kind == TY_BOX) {
            lookup_type = lookup_type->inner;
        }

        /* Check struct fields */
        if (lookup_type->kind == TY_STRUCT && lookup_type->fields.names) {
            for (int i = 0; i < lookup_type->fields.count; i++) {
                if (strcmp(lookup_type->fields.names[i], member) == 0) {
                    Type *ft = lookup_type->fields.types[i];
                    e->base.resolved_type = ft;
                    return ft;
                }
            }
        }

        /* Check tuple fields (numeric access) */
        if (lookup_type->kind == TY_TUPLE) {
            /* .0, .1, etc */
            if (member[0] >= '0' && member[0] <= '9' && member[1] == '\0') {
                int idx = member[0] - '0';
                if (idx < lookup_type->param_count) {
                    Type *ft = lookup_type->params[idx];
                    e->base.resolved_type = ft;
                    return ft;
                }
            }
        }

        /* Check methods */
        Type *method_type = type_find_method(lookup_type, member);
        if (method_type) {
            e->base.resolved_type = method_type;
            return method_type;
        }

        rune_error(loc, "type '%s' has no field or method '%s'",
                   type_to_string(lookup_type), member);
        checker.error_count++;
        Type *err = alloc_type_internal();
        err->kind = TY_ERROR;
        e->base.resolved_type = err;
        return err;
    }

    /*=== Index expression ===*/
    case EXPR_INDEX: {
        Type *obj_type = check_expr(e->data.index_expr.object);
        Type *idx_type = check_expr(e->data.index_expr.index);

        /* Array indexing */
        if (obj_type->kind == TY_ARRAY) {
            if (!type_is_integer(idx_type)) {
                rune_error(loc, "array index must be integer, found '%s'",
                           type_to_string(idx_type));
                checker.error_count++;
            }
            Type *elem = obj_type->inner;
            e->base.resolved_type = elem;
            return elem;
        }

        /* Slice indexing */
        if (obj_type->kind == TY_SLICE) {
            if (!type_is_integer(idx_type)) {
                rune_error(loc, "slice index must be integer, found '%s'",
                           type_to_string(idx_type));
                checker.error_count++;
            }
            Type *elem = obj_type->inner;
            e->base.resolved_type = elem;
            return elem;
        }

        /* Map indexing */
        if (obj_type->kind == TY_MAP) {
            if (!type_is_assignable(idx_type, obj_type->key_type)) {
                rune_error(loc, "map key type mismatch: expected '%s', found '%s'",
                           type_to_string(obj_type->key_type), type_to_string(idx_type));
                checker.error_count++;
            }
            Type *val = obj_type->val_type;
            e->base.resolved_type = val;
            return val;
        }

        rune_error(loc, "cannot index into type '%s'", type_to_string(obj_type));
        checker.error_count++;
        Type *err = alloc_type_internal();
        err->kind = TY_ERROR;
        e->base.resolved_type = err;
        return err;
    }

    /*=== Enum variant access (EnumName::Variant) ===*/
    case EXPR_MEMBER: {
        const char *enum_name = e->data.member_expr.enum_name;
        const char *variant   = e->data.member_expr.variant;
        Type *enum_type = type_table_lookup(enum_name);
        if (!enum_type || enum_type->kind != TY_ENUM) {
            rune_error(loc, "'%s' is not an enum type", enum_name);
            checker.error_count++;
            Type *err = alloc_type_internal();
            err->kind = TY_ERROR;
            e->base.resolved_type = err;
            return err;
        }
        /* Verify variant exists */
        if (enum_type->fields.names) {
            bool found = false;
            for (int i = 0; i < enum_type->fields.count; i++) {
                if (strcmp(enum_type->fields.names[i], variant) == 0) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                rune_error(loc, "enum '%s' has no variant '%s'", enum_name, variant);
                checker.error_count++;
            }
        }
        e->base.resolved_type = enum_type;
        return enum_type;
    }

    /*=== If expression (ternary) ===*/
    case EXPR_IF: {
        Type *cond_type = check_expr(e->data.if_expr.cond);
        if (cond_type->kind != TY_BOOL) {
            rune_error(loc, "if condition must be bool, found '%s'",
                       type_to_string(cond_type));
            checker.error_count++;
        }
        Type *then_type = check_expr(e->data.if_expr.then_expr);
        Type *else_type = check_expr(e->data.if_expr.else_expr);

        Type *common = type_common_supertype(then_type, else_type);
        if (!common) {
            rune_error(loc, "if/else branches have incompatible types: '%s' and '%s'",
                       type_to_string(then_type), type_to_string(else_type));
            checker.error_count++;
            common = then_type;
        }
        e->base.resolved_type = common;
        return common;
    }

    /*=== Block expression ===*/
    case EXPR_BLOCK: {
        typecheck_push_scope();
        for (int i = 0; i < e->data.block_expr.count; i++) {
            check_stmt(e->data.block_expr.stmts[i]);
        }
        Type *block_type = type_table_get_primitive(TY_VOID);
        if (e->data.block_expr.final_expr) {
            block_type = check_expr(e->data.block_expr.final_expr);
        }
        typecheck_pop_scope();
        e->base.resolved_type = block_type;
        return block_type;
    }

    /*=== Lambda expression ===*/
    case EXPR_LAMBDA: {
        /* Lambda: |params| -> RetType { body } */
        /* Build function type from lambda params */
        int pc = e->data.lambda_expr.param_count;
        Type **param_types = arena_alloc(checker.arena, sizeof(Type*) * pc);
        for (int i = 0; i < pc; i++) {
            param_types[i] = e->data.lambda_expr.params[i].type;
        }
        Type *ret_type = e->data.lambda_expr.ret_type;
        if (!ret_type) ret_type = type_table_get_primitive(TY_VOID);

        Type *fn_type = make_fn_type(param_types, pc, ret_type);

        /* Check the body in a new scope */
        typecheck_push_scope();
        for (int i = 0; i < pc; i++) {
            typecheck_define(e->data.lambda_expr.params[i].name,
                             e->data.lambda_expr.params[i].type,
                             false,
                             e->data.lambda_expr.params[i].type->loc);
        }

        /* Save and restore return type context */
        Type *saved_ret = checker.current_fn_ret;
        Type *saved_fn  = checker.current_fn_type;
        checker.current_fn_ret = ret_type;
        checker.current_fn_type = fn_type;

        Type *body_type = check_expr(e->data.lambda_expr.body);
        if (!type_is_assignable(body_type, ret_type)) {
            rune_error(e->data.lambda_expr.body->base.loc,
                       "lambda body type '%s' does not match return type '%s'",
                       type_to_string(body_type), type_to_string(ret_type));
            checker.error_count++;
        }

        checker.current_fn_ret = saved_ret;
        checker.current_fn_type = saved_fn;
        typecheck_pop_scope();

        e->base.resolved_type = fn_type;
        return fn_type;
    }

    /*=== New expression (heap allocation) ===*/
    case EXPR_NEW: {
        Type *alloc_type = e->data.new_expr.alloc_type;
        /* Check constructor args against the type if it has one */
        if (e->data.new_expr.arg_count > 0) {
            /* Assume the type has a constructor matching the arg types */
            for (int i = 0; i < e->data.new_expr.arg_count; i++) {
                check_expr(e->data.new_expr.args[i]);
            }
        }
        Type *owned = make_owned_type(alloc_type);
        e->base.resolved_type = owned;
        return owned;
    }

    /*=== Cast expression ===*/
    case EXPR_CAST: {
        Type *src = check_expr(e->data.cast_expr.expr);
        Type *target = e->data.cast_expr.target_type;

        /* Allow numeric casts, ptr casts */
        if (type_is_numeric(src) && type_is_numeric(target)) {
            /* OK */
        } else if ((src->kind == TY_PTR || src->kind == TY_REF) &&
                   (target->kind == TY_PTR || target->kind == TY_REF)) {
            /* OK */
        } else if (src->kind == TY_USIZE && target->kind == TY_PTR) {
            /* OK */
        } else if (target->kind == TY_USIZE && src->kind == TY_PTR) {
            /* OK */
        } else if (type_is_integer(src) && target->kind == TY_PTR) {
            /* int to ptr OK */
        } else if (type_is_integer(src) && type_is_integer(target)) {
            /* OK */
        } else if (type_eq(src, target)) {
            /* OK */
        } else {
            rune_error(loc, "cannot cast '%s' to '%s'",
                       type_to_string(src), type_to_string(target));
            checker.error_count++;
        }
        e->base.resolved_type = target;
        return target;
    }

    /*=== Array literal ===*/
    case EXPR_ARRAY_LIT: {
        int count = e->data.array_lit.count;
        if (count == 0) {
            rune_error(loc, "empty array literal requires type annotation");
            checker.error_count++;
            Type *err = alloc_type_internal();
            err->kind = TY_ERROR;
            e->base.resolved_type = err;
            return err;
        }

        Type *elem_type = check_expr(e->data.array_lit.elements[0]);
        for (int i = 1; i < count; i++) {
            Type *et = check_expr(e->data.array_lit.elements[i]);
            if (!type_is_assignable(et, elem_type)) {
                rune_error(e->data.array_lit.elements[i]->base.loc,
                           "array element %d: expected '%s', found '%s'",
                           i, type_to_string(elem_type), type_to_string(et));
                checker.error_count++;
            }
        }
        Type *arr = make_array_type(elem_type, count);
        e->base.resolved_type = arr;
        return arr;
    }

    /*=== Map literal ===*/
    case EXPR_MAP_LIT: {
        int count = e->data.map_lit.count;
        if (count == 0) {
            rune_error(loc, "empty map literal requires type annotation");
            checker.error_count++;
            Type *err = alloc_type_internal();
            err->kind = TY_ERROR;
            e->base.resolved_type = err;
            return err;
        }

        Type *key_type = check_expr(e->data.map_lit.keys[0]);
        Type *val_type = check_expr(e->data.map_lit.vals[0]);

        for (int i = 1; i < count; i++) {
            Type *kt = check_expr(e->data.map_lit.keys[i]);
            Type *vt = check_expr(e->data.map_lit.vals[i]);
            if (!type_is_assignable(kt, key_type)) {
                rune_error(e->data.map_lit.keys[i]->base.loc,
                           "map key %d type mismatch", i);
                checker.error_count++;
            }
            if (!type_is_assignable(vt, val_type)) {
                rune_error(e->data.map_lit.vals[i]->base.loc,
                           "map value %d type mismatch", i);
                checker.error_count++;
            }
        }
        Type *map_type = make_map_type(key_type, val_type);
        e->base.resolved_type = map_type;
        return map_type;
    }

    /*=== Struct literal ===*/
    case EXPR_STRUCT_LIT: {
        const char *struct_name = e->data.struct_lit.struct_name;
        Type *struct_type = type_table_lookup(struct_name);
        if (!struct_type || struct_type->kind != TY_STRUCT) {
            rune_error(loc, "'%s' is not a struct type", struct_name);
            checker.error_count++;
            Type *err = alloc_type_internal();
            err->kind = TY_ERROR;
            e->base.resolved_type = err;
            return err;
        }

        int fc = e->data.struct_lit.field_count;
        for (int i = 0; i < fc; i++) {
            const char *fname = e->data.struct_lit.field_names[i];
            Expr *fval = e->data.struct_lit.field_vals[i];
            Type *val_type = check_expr(fval);

            /* Find the field in the struct */
            bool found = false;
            for (int j = 0; j < struct_type->fields.count; j++) {
                if (strcmp(struct_type->fields.names[j], fname) == 0) {
                    Type *expected = struct_type->fields.types[j];
                    if (!type_is_assignable(val_type, expected)) {
                        rune_error(fval->base.loc,
                                   "field '%s': expected '%s', found '%s'",
                                   fname, type_to_string(expected), type_to_string(val_type));
                        checker.error_count++;
                    }
                    found = true;
                    break;
                }
            }
            if (!found) {
                rune_error(loc, "struct '%s' has no field '%s'", struct_name, fname);
                checker.error_count++;
            }
        }

        e->base.resolved_type = struct_type;
        return struct_type;
    }

    /*=== Enum variant construction ===*/
    case EXPR_ENUM_VARIANT: {
        const char *enum_name = e->data.enum_variant.enum_name;
        const char *variant   = e->data.enum_variant.variant;
        int arg_count = e->data.enum_variant.arg_count;

        Type *enum_type = type_table_lookup(enum_name);
        if (!enum_type || enum_type->kind != TY_ENUM) {
            rune_error(loc, "'%s' is not an enum type", enum_name);
            checker.error_count++;
            Type *err = alloc_type_internal();
            err->kind = TY_ERROR;
            e->base.resolved_type = err;
            return err;
        }

        /* Check variant exists and args match */
        bool variant_found = false;
        if (enum_type->fields.names) {
            for (int i = 0; i < enum_type->fields.count; i++) {
                if (strcmp(enum_type->fields.names[i], variant) == 0) {
                    variant_found = true;
                    /* Check arg types — we don't have per-variant type arrays stored,
                       but we check count matches from what we have */
                    break;
                }
            }
        }
        if (!variant_found) {
            rune_error(loc, "enum '%s' has no variant '%s'", enum_name, variant);
            checker.error_count++;
        }

        /* Check arg expressions */
        for (int i = 0; i < arg_count; i++) {
            check_expr(e->data.enum_variant.args[i]);
        }

        e->base.resolved_type = enum_type;
        return enum_type;
    }

    /*=== Range expression ===*/
    case EXPR_RANGE: {
        Type *start_type = check_expr(e->data.range_expr.start);
        if (e->data.range_expr.end) {
            Type *end_type = check_expr(e->data.range_expr.end);
            if (!type_is_assignable(start_type, end_type) &&
                !type_is_assignable(end_type, start_type)) {
                rune_error(loc, "range bounds have incompatible types: '%s' and '%s'",
                           type_to_string(start_type), type_to_string(end_type));
                checker.error_count++;
            }
        }

        /* Range type is the iterator over the start type */
        /* For now, return a range iterator type */
        Type *range_type = type_table_lookup("Range");
        if (!range_type) {
            /* Create a synthetic range type */
            range_type = alloc_type_internal();
            range_type->kind = TY_STRUCT;
            range_type->name = arena_strdup(checker.arena, "Range");
            range_type->size = 24;
            range_type->align = 8;
            range_type->is_copy = true;
            range_type->needs_drop = false;
            type_table_insert(range_type);
        }
        e->base.resolved_type = range_type;
        return range_type;
    }

    /*=== ? operator (try) ===*/
    case EXPR_QUESTION: {
        Type *inner_type = check_expr(e->data.question_expr.inner);

        /* Check inner is Result<T,E> or Option<T> */
        if (!type_is_result(inner_type) && !type_is_option(inner_type)) {
            rune_error(loc, "'?' operator requires Result<T,E> or Option<T>, found '%s'",
                       type_to_string(inner_type));
            checker.error_count++;
            Type *err = alloc_type_internal();
            err->kind = TY_ERROR;
            e->base.resolved_type = err;
            return err;
        }

        /* Extract the inner T type */
        Type *inner_t = type_is_result(inner_type)
                        ? type_unwrap_result_ok(inner_type)
                        : type_unwrap_option(inner_type);

        /* Check that current function return type matches */
        Type *fn_ret = checker.current_fn_ret;
        if (!fn_ret) {
            rune_error(loc, "'?' operator can only be used inside a function");
            checker.error_count++;
            e->base.resolved_type = inner_t;
            return inner_t;
        }

        /* If returning Result<U,E> or Option<U>, unwrap must match */
        if (type_is_result(inner_type) && type_is_result(fn_ret)) {
            Type *fn_inner = type_unwrap_result_ok(fn_ret);
            if (!type_is_assignable(inner_t, fn_inner)) {
                rune_error(loc, "'?' operator: cannot convert '%s' to '%s'",
                           type_to_string(inner_t), type_to_string(fn_inner));
                checker.error_count++;
            }
        } else if (type_is_option(inner_type) && type_is_option(fn_ret)) {
            Type *fn_inner = type_unwrap_option(fn_ret);
            if (!type_is_assignable(inner_t, fn_inner)) {
                rune_error(loc, "'?' operator: cannot convert '%s' to '%s'",
                           type_to_string(inner_t), type_to_string(fn_inner));
                checker.error_count++;
            }
        } else if (type_is_result(inner_type)) {
            rune_error(loc, "'?' on Result<T,E> requires function returning Result<U,E>, found '%s'",
                       type_to_string(fn_ret));
            checker.error_count++;
        } else {
            rune_error(loc, "'?' on Option<T> requires function returning Option<U>, found '%s'",
                       type_to_string(fn_ret));
            checker.error_count++;
        }

        e->base.resolved_type = inner_t;
        return inner_t;
    }

    /*=== as expression ===*/
    case EXPR_AS: {
        Type *src = check_expr(e->data.as_expr.expr);
        Type *target = e->data.as_expr.target_type;

        /* Same rules as cast, but safer */
        if (type_is_numeric(src) && type_is_numeric(target)) {
            /* OK: numeric conversion */
        } else if (type_is_integer(src) && target->kind == TY_PTR) {
            /* OK: int to ptr */
        } else if (type_is_integer(src) && target->kind == TY_USIZE) {
            /* OK: int to usize */
        } else if (src->kind == TY_PTR && target->kind == TY_USIZE) {
            /* OK: ptr to usize */
        } else if (src->kind == TY_PTR && target->kind == TY_PTR) {
            /* OK: ptr to ptr */
        } else {
            rune_error(loc, "cannot use 'as' to convert '%s' to '%s'",
                       type_to_string(src), type_to_string(target));
            checker.error_count++;
        }
        e->base.resolved_type = target;
        return target;
    }

    /*=== is expression ===*/
    case EXPR_IS: {
        /* check_expr(e->data.is_expr.expr); -- just check it for side effects */
        check_expr(e->data.is_expr.expr);
        /* is always returns bool */
        Type *t = type_table_get_primitive(TY_BOOL);
        e->base.resolved_type = t;
        return t;
    }

    /*=== Match expression ===*/
    case EXPR_MATCH: {
        /* Match expressions are desugared to if/else chains or block+pattern
           matching by the parser. For now, return void as a safe default. */
        Type *fallback = type_table_get_primitive(TY_VOID);
        e->base.resolved_type = fallback;
        return fallback;
    }

    /*=== Macro invocation expression ===*/
    case EXPR_MACRO_INVOKE: {
        /* Macro invocations should have been expanded before type checking.
           If one remains, it means the macro expansion phase failed or didn't run. */
        rune_error(loc, "macro '%s' was not expanded — expansion phase may have failed",
                   e->data.macro_invoke_expr.name);
        checker.error_count++;
        Type *err = alloc_type_internal();
        err->kind = TY_ERROR;
        e->base.resolved_type = err;
        return err;
    }

    default: {
        rune_error(loc, "unhandled expression kind in type checker");
        checker.error_count++;
        Type *err = alloc_type_internal();
        err->kind = TY_ERROR;
        e->base.resolved_type = err;
        return err;
    }
    }
}

/*=== Statement type checking ===*/

static void check_stmt(Stmt *s) {
    if (!s) return;

    AstKind kind = s->base.kind;
    SrcLoc loc = s->base.loc;

    switch (kind) {
    /*=== Let statement ===*/
    case STMT_LET: {
        Type *annotated = s->data.let_stmt.annotated_type;
        Expr *init = s->data.let_stmt.init;
        bool is_mut = s->data.let_stmt.is_mut;
        const char *name = s->data.let_stmt.name;

        if (init) {
            Type *init_type = check_expr(init);
            if (annotated) {
                if (!type_is_assignable(init_type, annotated)) {
                    rune_error(loc, "cannot assign '%s' to '%s'",
                               type_to_string(init_type), type_to_string(annotated));
                    checker.error_count++;
                }
                typecheck_define(name, annotated, is_mut, loc);
            } else {
                typecheck_define(name, init_type, is_mut, loc);
            }
        } else {
            if (!annotated) {
                rune_error(loc, "let binding '%s' requires type annotation or initializer", name);
                checker.error_count++;
                annotated = alloc_type_internal();
                annotated->kind = TY_ERROR;
            }
            typecheck_define(name, annotated, is_mut, loc);
        }
        break;
    }

    /*=== Expression statement ===*/
    case STMT_EXPR:
        check_expr(s->data.expr_stmt.expr);
        break;

    /*=== Return statement ===*/
    case STMT_RETURN: {
        Type *ret_type = checker.current_fn_ret;
        if (!ret_type) {
            rune_error(loc, "return statement outside of function");
            checker.error_count++;
            if (s->data.return_stmt.value)
                check_expr(s->data.return_stmt.value);
            break;
        }

        if (s->data.return_stmt.value) {
            Type *val_type = check_expr(s->data.return_stmt.value);
            if (!type_is_assignable(val_type, ret_type)) {
                rune_error(loc, "return type mismatch: expected '%s', found '%s'",
                           type_to_string(ret_type), type_to_string(val_type));
                checker.error_count++;
            }
        } else if (ret_type->kind != TY_VOID) {
            rune_error(loc, "function expects a return value of type '%s'",
                       type_to_string(ret_type));
            checker.error_count++;
        }
        break;
    }

    /*=== If statement ===*/
    case STMT_IF: {
        Type *cond_type = check_expr(s->data.if_stmt.cond);
        if (cond_type->kind != TY_BOOL) {
            rune_error(loc, "if condition must be bool, found '%s'",
                       type_to_string(cond_type));
            checker.error_count++;
        }

        typecheck_push_scope();
        check_stmt(s->data.if_stmt.then_block);
        typecheck_pop_scope();

        if (s->data.if_stmt.else_block) {
            typecheck_push_scope();
            check_stmt(s->data.if_stmt.else_block);
            typecheck_pop_scope();
        }
        break;
    }

    /*=== While statement ===*/
    case STMT_WHILE: {
        Type *cond_type = check_expr(s->data.while_stmt.cond);
        if (cond_type->kind != TY_BOOL) {
            rune_error(loc, "while condition must be bool, found '%s'",
                       type_to_string(cond_type));
            checker.error_count++;
        }

        bool saved_loop = checker.in_loop;
        checker.in_loop = true;
        typecheck_push_scope();
        check_stmt(s->data.while_stmt.body);
        typecheck_pop_scope();
        checker.in_loop = saved_loop;
        break;
    }

    /*=== For statement ===*/
    case STMT_FOR: {
        Expr *iter = s->data.for_stmt.iter;
        Type *iter_type = check_expr(iter);

        /* Check that iter implements Iterator trait */
        if (!type_implements_trait(iter_type, "Iterator")) {
            rune_error(loc, "type '%s' does not implement Iterator trait",
                       type_to_string(iter_type));
            checker.error_count++;
        }

        const char *var_name = s->data.for_stmt.var;

        bool saved_loop = checker.in_loop;
        checker.in_loop = true;
        typecheck_push_scope();

        /* Bind the loop variable. Try to find the Item type */
        Type *item_type = NULL;
        if (iter_type->inner) {
            item_type = iter_type->inner;
        } else if (iter_type->kind == TY_SLICE || iter_type->kind == TY_ARRAY) {
            item_type = iter_type->inner;
        }
        if (!item_type) {
            item_type = type_table_get_primitive(TY_I32); /* default fallback */
        }
        typecheck_define(var_name, item_type, false, loc);

        check_stmt(s->data.for_stmt.body);
        typecheck_pop_scope();
        checker.in_loop = saved_loop;
        break;
    }

    /*=== Match statement ===*/
    case STMT_MATCH: {
        Type *target_type = check_expr(s->data.match_stmt.target);

        for (int i = 0; i < s->data.match_stmt.arm_count; i++) {
            MatchArm *arm = &s->data.match_stmt.arms[i];

            typecheck_push_scope();

            /* Check pattern against target type */
            char **bound_names = NULL;
            Type **bound_types = NULL;
            int bound_count = 0;

            check_pattern(arm->pat, target_type,
                          &bound_names, &bound_types, &bound_count);

            /* Define bound variables in scope */
            for (int j = 0; j < bound_count; j++) {
                typecheck_define(bound_names[j], bound_types[j], false,
                                 arm->pat->base.loc);
            }

            /* Check guard if present */
            if (arm->guard) {
                Type *guard_type = check_expr(arm->guard);
                if (guard_type->kind != TY_BOOL) {
                    rune_error(arm->guard->base.loc,
                               "match guard must be bool, found '%s'",
                               type_to_string(guard_type));
                    checker.error_count++;
                }
            }

            /* Check body */
            check_stmt(arm->body);

            typecheck_pop_scope();
        }
        break;
    }

    /*=== Block statement ===*/
    case STMT_BLOCK: {
        typecheck_push_scope();
        for (int i = 0; i < s->data.block_stmt.count; i++) {
            check_stmt(s->data.block_stmt.stmts[i]);
        }
        typecheck_pop_scope();
        break;
    }

    /*=== Zone statement ===*/
    case STMT_ZONE:
    case STMT_RESOURCE_ZONE:
    case STMT_TRIVIAL_ZONE: {
        if (s->data.zone_stmt.name) {
            typecheck_push_scope();
            typecheck_define(s->data.zone_stmt.name,
                             type_table_get_primitive(TY_VOID),
                             false, loc);
        }
        check_stmt(s->data.zone_stmt.body);
        if (s->data.zone_stmt.name) {
            typecheck_pop_scope();
        }
        break;
    }

    /*=== Spawn statement ===*/
    case STMT_SPAWN: {
        Type *call_type = check_expr(s->data.spawn_stmt.call);
        /* spawn takes a call expression (fn call or lambda) */
        if (call_type && call_type->kind == TY_VOID) {
            /* OK — spawned function returns void */
        }
        /* We'd also check for Send trait on captured variables, etc. */
        break;
    }

    /*=== Select statement ===*/
    case STMT_SELECT: {
        for (int i = 0; i < s->data.select_stmt.count; i++) {
            if (s->data.select_stmt.arms[i].channel_expr) {
                check_expr(s->data.select_stmt.arms[i].channel_expr);
            }
            typecheck_push_scope();
            if (s->data.select_stmt.arms[i].bind_name) {
                /* Bind the received value — type depends on channel element type */
                typecheck_define(s->data.select_stmt.arms[i].bind_name,
                                 type_table_get_primitive(TY_VOID),
                                 false, loc);
            }
            check_stmt(s->data.select_stmt.arms[i].body);
            typecheck_pop_scope();
        }
        break;
    }

    /*=== Import statement ===*/
    case STMT_IMPORT:
        /* Nothing to type check at this level */
        break;

    /*=== Struct definition ===*/
    case STMT_STRUCT: {
        const char *name = s->data.struct_stmt.name;

        /* Build field name and type arrays */
        int fc = s->data.struct_stmt.field_count;
        char **field_names = arena_alloc(checker.arena, sizeof(char*) * fc);
        Type **field_types = arena_alloc(checker.arena, sizeof(Type*) * fc);
        for (int i = 0; i < fc; i++) {
            field_names[i] = arena_strdup(checker.arena,
                                          s->data.struct_stmt.fields[i].name);
            field_types[i] = s->data.struct_stmt.fields[i].type;
        }

        /* Build generic param array */
        int gc = s->data.struct_stmt.generic_count;
        char **generic_params = NULL;
        if (gc > 0) {
            generic_params = arena_alloc(checker.arena, sizeof(char*) * gc);
            for (int i = 0; i < gc; i++) {
                generic_params[i] = arena_strdup(checker.arena,
                                                 s->data.struct_stmt.generic_params[i]);
            }
        }

        Type *st = make_struct_type(name, field_names, field_types, fc,
                                    generic_params, gc);

        /* Check for derive attributes */
        for (int i = 0; i < s->data.struct_stmt.derive_count; i++) {
            const char *trait_name = s->data.struct_stmt.derive_traits[i];
            /* Auto-derive: mark as implementing the trait */
            type_register_impl(st, trait_name);
        }

        /* Register the type name in the current scope */
        typecheck_define(name, st, false, loc);
        break;
    }

    /*=== Enum definition ===*/
    case STMT_ENUM: {
        const char *name = s->data.enum_stmt.name;

        int vc = s->data.enum_stmt.variant_count;
        char **variant_names = arena_alloc(checker.arena, sizeof(char*) * vc);
        Type ***variant_types = arena_alloc(checker.arena, sizeof(Type**) * vc);
        int *variant_type_counts = arena_alloc(checker.arena, sizeof(int) * vc);

        for (int i = 0; i < vc; i++) {
            variant_names[i] = arena_strdup(checker.arena,
                                            s->data.enum_stmt.variants[i].name);
            variant_type_counts[i] = s->data.enum_stmt.variants[i].type_count;
            variant_types[i] = s->data.enum_stmt.variants[i].types;
        }

        int gc = s->data.enum_stmt.generic_count;
        char **generic_params = NULL;
        if (gc > 0) {
            generic_params = arena_alloc(checker.arena, sizeof(char*) * gc);
            for (int i = 0; i < gc; i++) {
                generic_params[i] = arena_strdup(checker.arena,
                                                 s->data.enum_stmt.generic_params[i]);
            }
        }

        Type *et = make_enum_type(name, variant_names, variant_types,
                                  variant_type_counts, vc,
                                  generic_params, gc);
        typecheck_define(name, et, false, loc);
        break;
    }

    /*=== Trait definition ===*/
    case STMT_TRAIT: {
        const char *name = s->data.trait_stmt.name;

        int mc = s->data.trait_stmt.method_count;
        char **method_names = arena_alloc(checker.arena, sizeof(char*) * mc);
        Type **method_types = arena_alloc(checker.arena, sizeof(Type*) * mc);

        for (int i = 0; i < mc; i++) {
            method_names[i] = arena_strdup(checker.arena,
                                           s->data.trait_stmt.methods[i].name);
            /* Build function type for each method */
            int pc = s->data.trait_stmt.methods[i].param_count;
            Type **params = arena_alloc(checker.arena, sizeof(Type*) * pc);
            for (int j = 0; j < pc; j++) {
                params[j] = s->data.trait_stmt.methods[i].params[j].type;
            }
            method_types[i] = make_fn_type(params, pc,
                                           s->data.trait_stmt.methods[i].ret_type);
        }

        make_trait_type(name, method_names, method_types, mc);
        break;
    }

    /*=== Impl block ===*/
    case STMT_IMPL: {
        Type *target_type = s->data.impl_stmt.target_type;
        const char *trait_name = s->data.impl_stmt.trait_name;

        /* Register the trait implementation */
        if (trait_name) {
            type_register_impl(target_type, trait_name);
        }

        /* Check each method/function in the impl */
        for (int i = 0; i < s->data.impl_stmt.item_count; i++) {
            Stmt *item = s->data.impl_stmt.items[i].fn_def;
            check_stmt(item);
        }
        break;
    }

    /*=== Function definition ===*/
    case STMT_FN: {
        const char *fn_name = s->data.fn_stmt.name;
        int pc = s->data.fn_stmt.param_count;
        Type *ret_type = s->data.fn_stmt.ret_type;
        if (!ret_type) ret_type = type_table_get_primitive(TY_VOID);

        Type *fn_type = typecheck_lookup(fn_name);
        if (!fn_type) {
            /* Build function type for registration (if not registered in pass 1) */
            Type **param_types = arena_alloc(checker.arena, sizeof(Type*) * pc);
            for (int i = 0; i < pc; i++) {
                param_types[i] = s->data.fn_stmt.params[i].type;
            }
            fn_type = make_fn_type(param_types, pc, ret_type);
            typecheck_define(fn_name, fn_type, false, loc);
        }

        /* Check function body */
        if (s->data.fn_stmt.body) {
            Type *saved_ret = checker.current_fn_ret;
            Type *saved_fn  = checker.current_fn_type;
            checker.current_fn_ret = ret_type;
            checker.current_fn_type = fn_type;

            typecheck_push_scope();
            for (int i = 0; i < pc; i++) {
                typecheck_define(s->data.fn_stmt.params[i].name,
                                 s->data.fn_stmt.params[i].type,
                                 false,
                                 s->data.fn_stmt.params[i].type->loc);
            }

            /* Check generic params as types */
            for (int i = 0; i < s->data.fn_stmt.generic_count; i++) {
                Type *gt = make_generic_type(s->data.fn_stmt.generic_params[i]);
                typecheck_define(s->data.fn_stmt.generic_params[i], gt, false, loc);
            }

            check_stmt(s->data.fn_stmt.body);

            typecheck_pop_scope();
            checker.current_fn_ret = saved_ret;
            checker.current_fn_type = saved_fn;
        }
        break;
    }

    /*=== Extern block ===*/
    case STMT_EXTERN_BLOCK: {
        /* Register extern function signatures */
        for (int i = 0; i < s->data.extern_block.count; i++) {
            check_stmt(s->data.extern_block.decls[i]);
        }
        break;
    }

    /*=== Macro definition ===*/
    case STMT_MACRO: {
        /* Macros are expanded during macro expansion phase */
        /* For type checking, we just skip them */
        break;
    }

    /*=== Derive statement ===*/
    case STMT_DERIVE: {
        /* Derive is processed during macro expansion */
        break;
    }

    /*=== Try-Catch statement ===*/
    case STMT_TRY: {
        typecheck_push_scope();
        check_stmt(s->data.try_stmt.body);
        typecheck_pop_scope();

        for (int i = 0; i < s->data.try_stmt.catch_count; i++) {
            typecheck_push_scope();
            if (s->data.try_stmt.catches[i].bind_name) {
                Type *error_type = s->data.try_stmt.catches[i].error_type;
                if (!error_type) error_type = type_table_get_primitive(TY_STR);
                typecheck_define(s->data.try_stmt.catches[i].bind_name,
                                 error_type, false, loc);
            }
            check_stmt(s->data.try_stmt.catches[i].body);
            typecheck_pop_scope();
        }
        break;
    }

    default:
        break;
    }
}

/*=== Pattern type checking ===*/

static Type *check_pattern(Pattern *pat, Type *target_type,
                           char ***bound_names, Type ***bound_types,
                           int *bound_count) {
    if (!pat) return NULL;

    AstKind kind = pat->base.kind;

    switch (kind) {
    case PAT_WILD:
        /* Matches anything, no bindings */
        return target_type;

    case PAT_IDENT: {
        /* Binds the whole value to a name */
        const char *name = pat->data.ident.name;
        if (name && strcmp(name, "_") != 0) {
            *bound_names = arena_alloc(checker.arena, sizeof(char*));
            *bound_types = arena_alloc(checker.arena, sizeof(Type*));
            (*bound_names)[0] = arena_strdup(checker.arena, name);
            (*bound_types)[0] = target_type;
            *bound_count = 1;
        }
        return target_type;
    }

    case PAT_INT: {
        if (!type_is_integer(target_type)) {
            rune_error(pat->base.loc,
                       "integer pattern does not match type '%s'",
                       type_to_string(target_type));
            checker.error_count++;
        }
        return target_type;
    }

    case PAT_FLOAT: {
        if (!type_is_numeric(target_type)) {
            rune_error(pat->base.loc,
                       "float pattern does not match type '%s'",
                       type_to_string(target_type));
            checker.error_count++;
        }
        return target_type;
    }

    case PAT_STR: {
        if (target_type->kind != TY_STR) {
            rune_error(pat->base.loc,
                       "string pattern does not match type '%s'",
                       type_to_string(target_type));
            checker.error_count++;
        }
        return target_type;
    }

    case PAT_BOOL: {
        if (target_type->kind != TY_BOOL) {
            rune_error(pat->base.loc,
                       "bool pattern does not match type '%s'",
                       type_to_string(target_type));
            checker.error_count++;
        }
        return target_type;
    }

    case PAT_ENUM: {
        const char *enum_name = pat->data.enum_pat.enum_name;
        Type *enum_type = type_table_lookup(enum_name);
        if (!enum_type || (enum_type->kind != TY_ENUM && enum_type != target_type)) {
            if (target_type->kind != TY_ENUM) {
                rune_error(pat->base.loc,
                           "enum pattern on non-enum type '%s'",
                           type_to_string(target_type));
                checker.error_count++;
            }
        }

        /* Bind variables from enum variant */
        for (int i = 0; i < pat->data.enum_pat.bind_count; i++) {
            /* Approximate: bind with unknown type for now */
            *bound_names = arena_alloc(checker.arena, sizeof(char*) * (i + 1));
            *bound_types = arena_alloc(checker.arena, sizeof(Type*) * (i + 1));
            (*bound_names)[i] = arena_strdup(checker.arena,
                                              pat->data.enum_pat.bindings[i]);
            (*bound_types)[i] = type_table_get_primitive(TY_UNKNOWN);
            *bound_count = i + 1;
        }
        return target_type;
    }

    case PAT_STRUCT: {
        if (target_type->kind != TY_STRUCT) {
            rune_error(pat->base.loc,
                       "struct pattern on non-struct type '%s'",
                       type_to_string(target_type));
            checker.error_count++;
            return target_type;
        }

        for (int i = 0; i < pat->data.struct_pat.count; i++) {
            const char *field = pat->data.struct_pat.fields[i].field;
            /* Find field type in struct */
            Type *field_type = NULL;
            for (int j = 0; j < target_type->fields.count; j++) {
                if (strcmp(target_type->fields.names[j], field) == 0) {
                    field_type = target_type->fields.types[j];
                    break;
                }
            }
            if (!field_type) {
                rune_error(pat->base.loc,
                           "struct '%s' has no field '%s'",
                           type_to_string(target_type), field);
                checker.error_count++;
                continue;
            }

            char **sub_names = NULL;
            Type **sub_types = NULL;
            int sub_count = 0;
            check_pattern(pat->data.struct_pat.fields[i].pat, field_type,
                          &sub_names, &sub_types, &sub_count);

            /* Merge bindings */
            if (sub_count > 0) {
                int old = *bound_count;
                *bound_names = arena_alloc(checker.arena,
                                           sizeof(char*) * (old + sub_count));
                *bound_types = arena_alloc(checker.arena,
                                           sizeof(Type*) * (old + sub_count));
                for (int j = 0; j < old; j++) {
                    (*bound_names)[j] = (*bound_names)[j];
                    (*bound_types)[j] = (*bound_types)[j];
                }
                for (int j = 0; j < sub_count; j++) {
                    (*bound_names)[old + j] = sub_names[j];
                    (*bound_types)[old + j] = sub_types[j];
                }
                *bound_count = old + sub_count;
            }
        }
        return target_type;
    }

    case PAT_OR: {
        Type *left_type = check_pattern(pat->data.or_pat.left, target_type,
                                        bound_names, bound_types, bound_count);
        Type *right_type = check_pattern(pat->data.or_pat.right, target_type,
                                         bound_names, bound_types, bound_count);
        if (!type_eq(left_type, right_type)) {
            rune_error(pat->base.loc,
                       "or-pattern branches have incompatible types");
            checker.error_count++;
        }
        return left_type;
    }

    case PAT_RANGE: {
        Type *start_t = check_pattern(pat->data.range_pat.start, target_type,
                                      bound_names, bound_types, bound_count);
        Type *end_t   = check_pattern(pat->data.range_pat.end, target_type,
                                      bound_names, bound_types, bound_count);
        /* Range patterns only valid for comparable types */
        if (!type_is_assignable(start_t, target_type) ||
            !type_is_assignable(end_t, target_type)) {
            rune_error(pat->base.loc,
                       "range pattern bounds do not match target type '%s'",
                       type_to_string(target_type));
            checker.error_count++;
        }
        return target_type;
    }

    default:
        return target_type;
    }
}

/*=== Internal helper: alloc a bare Type ===*/

static Type *alloc_type_internal(void) {
    Type *t = arena_alloc(checker.arena, sizeof(Type));
    memset(t, 0, sizeof(Type));
    t->loc = LOC_NONE;
    return t;
}

/*=== Two-pass module type checking ===*/

int typecheck_module(Module *mod) {
    if (!mod) return 1;

    checker.current_module = mod;
    checker.current_scope  = NULL;
    checker.current_fn_ret = NULL;
    checker.current_fn_type = NULL;
    checker.error_count    = 0;
    checker.in_loop        = false;
    checker.in_unsafe      = false;

    typecheck_push_scope(); /* module scope */

    /*=== Pass 1: Register all top-level declarations ===*/
    for (int i = 0; i < mod->item_count; i++) {
        Stmt *item = mod->items[i];
        if (!item) continue;

        AstKind kind = item->base.kind;
        SrcLoc loc = item->base.loc;

        switch (kind) {
        case STMT_STRUCT: {
            const char *name = item->data.struct_stmt.name;
            /* Check for duplicate */
            if (typecheck_lookup(name)) {
                rune_error(loc, "duplicate definition of '%s'", name);
                checker.error_count++;
                break;
            }
            int fc = item->data.struct_stmt.field_count;
            char **fn = arena_alloc(checker.arena, sizeof(char*) * fc);
            Type **ft = arena_alloc(checker.arena, sizeof(Type*) * fc);
            for (int j = 0; j < fc; j++) {
                fn[j] = arena_strdup(checker.arena,
                                     item->data.struct_stmt.fields[j].name);
                ft[j] = item->data.struct_stmt.fields[j].type;
            }
            int gc = item->data.struct_stmt.generic_count;
            char **gp = NULL;
            if (gc > 0) {
                gp = arena_alloc(checker.arena, sizeof(char*) * gc);
                for (int j = 0; j < gc; j++)
                    gp[j] = arena_strdup(checker.arena,
                                         item->data.struct_stmt.generic_params[j]);
            }
            Type *st = make_struct_type(name, fn, ft, fc, gp, gc);
            typecheck_define(name, st, false, loc);
            break;
        }
        case STMT_ENUM: {
            const char *name = item->data.enum_stmt.name;
            if (typecheck_lookup(name)) {
                rune_error(loc, "duplicate definition of '%s'", name);
                checker.error_count++;
                break;
            }
            int vc = item->data.enum_stmt.variant_count;
            char **vn = arena_alloc(checker.arena, sizeof(char*) * vc);
            Type ***vt = arena_alloc(checker.arena, sizeof(Type**) * vc);
            int *vtc = arena_alloc(checker.arena, sizeof(int) * vc);
            for (int j = 0; j < vc; j++) {
                vn[j] = arena_strdup(checker.arena,
                                     item->data.enum_stmt.variants[j].name);
                vtc[j] = item->data.enum_stmt.variants[j].type_count;
                vt[j] = item->data.enum_stmt.variants[j].types;
            }
            int gc = item->data.enum_stmt.generic_count;
            char **gp = NULL;
            if (gc > 0) {
                gp = arena_alloc(checker.arena, sizeof(char*) * gc);
                for (int j = 0; j < gc; j++)
                    gp[j] = arena_strdup(checker.arena,
                                         item->data.enum_stmt.generic_params[j]);
            }
            Type *et = make_enum_type(name, vn, vt, vtc, vc, gp, gc);
            typecheck_define(name, et, false, loc);
            break;
        }
        case STMT_TRAIT: {
            const char *name = item->data.trait_stmt.name;
            if (typecheck_lookup(name)) {
                rune_error(loc, "duplicate definition of '%s'", name);
                checker.error_count++;
                break;
            }
            int mc = item->data.trait_stmt.method_count;
            char **mn = arena_alloc(checker.arena, sizeof(char*) * mc);
            Type **mt = arena_alloc(checker.arena, sizeof(Type*) * mc);
            for (int j = 0; j < mc; j++) {
                mn[j] = arena_strdup(checker.arena,
                                     item->data.trait_stmt.methods[j].name);
                int pc = item->data.trait_stmt.methods[j].param_count;
                Type **params = arena_alloc(checker.arena, sizeof(Type*) * pc);
                for (int k = 0; k < pc; k++)
                    params[k] = item->data.trait_stmt.methods[j].params[k].type;
                mt[j] = make_fn_type(params, pc,
                                     item->data.trait_stmt.methods[j].ret_type);
            }
            Type *tt = make_trait_type(name, mn, mt, mc);
            typecheck_define(name, tt, false, loc);
            break;
        }
        case STMT_FN: {
            const char *name = item->data.fn_stmt.name;
            if (typecheck_lookup(name)) {
                rune_error(loc, "duplicate definition of '%s'", name);
                checker.error_count++;
                break;
            }
            /* Register function signature (body checked in pass 2) */
            int pc = item->data.fn_stmt.param_count;
            Type **pt = arena_alloc(checker.arena, sizeof(Type*) * pc);
            for (int j = 0; j < pc; j++)
                pt[j] = item->data.fn_stmt.params[j].type;
            Type *rt = item->data.fn_stmt.ret_type;
            if (!rt) rt = type_table_get_primitive(TY_VOID);
            Type *fn_type = make_fn_type(pt, pc, rt);
            typecheck_define(name, fn_type, false, loc);
            break;
        }
        case STMT_IMPL: {
            /* Register that the target type implements the trait */
            Type *target = item->data.impl_stmt.target_type;
            if (item->data.impl_stmt.trait_name) {
                type_register_impl(target, item->data.impl_stmt.trait_name);
            }
            break;
        }
        default:
            break;
        }
    }

    /*=== Pass 2: Type check all bodies ===*/
    for (int i = 0; i < mod->item_count; i++) {
        Stmt *item = mod->items[i];
        if (!item) continue;

        AstKind kind = item->base.kind;
        switch (kind) {
        case STMT_FN:
            /* Re-check function definitions (now with bodies) */
            check_stmt(item);
            break;

        case STMT_IMPL: {
            /* Check impl item bodies */
            for (int j = 0; j < item->data.impl_stmt.item_count; j++) {
                Stmt *impl_item = item->data.impl_stmt.items[j].fn_def;
                if (impl_item) check_stmt(impl_item);
            }
            break;
        }

        case STMT_STRUCT:
        case STMT_ENUM:
        case STMT_TRAIT:
            /* Already registered in pass 1, nothing more */
            break;

        default:
            /* Check other top-level statements */
            check_stmt(item);
            break;
        }
    }

    typecheck_pop_scope(); /* module scope */
    return checker.error_count > 0 ? 1 : 0;
}

/*=== Initialization ===*/

void typecheck_init(Arena *arena) {
    checker.arena        = arena;
    checker.current_scope = NULL;
    checker.current_fn_ret = NULL;
    checker.current_fn_type = NULL;
    checker.error_count   = 0;
    checker.current_module = NULL;
    checker.in_loop       = false;
    checker.in_unsafe     = false;

    /* Register built-in types and traits */
    register_builtin_types(arena);
    register_builtin_traits(arena);
}
