/*=== macro_expand.c — Macro expansion engine for the Rune compiler ===*/

#include "macro_expand.h"
#include "../rune_core.h"
#include <string.h>

/*=== Forward declarations ===*/
static int  expand_module_items(Module *mod, Arena *arena);
static int  walk_stmt_expand(Stmt *s, Stmt **macros, int macro_count, Arena *arena);
static int  walk_expr_expand(Expr **e_ptr, Stmt **macros, int macro_count, Arena *arena);
static Expr *expand_macro_invoke(const char *name, Expr **args, int arg_count,
                                  Stmt **macros, int macro_count, Arena *arena);
static Stmt *generate_derive_debug(Stmt *struct_stmt, Arena *arena);
static Stmt *generate_derive_clone(Stmt *struct_stmt, Arena *arena);

/*=== AST node allocation helpers (mirror parser.c statics) ===*/

static Stmt *new_stmt(Arena *a, AstKind kind, SrcLoc loc) {
    Stmt *s = arena_alloc(a, sizeof(Stmt));
    memset(s, 0, sizeof(Stmt));
    s->base.kind = kind;
    s->base.loc = loc;
    return s;
}

static Expr *new_expr(Arena *a, AstKind kind, SrcLoc loc) {
    Expr *e = arena_alloc(a, sizeof(Expr));
    memset(e, 0, sizeof(Expr));
    e->base.kind = kind;
    e->base.loc = loc;
    return e;
}

/*=== Expression cloning (shallow copy + recurse into sub-expressions) ===*/

static Expr *clone_expr(Expr *src, Arena *arena) {
    if (!src) return NULL;
    Expr *dst = arena_alloc(arena, sizeof(Expr));
    memcpy(dst, src, sizeof(Expr));

    switch (src->base.kind) {
    case EXPR_BINARY:
        dst->data.binary_expr.left  = clone_expr(src->data.binary_expr.left, arena);
        dst->data.binary_expr.right = clone_expr(src->data.binary_expr.right, arena);
        break;
    case EXPR_UNARY:
        dst->data.unary_expr.operand = clone_expr(src->data.unary_expr.operand, arena);
        break;
    case EXPR_CALL:
        dst->data.call_expr.callee = clone_expr(src->data.call_expr.callee, arena);
        if (src->data.call_expr.arg_count > 0) {
            dst->data.call_expr.args = arena_alloc(arena, sizeof(Expr*) * src->data.call_expr.arg_count);
            for (int i = 0; i < src->data.call_expr.arg_count; i++) {
                dst->data.call_expr.args[i] = clone_expr(src->data.call_expr.args[i], arena);
            }
        }
        break;
    case EXPR_DOT:
        dst->data.dot_expr.object = clone_expr(src->data.dot_expr.object, arena);
        break;
    case EXPR_INDEX:
        dst->data.index_expr.object = clone_expr(src->data.index_expr.object, arena);
        dst->data.index_expr.index  = clone_expr(src->data.index_expr.index, arena);
        break;
    case EXPR_IF:
        dst->data.if_expr.cond      = clone_expr(src->data.if_expr.cond, arena);
        dst->data.if_expr.then_expr = clone_expr(src->data.if_expr.then_expr, arena);
        dst->data.if_expr.else_expr = clone_expr(src->data.if_expr.else_expr, arena);
        break;
    case EXPR_BLOCK:
        if (src->data.block_expr.count > 0) {
            dst->data.block_expr.stmts = arena_alloc(arena, sizeof(Stmt*) * src->data.block_expr.count);
            /* Note: cloning statements inside block exprs is complex;
               for macro expansion use cases, the block stmts are handled
               at the statement level. We keep the pointer. */
            /* In a proper implementation, we would deep-copy statements here. */
        }
        dst->data.block_expr.final_expr = clone_expr(src->data.block_expr.final_expr, arena);
        break;
    case EXPR_LAMBDA:
        /* Lambdas are complex; shallow copy for now */
        break;
    case EXPR_NEW:
        dst->data.new_expr.arg_count = src->data.new_expr.arg_count;
        if (src->data.new_expr.arg_count > 0) {
            dst->data.new_expr.args = arena_alloc(arena, sizeof(Expr*) * src->data.new_expr.arg_count);
            for (int i = 0; i < src->data.new_expr.arg_count; i++) {
                dst->data.new_expr.args[i] = clone_expr(src->data.new_expr.args[i], arena);
            }
        }
        break;
    case EXPR_CAST:
        dst->data.cast_expr.expr = clone_expr(src->data.cast_expr.expr, arena);
        break;
    case EXPR_ARRAY_LIT:
        if (src->data.array_lit.count > 0) {
            dst->data.array_lit.elements = arena_alloc(arena, sizeof(Expr*) * src->data.array_lit.count);
            for (int i = 0; i < src->data.array_lit.count; i++) {
                dst->data.array_lit.elements[i] = clone_expr(src->data.array_lit.elements[i], arena);
            }
        }
        break;
    case EXPR_MAP_LIT:
        if (src->data.map_lit.count > 0) {
            dst->data.map_lit.keys = arena_alloc(arena, sizeof(Expr*) * src->data.map_lit.count);
            dst->data.map_lit.vals = arena_alloc(arena, sizeof(Expr*) * src->data.map_lit.count);
            for (int i = 0; i < src->data.map_lit.count; i++) {
                dst->data.map_lit.keys[i] = clone_expr(src->data.map_lit.keys[i], arena);
                dst->data.map_lit.vals[i] = clone_expr(src->data.map_lit.vals[i], arena);
            }
        }
        break;
    case EXPR_STRUCT_LIT:
        if (src->data.struct_lit.field_count > 0) {
            dst->data.struct_lit.field_vals = arena_alloc(arena, sizeof(Expr*) * src->data.struct_lit.field_count);
            for (int i = 0; i < src->data.struct_lit.field_count; i++) {
                dst->data.struct_lit.field_vals[i] = clone_expr(src->data.struct_lit.field_vals[i], arena);
            }
        }
        break;
    case EXPR_ENUM_VARIANT:
        if (src->data.enum_variant.arg_count > 0) {
            dst->data.enum_variant.args = arena_alloc(arena, sizeof(Expr*) * src->data.enum_variant.arg_count);
            for (int i = 0; i < src->data.enum_variant.arg_count; i++) {
                dst->data.enum_variant.args[i] = clone_expr(src->data.enum_variant.args[i], arena);
            }
        }
        break;
    case EXPR_RANGE:
        dst->data.range_expr.start = clone_expr(src->data.range_expr.start, arena);
        dst->data.range_expr.end   = clone_expr(src->data.range_expr.end, arena);
        break;
    case EXPR_QUESTION:
        dst->data.question_expr.inner = clone_expr(src->data.question_expr.inner, arena);
        break;
    case EXPR_AS:
        dst->data.as_expr.expr = clone_expr(src->data.as_expr.expr, arena);
        break;
    case EXPR_IS:
        dst->data.is_expr.expr = clone_expr(src->data.is_expr.expr, arena);
        break;
    case EXPR_MACRO_INVOKE:
        /* Nested macro invocations need expansion too */
        if (src->data.macro_invoke_expr.arg_count > 0) {
            dst->data.macro_invoke_expr.args = arena_alloc(arena, sizeof(Expr*) * src->data.macro_invoke_expr.arg_count);
            for (int i = 0; i < src->data.macro_invoke_expr.arg_count; i++) {
                dst->data.macro_invoke_expr.args[i] = clone_expr(src->data.macro_invoke_expr.args[i], arena);
            }
        }
        break;
    /* Leaf expression kinds — no sub-expressions to clone */
    case EXPR_INT: case EXPR_FLOAT: case EXPR_STR: case EXPR_CHAR:
    case EXPR_BOOL: case EXPR_IDENT: case EXPR_NULL:
    case EXPR_MEMBER:
    case EXPR_MATCH: /* complex, shallow */
        break;
    }
    return dst;
}

