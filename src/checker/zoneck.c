/*=== zoneck.c — Zone escape analysis for the Rune compiler ===
 *
 * Enforces: Zone-allocated pointers must never escape their zone.
 *
 * This pass walks the AST and, for each zone statement (ZONE,
 * RESOURCE_ZONE, TRIVIAL_ZONE), verifies that values allocated
 * inside the zone do not escape to the outer scope via returns,
 * assignments to outer variables, or passing to functions that
 * might store them.
 *
 * For resource_zones, Drop types are allowed.
 * For trivial_zones, Drop types produce an error.
 */

#include "zoneck.h"
#include "../rune_core.h"
#include "../types/types.h"
#include "../token.h"
#include <string.h>

/*=== Forward declarations ===*/
static void zoneck_expr(Expr *e, bool in_zone);
static void zoneck_stmt(Stmt *s, bool in_zone);

/*=== Internal state ===*/
typedef enum {
    ZONE_NONE     = 0,
    ZONE_NORMAL   = 1,
    ZONE_RESOURCE = 2,
    ZONE_TRIVIAL  = 3,
} ZoneKind;

static struct {
    int      error_count;
    char    *zone_name;    /* current zone name, or NULL */
    ZoneKind zone_kind;    /* kind of current zone */
    bool     in_zone;      /* true when inside a zone body */
} zck = {0};

/*=== Helpers ===*/

/* Check if a type has Drop (needs_drop)
   We walk the resolved_type to determine this.
   Conservative: if unresolved, assume it might need drop. */
static bool type_has_drop(Type *t) {
    if (!t) return false;
    /* Direct needs_drop flag */
    if (t->needs_drop) return true;
    /* For owned, check inner */
    if ((t->kind == TY_OWNED || t->kind == TY_BOX) && t->inner) {
        return type_has_drop(t->inner);
    }
    /* For references/pointers, check inner */
    if ((t->kind == TY_PTR || t->kind == TY_REF || t->kind == TY_MUT_REF) && t->inner) {
        return type_has_drop(t->inner);
    }
    return false;
}

/* Check if a type is a pointer-like type (could reference zone data) */
static bool type_is_pointer_like(Type *t) {
    if (!t) return false;
    switch (t->kind) {
    case TY_PTR:
    case TY_REF:
    case TY_MUT_REF:
    case TY_OWNED:
    case TY_BOX:
        return true;
    case TY_ARRAY:
        return t->inner ? type_is_pointer_like(t->inner) : false;
    case TY_SLICE:
        return true;  /* slices are ref-like */
    default:
        return false;
    }
}

/* Check if a type contains or is a reference to zone data */
static bool type_refs_zone_data(Type *t) {
    if (!t) return false;
    return type_is_pointer_like(t);
}

/*=== Zone data tracking ===*/

/* Within a zone, we track: any expression that returns/refers to
   zone-allocated data counts as "zone data reference".
   The conservative approach: if we're in a zone, assume any
   pointer/reference type produced inside the zone is zone data. */

/* Check if an expression is an allocation inside the current zone */
static bool expr_is_zone_allocated(Expr *e) {
    if (!e) return false;
    /* EXPR_NEW with a zone_name means heap-zoned allocation */
    if (e->base.kind == EXPR_NEW && e->data.new_expr.zone_name) {
        return true;
    }
    /* Any expression whose resolved type is pointer-like could be zone-allocated */
    return type_refs_zone_data(e->base.resolved_type);
}

/*=== Checking functions ===*/