/*=== Macro table search ===*/

static Stmt *find_macro(const char *name, Stmt **macros, int macro_count) {
    for (int i = 0; i < macro_count; i++) {
        if (macros[i] && strcmp(macros[i]->data.macro_stmt.name, name) == 0) {
            return macros[i];
        }
    }
    return NULL;
}

/*=== Parameter substitution in the macro body ===*/

/* Substitute all $param references in an expression with the corresponding argument.
   Returns a new (or cloned) expression tree with substitutions applied. */
static Expr *subst_expr(Expr *body_expr, Stmt *macro_def,
                        Expr **args, int arg_count, Arena *arena) {
    if (!body_expr) return NULL;

    switch (body_expr->base.kind) {
    case EXPR_IDENT: {
        const char *name = body_expr->data.ident_expr.name;
        /* Check if this identifier is a macro parameter */
        for (int i = 0; i < macro_def->data.macro_stmt.param_count; i++) {
            if (strcmp(name, macro_def->data.macro_stmt.params[i]) == 0) {
                /* Substitute with the argument expression (clone it) */
                if (i < arg_count) {
                    return clone_expr(args[i], arena);
                } else {
                    /* Not enough arguments — error handled at call site */
                    return clone_expr(body_expr, arena);
                }
            }
        }
        /* Not a parameter — return as-is */
        return clone_expr(body_expr, arena);
    }

    case EXPR_BINARY: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.binary_expr.left  = subst_expr(body_expr->data.binary_expr.left,  macro_def, args, arg_count, arena);
        e->data.binary_expr.right = subst_expr(body_expr->data.binary_expr.right, macro_def, args, arg_count, arena);
        return e;
    }
    case EXPR_UNARY: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.unary_expr.operand = subst_expr(body_expr->data.unary_expr.operand, macro_def, args, arg_count, arena);
        return e;
    }
    case EXPR_CALL: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.call_expr.callee = subst_expr(body_expr->data.call_expr.callee, macro_def, args, arg_count, arena);
        if (body_expr->data.call_expr.arg_count > 0) {
            e->data.call_expr.args = arena_alloc(arena, sizeof(Expr*) * body_expr->data.call_expr.arg_count);
            for (int i = 0; i < body_expr->data.call_expr.arg_count; i++) {
                e->data.call_expr.args[i] = subst_expr(body_expr->data.call_expr.args[i], macro_def, args, arg_count, arena);
            }
        }
        return e;
    }
    case EXPR_DOT: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.dot_expr.object = subst_expr(body_expr->data.dot_expr.object, macro_def, args, arg_count, arena);
        return e;
    }
    case EXPR_INDEX: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.index_expr.object = subst_expr(body_expr->data.index_expr.object, macro_def, args, arg_count, arena);
        e->data.index_expr.index  = subst_expr(body_expr->data.index_expr.index,  macro_def, args, arg_count, arena);
        return e;
    }
    case EXPR_IF: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.if_expr.cond      = subst_expr(body_expr->data.if_expr.cond,      macro_def, args, arg_count, arena);
        e->data.if_expr.then_expr = subst_expr(body_expr->data.if_expr.then_expr, macro_def, args, arg_count, arena);
        e->data.if_expr.else_expr = subst_expr(body_expr->data.if_expr.else_expr, macro_def, args, arg_count, arena);
        return e;
    }
    case EXPR_BLOCK: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.block_expr.final_expr = subst_expr(body_expr->data.block_expr.final_expr, macro_def, args, arg_count, arena);
        /* Walk block statements for substitution and macro expansion */
        if (e->data.block_expr.count > 0) {
            /* We pass a dummy macro table — nested expansions handled by caller */
            for (int i = 0; i < e->data.block_expr.count; i++) {
                walk_stmt_expand(e->data.block_expr.stmts[i], &macro_def, 1, arena);
            }
        }
        return e;
    }
    case EXPR_STRUCT_LIT: {
        Expr *e = clone_expr(body_expr, arena);
        if (body_expr->data.struct_lit.field_count > 0) {
            e->data.struct_lit.field_vals = arena_alloc(arena, sizeof(Expr*) * body_expr->data.struct_lit.field_count);
            for (int i = 0; i < body_expr->data.struct_lit.field_count; i++) {
                e->data.struct_lit.field_vals[i] = subst_expr(body_expr->data.struct_lit.field_vals[i], macro_def, args, arg_count, arena);
            }
        }
        return e;
    }
    case EXPR_MACRO_INVOKE: {
        /* Nested macro invocation — expand it */
        return expand_macro_invoke(
            body_expr->data.macro_invoke_expr.name,
            body_expr->data.macro_invoke_expr.args,
            body_expr->data.macro_invoke_expr.arg_count,
            &macro_def, 0, arena); /* pass empty macro table — we'll handle separately */
    }
    case EXPR_ARRAY_LIT: {
        Expr *e = clone_expr(body_expr, arena);
        if (body_expr->data.array_lit.count > 0) {
            e->data.array_lit.elements = arena_alloc(arena, sizeof(Expr*) * body_expr->data.array_lit.count);
            for (int i = 0; i < body_expr->data.array_lit.count; i++) {
                e->data.array_lit.elements[i] = subst_expr(body_expr->data.array_lit.elements[i], macro_def, args, arg_count, arena);
            }
        }
        return e;
    }
    case EXPR_CAST:
    case EXPR_AS: {
        Expr *e = clone_expr(body_expr, arena);
        if (body_expr->base.kind == EXPR_CAST) {
            e->data.cast_expr.expr = subst_expr(body_expr->data.cast_expr.expr, macro_def, args, arg_count, arena);
        } else {
            e->data.as_expr.expr = subst_expr(body_expr->data.as_expr.expr, macro_def, args, arg_count, arena);
        }
        return e;
    }
    case EXPR_QUESTION: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.question_expr.inner = subst_expr(body_expr->data.question_expr.inner, macro_def, args, arg_count, arena);
        return e;
    }
    case EXPR_RANGE: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.range_expr.start = subst_expr(body_expr->data.range_expr.start, macro_def, args, arg_count, arena);
        e->data.range_expr.end   = subst_expr(body_expr->data.range_expr.end,   macro_def, args, arg_count, arena);
        return e;
    }
    case EXPR_IS: {
        Expr *e = clone_expr(body_expr, arena);
        e->data.is_expr.expr = subst_expr(body_expr->data.is_expr.expr, macro_def, args, arg_count, arena);
        return e;
    }

    /* Leaf nodes — just clone */
    case EXPR_INT: case EXPR_FLOAT: case EXPR_STR: case EXPR_CHAR:
    case EXPR_BOOL: case EXPR_NULL: case EXPR_MEMBER:
    case EXPR_NEW:   case EXPR_LAMBDA: case EXPR_ENUM_VARIANT:
    case EXPR_MAP_LIT: case EXPR_MATCH:
    default:
        return clone_expr(body_expr, arena);
    }
}

/*=== Expand a single macro invocation ===*/

/* Given a macro name and arguments, produce the expanded expression.
   Returns NULL if the macro is not found. */
static Expr *expand_macro_invoke(const char *name, Expr **args, int arg_count,
                                  Stmt **macros, int macro_count, Arena *arena) {
    Stmt *macro_def = find_macro(name, macros, macro_count);
    if (!macro_def) {
        rune_error(LOC_NONE, "macro '%s' not found", name);
        return NULL;
    }

    int expected_count = macro_def->data.macro_stmt.param_count;
    if (arg_count != expected_count) {
        rune_error(LOC_NONE, "macro '%s' expects %d arguments, got %d",
                   name, expected_count, arg_count);
        return NULL;
    }

    /* The macro body is a block of statements */
    Stmt *body = macro_def->data.macro_stmt.body;
    if (!body || body->base.kind != STMT_BLOCK) {
        rune_error(LOC_NONE, "macro '%s' has no body", name);
        return NULL;
    }

    int stmt_count = body->data.block_stmt.count;

    /* If the macro body has a single expression statement, expand to just that expression.
       Otherwise, wrap statements in a block expression. */
    if (stmt_count == 1) {
        Stmt *single = body->data.block_stmt.stmts[0];
        if (single->base.kind == STMT_EXPR && single->data.expr_stmt.expr) {
            /* Single expression — substitute and return */
            return subst_expr(single->data.expr_stmt.expr, macro_def, args, arg_count, arena);
        }
        if (single->base.kind == STMT_RETURN && single->data.return_stmt.value) {
            /* Single return expression — substitute and return the value */
            return subst_expr(single->data.return_stmt.value, macro_def, args, arg_count, arena);
        }
    }

    /* Multiple statements — wrap in a block expression */
    int cap = stmt_count + 2;
    Stmt **new_stmts = arena_alloc(arena, sizeof(Stmt*) * cap);
    int new_count = 0;

    for (int i = 0; i < stmt_count; i++) {
        Stmt *orig = body->data.block_stmt.stmts[i];

        if (orig->base.kind == STMT_EXPR && orig->data.expr_stmt.expr) {
            Stmt *s = new_stmt(arena, STMT_EXPR, orig->base.loc);
            s->data.expr_stmt.expr = subst_expr(orig->data.expr_stmt.expr, macro_def, args, arg_count, arena);
            new_stmts[new_count++] = s;
        } else if (orig->base.kind == STMT_RETURN && orig->data.return_stmt.value) {
            Stmt *s = new_stmt(arena, STMT_RETURN, orig->base.loc);
            s->data.return_stmt.value = subst_expr(orig->data.return_stmt.value, macro_def, args, arg_count, arena);
            new_stmts[new_count++] = s;
        } else if (orig->base.kind == STMT_LET) {
            Stmt *s = new_stmt(arena, STMT_LET, orig->base.loc);
            s->data.let_stmt.name = orig->data.let_stmt.name;
            s->data.let_stmt.is_mut = orig->data.let_stmt.is_mut;
            s->data.let_stmt.annotated_type = orig->data.let_stmt.annotated_type;
            if (orig->data.let_stmt.init) {
                s->data.let_stmt.init = subst_expr(orig->data.let_stmt.init, macro_def, args, arg_count, arena);
            }
            new_stmts[new_count++] = s;
        }
        /* Other statement types: skip for now (not commonly used in macro bodies) */
    }

    if (new_count == 0) {
        return NULL;
    }

    Expr *block = new_expr(arena, EXPR_BLOCK, LOC_NONE);
    block->data.block_expr.stmts = new_stmts;
    block->data.block_expr.count = new_count;
    block->data.block_expr.final_expr = NULL;

    /* Extract final expression if last stmt is an expr_stmt */
    if (new_count > 0) {
        Stmt *last = new_stmts[new_count - 1];
        if (last->base.kind == STMT_EXPR) {
            block->data.block_expr.final_expr = last->data.expr_stmt.expr;
            block->data.block_expr.count--;
        } else if (last->base.kind == STMT_RETURN) {
            block->data.block_expr.final_expr = last->data.return_stmt.value;
            block->data.block_expr.count--;
        }
    }

    return block;
}