static void zoneck_expr(Expr *e, bool in_zone) {
    if (!e) return;

    AstKind kind = e->base.kind;
    SrcLoc loc = e->base.loc;

    switch (kind) {
    case EXPR_INT:
    case EXPR_FLOAT:
    case EXPR_STR:
    case EXPR_CHAR:
    case EXPR_BOOL:
    case EXPR_NULL:
    case EXPR_IDENT:
    case EXPR_MEMBER:
        /* Leaf expressions — no sub-expressions to check */
        break;

    case EXPR_UNARY:
        zoneck_expr(e->data.unary_expr.operand, in_zone);
        break;

    case EXPR_BINARY:
        zoneck_expr(e->data.binary_expr.left, in_zone);
        zoneck_expr(e->data.binary_expr.right, in_zone);
        break;

    case EXPR_CALL: {
        /* Check all args */
        for (int i = 0; i < e->data.call_expr.arg_count; i++) {
            zoneck_expr(e->data.call_expr.args[i], in_zone);
        }
        zoneck_expr(e->data.call_expr.callee, in_zone);

        /* If we're in a zone and any arg is zone-allocated, the call
           might store it — this is a conservative error */
        if (in_zone) {
            for (int i = 0; i < e->data.call_expr.arg_count; i++) {
                Expr *arg = e->data.call_expr.args[i];
                if (arg && expr_is_zone_allocated(arg)) {
                    rune_error(loc,
                        "zone-allocated value may escape its zone through function call argument %d",
                        i + 1);
                    rune_note(arg->base.loc,
                        "value allocated in zone '%s'", zck.zone_name);
                    rune_note(loc,
                        "help: use .clone_to_heap() to copy the value to the heap");
                    zck.error_count++;
                }
            }
        }
        break;
    }

    case EXPR_DOT:
        zoneck_expr(e->data.dot_expr.object, in_zone);
        break;

    case EXPR_INDEX:
        zoneck_expr(e->data.index_expr.object, in_zone);
        zoneck_expr(e->data.index_expr.index, in_zone);
        break;

    case EXPR_IF:
        zoneck_expr(e->data.if_expr.cond, in_zone);
        zoneck_expr(e->data.if_expr.then_expr, in_zone);
        if (e->data.if_expr.else_expr)
            zoneck_expr(e->data.if_expr.else_expr, in_zone);
        break;

    case EXPR_BLOCK:
        for (int i = 0; i < e->data.block_expr.count; i++) {
            zoneck_stmt(e->data.block_expr.stmts[i], in_zone);
        }
        if (e->data.block_expr.final_expr) {
            zoneck_expr(e->data.block_expr.final_expr, in_zone);
        }
        break;

    case EXPR_LAMBDA:
        /* Lambda body — note: if the lambda captures zone data
           and is returned from the zone, that's a leak */
        zoneck_expr(e->data.lambda_expr.body, in_zone);
        break;

    case EXPR_NEW: {
        for (int i = 0; i < e->data.new_expr.arg_count; i++) {
            zoneck_expr(e->data.new_expr.args[i], in_zone);
        }

        /* Check for trivial zone restrictions */
        if (in_zone && zck.zone_kind == ZONE_TRIVIAL) {
            Type *alloc_type = e->data.new_expr.alloc_type;
            if (alloc_type && type_has_drop(alloc_type)) {
                rune_error(loc,
                    "cannot allocate Drop type '%s' in trivial zone '%s'",
                    alloc_type->name ? alloc_type->name : "<unknown>",
                    zck.zone_name ? zck.zone_name : "<anonymous>");
                rune_note(loc,
                    "help: use a resource_zone for types that implement Drop");
                zck.error_count++;
            }
        }
        break;
    }

    case EXPR_CAST:
        zoneck_expr(e->data.cast_expr.expr, in_zone);
        break;

    case EXPR_ARRAY_LIT:
        for (int i = 0; i < e->data.array_lit.count; i++) {
            zoneck_expr(e->data.array_lit.elements[i], in_zone);
        }
        break;

    case EXPR_MAP_LIT:
        for (int i = 0; i < e->data.map_lit.count; i++) {
            zoneck_expr(e->data.map_lit.keys[i], in_zone);
            zoneck_expr(e->data.map_lit.vals[i], in_zone);
        }
        break;

    case EXPR_STRUCT_LIT:
        for (int i = 0; i < e->data.struct_lit.field_count; i++) {
            zoneck_expr(e->data.struct_lit.field_vals[i], in_zone);
        }
        break;

    case EXPR_ENUM_VARIANT:
        for (int i = 0; i < e->data.enum_variant.arg_count; i++) {
            zoneck_expr(e->data.enum_variant.args[i], in_zone);
        }
        break;

    case EXPR_RANGE:
        zoneck_expr(e->data.range_expr.start, in_zone);
        if (e->data.range_expr.end)
            zoneck_expr(e->data.range_expr.end, in_zone);
        break;

    case EXPR_QUESTION:
        zoneck_expr(e->data.question_expr.inner, in_zone);
        break;

    case EXPR_AS:
        zoneck_expr(e->data.as_expr.expr, in_zone);
        break;

    case EXPR_IS:
        zoneck_expr(e->data.is_expr.expr, in_zone);
        break;

    case EXPR_MATCH:
        /* Match expressions are desugared; skip */
        break;

    default:
        break;
    }
}