/*=== Walk expressions to find and expand macro invocations ===*/

/* Walk an expression tree and expand any EXPR_MACRO_INVOKE nodes.
   '*e_ptr' may be replaced with the expanded expression.
   Returns error count. */
static int walk_expr_expand(Expr **e_ptr, Stmt **macros, int macro_count, Arena *arena) {
    int errors = 0;
    Expr *e = *e_ptr;
    if (!e) return 0;

    switch (e->base.kind) {
    case EXPR_MACRO_INVOKE: {
        Expr *expanded = expand_macro_invoke(
            e->data.macro_invoke_expr.name,
            e->data.macro_invoke_expr.args,
            e->data.macro_invoke_expr.arg_count,
            macros, macro_count, arena);
        if (expanded) {
            *e_ptr = expanded;
            /* Recursively walk the expanded expression for any nested invocations */
            errors += walk_expr_expand(e_ptr, macros, macro_count, arena);
        } else {
            errors++;
        }
        break;
    }

    case EXPR_BINARY:
        errors += walk_expr_expand(&e->data.binary_expr.left,  macros, macro_count, arena);
        errors += walk_expr_expand(&e->data.binary_expr.right, macros, macro_count, arena);
        break;
    case EXPR_UNARY:
        errors += walk_expr_expand(&e->data.unary_expr.operand, macros, macro_count, arena);
        break;
    case EXPR_CALL:
        errors += walk_expr_expand(&e->data.call_expr.callee, macros, macro_count, arena);
        for (int i = 0; i < e->data.call_expr.arg_count; i++) {
            errors += walk_expr_expand(&e->data.call_expr.args[i], macros, macro_count, arena);
        }
        break;
    case EXPR_DOT:
        errors += walk_expr_expand(&e->data.dot_expr.object, macros, macro_count, arena);
        break;
    case EXPR_INDEX:
        errors += walk_expr_expand(&e->data.index_expr.object, macros, macro_count, arena);
        errors += walk_expr_expand(&e->data.index_expr.index,  macros, macro_count, arena);
        break;
    case EXPR_IF:
        errors += walk_expr_expand(&e->data.if_expr.cond,  macros, macro_count, arena);
        errors += walk_expr_expand(&e->data.if_expr.then_expr, macros, macro_count, arena);
        if (e->data.if_expr.else_expr) {
            errors += walk_expr_expand(&e->data.if_expr.else_expr, macros, macro_count, arena);
        }
        break;
    case EXPR_BLOCK:
        for (int i = 0; i < e->data.block_expr.count; i++) {
            errors += walk_stmt_expand(e->data.block_expr.stmts[i], macros, macro_count, arena);
        }
        if (e->data.block_expr.final_expr) {
            errors += walk_expr_expand(&e->data.block_expr.final_expr, macros, macro_count, arena);
        }
        break;
    case EXPR_NEW:
        for (int i = 0; i < e->data.new_expr.arg_count; i++) {
            errors += walk_expr_expand(&e->data.new_expr.args[i], macros, macro_count, arena);
        }
        break;
    case EXPR_CAST:
        errors += walk_expr_expand(&e->data.cast_expr.expr, macros, macro_count, arena);
        break;
    case EXPR_AS:
        errors += walk_expr_expand(&e->data.as_expr.expr, macros, macro_count, arena);
        break;
    case EXPR_IS:
        errors += walk_expr_expand(&e->data.is_expr.expr, macros, macro_count, arena);
        break;
    case EXPR_ARRAY_LIT:
        for (int i = 0; i < e->data.array_lit.count; i++) {
            errors += walk_expr_expand(&e->data.array_lit.elements[i], macros, macro_count, arena);
        }
        break;
    case EXPR_MAP_LIT:
        for (int i = 0; i < e->data.map_lit.count; i++) {
            errors += walk_expr_expand(&e->data.map_lit.keys[i], macros, macro_count, arena);
            errors += walk_expr_expand(&e->data.map_lit.vals[i], macros, macro_count, arena);
        }
        break;
    case EXPR_STRUCT_LIT:
        for (int i = 0; i < e->data.struct_lit.field_count; i++) {
            errors += walk_expr_expand(&e->data.struct_lit.field_vals[i], macros, macro_count, arena);
        }
        break;
    case EXPR_ENUM_VARIANT:
        for (int i = 0; i < e->data.enum_variant.arg_count; i++) {
            errors += walk_expr_expand(&e->data.enum_variant.args[i], macros, macro_count, arena);
        }
        break;
    case EXPR_RANGE:
        if (e->data.range_expr.start) {
            errors += walk_expr_expand(&e->data.range_expr.start, macros, macro_count, arena);
        }
        if (e->data.range_expr.end) {
            errors += walk_expr_expand(&e->data.range_expr.end, macros, macro_count, arena);
        }
        break;
    case EXPR_QUESTION:
        errors += walk_expr_expand(&e->data.question_expr.inner, macros, macro_count, arena);
        break;
    case EXPR_LAMBDA:
        /* Lambda body — walk if it's an expression */
        if (e->data.lambda_expr.body) {
            errors += walk_expr_expand(&e->data.lambda_expr.body, macros, macro_count, arena);
        }
        break;

    /* Leaf nodes */
    case EXPR_INT: case EXPR_FLOAT: case EXPR_STR: case EXPR_CHAR:
    case EXPR_BOOL: case EXPR_IDENT: case EXPR_NULL: case EXPR_MEMBER:
    case EXPR_MATCH:
        break;
    }
    return errors;
}

/* Walk a statement and expand any macro invocations within it */
static int walk_stmt_expand(Stmt *s, Stmt **macros, int macro_count, Arena *arena) {
    int errors = 0;
    if (!s) return 0;

    switch (s->base.kind) {
    case STMT_EXPR:
        if (s->data.expr_stmt.expr) {
            errors += walk_expr_expand(&s->data.expr_stmt.expr, macros, macro_count, arena);
        }
        break;

    case STMT_LET:
        if (s->data.let_stmt.init) {
            errors += walk_expr_expand(&s->data.let_stmt.init, macros, macro_count, arena);
        }
        break;

    case STMT_RETURN:
        if (s->data.return_stmt.value) {
            errors += walk_expr_expand(&s->data.return_stmt.value, macros, macro_count, arena);
        }
        break;

    case STMT_IF:
        errors += walk_expr_expand(&s->data.if_stmt.cond, macros, macro_count, arena);
        errors += walk_stmt_expand(s->data.if_stmt.then_block, macros, macro_count, arena);
        if (s->data.if_stmt.else_block) {
            errors += walk_stmt_expand(s->data.if_stmt.else_block, macros, macro_count, arena);
        }
        break;

    case STMT_WHILE:
        errors += walk_expr_expand(&s->data.while_stmt.cond, macros, macro_count, arena);
        errors += walk_stmt_expand(s->data.while_stmt.body, macros, macro_count, arena);
        break;

    case STMT_FOR:
        if (s->data.for_stmt.iter) {
            errors += walk_expr_expand(&s->data.for_stmt.iter, macros, macro_count, arena);
        }
        errors += walk_stmt_expand(s->data.for_stmt.body, macros, macro_count, arena);
        break;

    case STMT_MATCH:
        if (s->data.match_stmt.target) {
            errors += walk_expr_expand(&s->data.match_stmt.target, macros, macro_count, arena);
        }
        for (int i = 0; i < s->data.match_stmt.arm_count; i++) {
            if (s->data.match_stmt.arms[i].guard) {
                errors += walk_expr_expand(&s->data.match_stmt.arms[i].guard, macros, macro_count, arena);
            }
            errors += walk_stmt_expand(s->data.match_stmt.arms[i].body, macros, macro_count, arena);
        }
        break;

    case STMT_BLOCK:
        for (int i = 0; i < s->data.block_stmt.count; i++) {
            errors += walk_stmt_expand(s->data.block_stmt.stmts[i], macros, macro_count, arena);
        }
        break;

    case STMT_ZONE:
    case STMT_RESOURCE_ZONE:
    case STMT_TRIVIAL_ZONE:
        errors += walk_stmt_expand(s->data.zone_stmt.body, macros, macro_count, arena);
        break;

    case STMT_SPAWN:
        if (s->data.spawn_stmt.call) {
            errors += walk_expr_expand(&s->data.spawn_stmt.call, macros, macro_count, arena);
        }
        break;

    case STMT_SELECT:
        for (int i = 0; i < s->data.select_stmt.count; i++) {
            if (s->data.select_stmt.arms[i].channel_expr) {
                errors += walk_expr_expand(&s->data.select_stmt.arms[i].channel_expr, macros, macro_count, arena);
            }
            errors += walk_stmt_expand(s->data.select_stmt.arms[i].body, macros, macro_count, arena);
        }
        break;

    case STMT_TRY:
        errors += walk_stmt_expand(s->data.try_stmt.body, macros, macro_count, arena);
        for (int i = 0; i < s->data.try_stmt.catch_count; i++) {
            errors += walk_stmt_expand(s->data.try_stmt.catches[i].body, macros, macro_count, arena);
        }
        break;

    case STMT_FN:
        if (s->data.fn_stmt.body) {
            errors += walk_stmt_expand(s->data.fn_stmt.body, macros, macro_count, arena);
        }
        break;

    case STMT_IMPL:
        for (int i = 0; i < s->data.impl_stmt.item_count; i++) {
            if (s->data.impl_stmt.items[i].fn_def) {
                errors += walk_stmt_expand(s->data.impl_stmt.items[i].fn_def, macros, macro_count, arena);
            }
        }
        break;

    case STMT_STRUCT:
    case STMT_ENUM:
    case STMT_TRAIT:
    case STMT_IMPORT:
    case STMT_MACRO:
    case STMT_DERIVE:
    case STMT_EXTERN_BLOCK:
        /* No expressions to expand in these */
        break;
    }
    return errors;
}