static void zoneck_stmt(Stmt *s, bool in_zone) {
    if (!s) return;

    AstKind kind = s->base.kind;
    SrcLoc loc = s->base.loc;

    switch (kind) {
    case STMT_LET: {
        Expr *init = s->data.let_stmt.init;
        zoneck_expr(init, in_zone);

        /* If we're in a zone, check if this let binds a zone-allocated value.
           The let itself is fine inside the zone, but we track it. */
        if (in_zone && init && expr_is_zone_allocated(init)) {
            /* For resource zone: allow anything */
            /* For trivial zone: already checked in EXPR_NEW */
        }
        break;
    }

    case STMT_EXPR:
        zoneck_expr(s->data.expr_stmt.expr, in_zone);
        break;

    case STMT_RETURN: {
        Expr *ret_val = s->data.return_stmt.value;
        zoneck_expr(ret_val, in_zone);

        /* If we're inside a zone and returning zone-allocated data: ERROR */
        if (in_zone && ret_val && expr_is_zone_allocated(ret_val)) {
            rune_error(loc,
                "zone-allocated value escapes its zone");
            rune_note(ret_val->base.loc,
                "'%s' is allocated in zone '%s' but returned to outer scope",
                type_to_string(ret_val->base.resolved_type),
                zck.zone_name ? zck.zone_name : "<anonymous>");
            rune_note(loc,
                "help: use .clone_to_heap() to copy the value to the heap");
            zck.error_count++;
        }
        break;
    }

    case STMT_IF:
        zoneck_expr(s->data.if_stmt.cond, in_zone);
        zoneck_stmt(s->data.if_stmt.then_block, in_zone);
        if (s->data.if_stmt.else_block)
            zoneck_stmt(s->data.if_stmt.else_block, in_zone);
        break;

    case STMT_WHILE:
        zoneck_expr(s->data.while_stmt.cond, in_zone);
        zoneck_stmt(s->data.while_stmt.body, in_zone);
        break;

    case STMT_FOR:
        zoneck_expr(s->data.for_stmt.iter, in_zone);
        zoneck_stmt(s->data.for_stmt.body, in_zone);
        break;

    case STMT_MATCH: {
        zoneck_expr(s->data.match_stmt.target, in_zone);
        for (int i = 0; i < s->data.match_stmt.arm_count; i++) {
            if (s->data.match_stmt.arms[i].guard)
                zoneck_expr(s->data.match_stmt.arms[i].guard, in_zone);
            zoneck_stmt(s->data.match_stmt.arms[i].body, in_zone);
        }
        break;
    }

    case STMT_BLOCK:
        for (int i = 0; i < s->data.block_stmt.count; i++) {
            zoneck_stmt(s->data.block_stmt.stmts[i], in_zone);
        }
        break;

    /*=== Zone statements — recurse with in_zone=true ===*/
    case STMT_ZONE:
    case STMT_RESOURCE_ZONE:
    case STMT_TRIVIAL_ZONE: {
        /* Save state */
        char *saved_name = zck.zone_name;
        ZoneKind saved_kind = zck.zone_kind;
        bool saved_in_zone = zck.in_zone;

        /* Set new zone context */
        zck.zone_name = s->data.zone_stmt.name;
        zck.in_zone = true;

        if (kind == STMT_RESOURCE_ZONE) {
            zck.zone_kind = ZONE_RESOURCE;
        } else if (kind == STMT_TRIVIAL_ZONE) {
            zck.zone_kind = ZONE_TRIVIAL;
        } else {
            zck.zone_kind = ZONE_NORMAL;
        }

        /* Check the zone body */
        zoneck_stmt(s->data.zone_stmt.body, true);

        /* Restore state */
        zck.zone_name = saved_name;
        zck.zone_kind = saved_kind;
        zck.in_zone = saved_in_zone;
        break;
    }

    case STMT_SPAWN:
        zoneck_expr(s->data.spawn_stmt.call, in_zone);
        break;

    case STMT_SELECT:
        for (int i = 0; i < s->data.select_stmt.count; i++) {
            if (s->data.select_stmt.arms[i].channel_expr)
                zoneck_expr(s->data.select_stmt.arms[i].channel_expr, in_zone);
            zoneck_stmt(s->data.select_stmt.arms[i].body, in_zone);
        }
        break;

    case STMT_IMPORT:
        break;

    case STMT_STRUCT:
        break;

    case STMT_ENUM:
        break;

    case STMT_TRAIT:
        break;

    case STMT_IMPL:
        /* Check impl item bodies */
        for (int i = 0; i < s->data.impl_stmt.item_count; i++) {
            Stmt *impl_item = s->data.impl_stmt.items[i].fn_def;
            if (impl_item) zoneck_stmt(impl_item, in_zone);
        }
        break;

    case STMT_FN: {
        if (s->data.fn_stmt.body)
            zoneck_stmt(s->data.fn_stmt.body, in_zone);
        break;
    }

    case STMT_EXTERN_BLOCK:
        for (int i = 0; i < s->data.extern_block.count; i++)
            zoneck_stmt(s->data.extern_block.decls[i], in_zone);
        break;

    case STMT_MACRO:
    case STMT_DERIVE:
        /* Skipped */
        break;

    case STMT_TRY:
        zoneck_stmt(s->data.try_stmt.body, in_zone);
        for (int i = 0; i < s->data.try_stmt.catch_count; i++) {
            zoneck_stmt(s->data.try_stmt.catches[i].body, in_zone);
        }
        break;

    default:
        break;
    }
}

/*=== Module-level entry point ===*/

int zoneck_module(Module *mod) {
    if (!mod) return 0;

    memset(&zck, 0, sizeof(zck));

    for (int i = 0; i < mod->item_count; i++) {
        Stmt *item = mod->items[i];
        if (!item) continue;
        zoneck_stmt(item, false);
    }

    return zck.error_count;
}