/*=== @derive expansion helpers ===*/

/* Generate Debug impl: fn fmt(self) -> str */
static Stmt *generate_derive_debug(Stmt *struct_stmt, Arena *arena) {
    const char *struct_name = struct_stmt->data.struct_stmt.name;
    int fc = struct_stmt->data.struct_stmt.field_count;
    StructField *fields = struct_stmt->data.struct_stmt.fields;

    /* Build the return expression: "StructName { field1: " + self.field1.to_str() + ", field2: " + self.field2.to_str() + " }" */

    SrcLoc loc = struct_stmt->base.loc;

    /* Start with: "StructName { " */
    char buf[256];
    snprintf(buf, sizeof(buf), "%s { ", struct_name);

    Expr *result = new_expr(arena, EXPR_STR, loc);
    result->data.str_expr.val = arena_strdup(arena, buf);

    for (int i = 0; i < fc; i++) {
        /* Concatenate: result + field_name + ": " */
        {
            snprintf(buf, sizeof(buf), "%s: ", fields[i].name);
            Expr *label = new_expr(arena, EXPR_STR, loc);
            label->data.str_expr.val = arena_strdup(arena, buf);

            Expr *cat = new_expr(arena, EXPR_BINARY, loc);
            cat->data.binary_expr.op = OP_PLUS;
            cat->data.binary_expr.left = result;
            cat->data.binary_expr.right = label;
            result = cat;
        }

        /* self.field_name */
        {
            Expr *self_expr = new_expr(arena, EXPR_IDENT, loc);
            self_expr->data.ident_expr.name = arena_strdup(arena, "self");

            /* TODO: convert field value to string. For now, use a placeholder. */
            Expr *field_access = new_expr(arena, EXPR_DOT, loc);
            field_access->data.dot_expr.object = self_expr;
            field_access->data.dot_expr.member = arena_strdup(arena, fields[i].name);

            Expr *cat = new_expr(arena, EXPR_BINARY, loc);
            cat->data.binary_expr.op = OP_PLUS;
            cat->data.binary_expr.left = result;
            cat->data.binary_expr.right = field_access;
            result = cat;
        }

        /* Add comma separator if not last field */
        if (i < fc - 1) {
            Expr *comma = new_expr(arena, EXPR_STR, loc);
            comma->data.str_expr.val = arena_strdup(arena, ", ");

            Expr *cat = new_expr(arena, EXPR_BINARY, loc);
            cat->data.binary_expr.op = OP_PLUS;
            cat->data.binary_expr.left = result;
            cat->data.binary_expr.right = comma;
            result = cat;
        }
    }

    /* Closing: " }" */
    {
        Expr *close = new_expr(arena, EXPR_STR, loc);
        close->data.str_expr.val = arena_strdup(arena, " }");

        Expr *cat = new_expr(arena, EXPR_BINARY, loc);
        cat->data.binary_expr.op = OP_PLUS;
        cat->data.binary_expr.left = result;
        cat->data.binary_expr.right = close;
        result = cat;
    }

    /* Build: return result; */
    Stmt *ret_stmt = new_stmt(arena, STMT_RETURN, loc);
    ret_stmt->data.return_stmt.value = result;

    /* Build block: { return ...; } */
    Stmt *body_block = new_stmt(arena, STMT_BLOCK, loc);
    body_block->data.block_stmt.stmts = arena_alloc(arena, sizeof(Stmt*) * 1);
    body_block->data.block_stmt.stmts[0] = ret_stmt;
    body_block->data.block_stmt.count = 1;

    /* FnParam: self */
    FnParam *params = arena_alloc(arena, sizeof(FnParam));
    memset(params, 0, sizeof(FnParam));
    params[0].name = arena_strdup(arena, "self");
    /* Self type will be resolved by type checker */

    /* Build fn fmt(self) -> str { body } */
    Stmt *fn_stmt = new_stmt(arena, STMT_FN, loc);
    fn_stmt->data.fn_stmt.name = arena_strdup(arena, "fmt");
    fn_stmt->data.fn_stmt.params = params;
    fn_stmt->data.fn_stmt.param_count = 1;
    fn_stmt->data.fn_stmt.ret_type = NULL; /* str — let type checker infer from return */
    fn_stmt->data.fn_stmt.body = body_block;
    fn_stmt->data.fn_stmt.is_pub = false;
    fn_stmt->data.fn_stmt.is_async = false;
    fn_stmt->data.fn_stmt.is_extern = false;
    fn_stmt->data.fn_stmt.generic_params = NULL;
    fn_stmt->data.fn_stmt.generic_count = 0;

    /* Build ImplItem */
    ImplItem *items = arena_alloc(arena, sizeof(ImplItem));
    memset(items, 0, sizeof(ImplItem));
    items[0].name = arena_strdup(arena, "fmt");
    items[0].fn_def = fn_stmt;

    /* Build struct type reference */
    Type *target_type = arena_alloc(arena, sizeof(Type));
    memset(target_type, 0, sizeof(Type));
    target_type->kind = TY_STRUCT;
    target_type->name = arena_strdup(arena, struct_name);

    /* Build impl Debug for StructName { ... } */
    Stmt *impl_stmt = new_stmt(arena, STMT_IMPL, loc);
    impl_stmt->data.impl_stmt.target_type = target_type;
    impl_stmt->data.impl_stmt.trait_name = arena_strdup(arena, "Debug");
    impl_stmt->data.impl_stmt.items = items;
    impl_stmt->data.impl_stmt.item_count = 1;

    return impl_stmt;
}

/* Generate Clone impl: fn clone(self) -> Self */
static Stmt *generate_derive_clone(Stmt *struct_stmt, Arena *arena) {
    const char *struct_name = struct_stmt->data.struct_stmt.name;
    int fc = struct_stmt->data.struct_stmt.field_count;
    StructField *fields = struct_stmt->data.struct_stmt.fields;

    SrcLoc loc = struct_stmt->base.loc;

    /* Build struct literal: StructName { field1: self.field1, field2: self.field2, ... } */
    char **fnames = arena_alloc(arena, sizeof(char*) * fc);
    Expr **fvals  = arena_alloc(arena, sizeof(Expr*) * fc);

    for (int i = 0; i < fc; i++) {
        fnames[i] = arena_strdup(arena, fields[i].name);

        /* self.field_name */
        Expr *self_expr = new_expr(arena, EXPR_IDENT, loc);
        self_expr->data.ident_expr.name = arena_strdup(arena, "self");

        Expr *field_access = new_expr(arena, EXPR_DOT, loc);
        field_access->data.dot_expr.object = self_expr;
        field_access->data.dot_expr.member = arena_strdup(arena, fields[i].name);

        fvals[i] = field_access;
    }

    Expr *struct_lit = new_expr(arena, EXPR_STRUCT_LIT, loc);
    struct_lit->data.struct_lit.struct_name = arena_strdup(arena, struct_name);
    struct_lit->data.struct_lit.field_names = fnames;
    struct_lit->data.struct_lit.field_vals  = fvals;
    struct_lit->data.struct_lit.field_count = fc;

    /* return StructName { ... }; */
    Stmt *ret_stmt = new_stmt(arena, STMT_RETURN, loc);
    ret_stmt->data.return_stmt.value = struct_lit;

    /* Block: { return ...; } */
    Stmt *body_block = new_stmt(arena, STMT_BLOCK, loc);
    body_block->data.block_stmt.stmts = arena_alloc(arena, sizeof(Stmt*) * 1);
    body_block->data.block_stmt.stmts[0] = ret_stmt;
    body_block->data.block_stmt.count = 1;

    /* FnParam: self */
    FnParam *params = arena_alloc(arena, sizeof(FnParam));
    memset(params, 0, sizeof(FnParam));
    params[0].name = arena_strdup(arena, "self");

    /* fn clone(self) -> Self { ... } */
    Stmt *fn_stmt = new_stmt(arena, STMT_FN, loc);
    fn_stmt->data.fn_stmt.name = arena_strdup(arena, "clone");
    fn_stmt->data.fn_stmt.params = params;
    fn_stmt->data.fn_stmt.param_count = 1;
    fn_stmt->data.fn_stmt.ret_type = NULL; /* Self — type checker will handle */
    fn_stmt->data.fn_stmt.body = body_block;
    fn_stmt->data.fn_stmt.is_pub = false;
    fn_stmt->data.fn_stmt.is_async = false;
    fn_stmt->data.fn_stmt.is_extern = false;
    fn_stmt->data.fn_stmt.generic_params = NULL;
    fn_stmt->data.fn_stmt.generic_count = 0;

    /* ImplItem */
    ImplItem *items = arena_alloc(arena, sizeof(ImplItem));
    memset(items, 0, sizeof(ImplItem));
    items[0].name = arena_strdup(arena, "clone");
    items[0].fn_def = fn_stmt;

    /* struct type reference */
    Type *target_type = arena_alloc(arena, sizeof(Type));
    memset(target_type, 0, sizeof(Type));
    target_type->kind = TY_STRUCT;
    target_type->name = arena_strdup(arena, struct_name);

    /* impl Clone for StructName { ... } */
    Stmt *impl_stmt = new_stmt(arena, STMT_IMPL, loc);
    impl_stmt->data.impl_stmt.target_type = target_type;
    impl_stmt->data.impl_stmt.trait_name = arena_strdup(arena, "Clone");
    impl_stmt->data.impl_stmt.items = items;
    impl_stmt->data.impl_stmt.item_count = 1;

    return impl_stmt;
}

/*=== Main expansion entry point ===*/

static int expand_module_items(Module *mod, Arena *arena) {
    int errors = 0;
    int item_count = mod->item_count;
    Stmt **items = mod->items;

    /*=== Phase 1: Collect macro definitions and build new items array ===*/
    int macro_cap = 4, macro_count = 0;
    Stmt **macros = arena_alloc(arena, sizeof(Stmt*) * macro_cap);

    int new_cap = item_count + 32; /* extra room for derive expansions */
    int new_count = 0;
    Stmt **new_items = arena_alloc(arena, sizeof(Stmt*) * new_cap);

    for (int i = 0; i < item_count; i++) {
        Stmt *item = items[i];
        if (!item) continue;

        if (item->base.kind == STMT_MACRO) {
            /* Collect macro definition */
            if (macro_count >= macro_cap) {
                macro_cap *= 2;
                Stmt **nm = arena_alloc(arena, sizeof(Stmt*) * macro_cap);
                memcpy(nm, macros, sizeof(Stmt*) * macro_count);
                macros = nm;
            }
            macros[macro_count++] = item;
            /* Don't add macro def to new_items — it's expanded, not runtime code */
        } else {
            /* Keep this item */
            if (new_count >= new_cap) {
                new_cap *= 2;
                Stmt **ni = arena_alloc(arena, sizeof(Stmt*) * new_cap);
                memcpy(ni, new_items, sizeof(Stmt*) * new_count);
                new_items = ni;
            }
            new_items[new_count++] = item;
        }
    }

    /*=== Phase 2: Generate @derive impl blocks ===*/
    for (int i = 0; i < new_count; i++) {
        Stmt *item = new_items[i];
        if (!item) continue;

        if (item->base.kind == STMT_STRUCT && item->data.struct_stmt.derive_count > 0) {
            for (int d = 0; d < item->data.struct_stmt.derive_count; d++) {
                const char *trait = item->data.struct_stmt.derive_traits[d];

                if (strcmp(trait, "Debug") == 0) {
                    Stmt *impl = generate_derive_debug(item, arena);
                    if (impl) {
                        if (new_count >= new_cap) {
                            new_cap *= 2;
                            Stmt **ni = arena_alloc(arena, sizeof(Stmt*) * new_cap);
                            memcpy(ni, new_items, sizeof(Stmt*) * new_count);
                            new_items = ni;
                        }
                        new_items[new_count++] = impl;
                    }
                } else if (strcmp(trait, "Clone") == 0) {
                    Stmt *impl = generate_derive_clone(item, arena);
                    if (impl) {
                        if (new_count >= new_cap) {
                            new_cap *= 2;
                            Stmt **ni = arena_alloc(arena, sizeof(Stmt*) * new_cap);
                            memcpy(ni, new_items, sizeof(Stmt*) * new_count);
                            new_items = ni;
                        }
                        new_items[new_count++] = impl;
                    }
                } else {
                    rune_error(item->base.loc, "unsupported @derive trait: '%s'", trait);
                    errors++;
                }
            }
            /* Clear derive info — it's been processed */
            item->data.struct_stmt.derive_traits = NULL;
            item->data.struct_stmt.derive_count = 0;
        }

        if (item->base.kind == STMT_ENUM && item->data.enum_stmt.variant_count > 0) {
            /* Enums don't have derive_traits in the current AST — skip for now */
            /* TODO: add derive support for enums */
        }
    }

    /*=== Phase 3: Walk all statements and expand macro invocations ===*/
    for (int i = 0; i < new_count; i++) {
        errors += walk_stmt_expand(new_items[i], macros, macro_count, arena);
    }

    /*=== Phase 4: Update module items ===*/
    mod->items = new_items;
    mod->item_count = new_count;

    return errors;
}

/*=== Public API ===*/

int macro_expand_module(Module *mod, Arena *arena) {
    if (!mod) return 0;
    return expand_module_items(mod, arena);
}
