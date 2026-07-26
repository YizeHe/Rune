/*=== borrowck.c — Borrow checker for the Rune compiler ===
 *
 * Enforces Rust-like borrow rules for &mut T references:
 *
 *   - A variable can have any number of shared (&T) borrows, OR
 *     exactly one mutable (&mut T) borrow, but NOT both at once.
 *   - When a borrow goes out of scope (end of block / last use),
 *     it is released.
 *
 * This is a simplified intra-procedural borrow checker. It tracks
 * borrow state across a function body using a stack of scoped
 * borrow sets.
 */

#include "borrowck.h"
#include "../rune_core.h"
#include "../token.h"
#include <string.h>

/*=== Borrow state ===*/
typedef enum {
    BORROW_NONE   = 0,
    BORROW_SHARED = 1,  /* one or more shared references active */
    BORROW_MUT    = 2,  /* exactly one mutable reference active */
} BorrowState;

#define MAX_VARS 256

typedef struct {
    char       *name;      /* variable name */
    BorrowState state;     /* current borrow state */
    int         shared_count;
    SrcLoc      decl_loc;  /* where variable was declared */
    SrcLoc      borrow_loc;/* where most recent borrow occurred */
} BorrowVar;

typedef struct BorrowScope {
    BorrowVar  vars[MAX_VARS];
    int        var_count;
    int        var_capacity;
    struct BorrowScope *parent;
    /* Track which variables were borrowed in this scope so we can
       release borrows on scope exit */
    char      *scoped_borrows[MAX_VARS];
    int        scoped_count;
} BorrowScope;

/*=== Checker state ===*/
static struct {
    BorrowScope *current_scope;
    int          error_count;
    int          scope_depth;
} bck = {0};

/*=== Scope management ===*/

static BorrowScope *borrowck_alloc_scope(void) {
    BorrowScope *s = calloc(1, sizeof(BorrowScope));
    s->var_capacity = MAX_VARS;
    return s;
}

static void borrowck_free_scope(BorrowScope *s) {
    free(s);
}

static void borrowck_push_scope(void) {
    BorrowScope *s = borrowck_alloc_scope();
    s->parent = bck.current_scope;
    bck.current_scope = s;
    bck.scope_depth++;
}

static void borrowck_pop_scope(void) {
    if (!bck.current_scope) return;

    BorrowScope *s = bck.current_scope;
    BorrowScope *parent = s->parent;

    /* Release all borrows that were taken in this scope */
    for (int i = 0; i < s->scoped_count; i++) {
        const char *name = s->scoped_borrows[i];
        /* Find in parent scope and decrement */
        for (BorrowScope *ps = parent; ps; ps = ps->parent) {
            for (int j = 0; j < ps->var_count; j++) {
                if (strcmp(ps->vars[j].name, name) == 0) {
                    if (ps->vars[j].state == BORROW_SHARED) {
                        ps->vars[j].shared_count--;
                        if (ps->vars[j].shared_count <= 0) {
                            ps->vars[j].state = BORROW_NONE;
                            ps->vars[j].shared_count = 0;
                        }
                    } else if (ps->vars[j].state == BORROW_MUT) {
                        ps->vars[j].state = BORROW_NONE;
                    }
                    break;
                }
            }
        }
    }

    bck.current_scope = parent;
    borrowck_free_scope(s);
    bck.scope_depth--;
}

/*=== Variable tracking ===*/

static BorrowVar *borrowck_find_var(const char *name) {
    for (BorrowScope *s = bck.current_scope; s; s = s->parent) {
        for (int i = 0; i < s->var_count; i++) {
            if (strcmp(s->vars[i].name, name) == 0)
                return &s->vars[i];
        }
    }
    return NULL;
}

static BorrowVar *borrowck_define_var(const char *name, SrcLoc loc) {
    if (!bck.current_scope) return NULL;

    /* Check for redefinition in current scope */
    for (int i = 0; i < bck.current_scope->var_count; i++) {
        if (strcmp(bck.current_scope->vars[i].name, name) == 0) {
            return &bck.current_scope->vars[i]; /* already defined */
        }
    }

    if (bck.current_scope->var_count >= bck.current_scope->var_capacity)
        return NULL;

    int idx = bck.current_scope->var_count++;
    bck.current_scope->vars[idx].name = (char *)name;
    bck.current_scope->vars[idx].state = BORROW_NONE;
    bck.current_scope->vars[idx].shared_count = 0;
    bck.current_scope->vars[idx].decl_loc = loc;
    bck.current_scope->vars[idx].borrow_loc = LOC_NONE;
    return &bck.current_scope->vars[idx];
}

/* Record that a borrow was taken in the current scope */
static void record_scoped_borrow(const char *name) {
    if (!bck.current_scope) return;
    if (bck.current_scope->scoped_count >= MAX_VARS) return;
    /* Avoid duplicates */
    for (int i = 0; i < bck.current_scope->scoped_count; i++) {
        if (strcmp(bck.current_scope->scoped_borrows[i], name) == 0)
            return;
    }
    bck.current_scope->scoped_borrows[bck.current_scope->scoped_count++] = (char *)name;
}

/*=== Borrow checking ===*/

/* Check if we can take a shared borrow of 'name' */
static bool can_shared_borrow(const char *name, SrcLoc loc) {
    BorrowVar *v = borrowck_find_var(name);
    if (!v) return true; /* unknown variable, not our concern */

    if (v->state == BORROW_MUT) {
        rune_error(loc,
            "cannot borrow '%s' as immutable because it is already borrowed as mutable",
            name);
        rune_note(v->borrow_loc,
            "mutable borrow of '%s' occurs here", name);
        bck.error_count++;
        return false;
    }
    return true;
}

/* Check if we can take a mutable borrow of 'name' */
static bool can_mut_borrow(const char *name, SrcLoc loc) {
    BorrowVar *v = borrowck_find_var(name);
    if (!v) return true; /* unknown variable, not our concern */

    if (v->state == BORROW_MUT) {
        rune_error(loc,
            "cannot borrow '%s' as mutable more than once at a time",
            name);
        rune_note(v->borrow_loc,
            "first mutable borrow of '%s' occurs here", name);
        bck.error_count++;
        return false;
    }

    if (v->state == BORROW_SHARED && v->shared_count > 0) {
        rune_error(loc,
            "cannot borrow '%s' as mutable because it is also borrowed as immutable",
            name);
        rune_note(v->borrow_loc,
            "immutable borrow of '%s' occurs here", name);
        bck.error_count++;
        return false;
    }

    return true;
}

/* Take a shared borrow */
static void take_shared_borrow(const char *name, SrcLoc loc) {
    BorrowVar *v = borrowck_find_var(name);
    if (!v) {
        v = borrowck_define_var(name, loc);
        if (!v) return;
    }

    v->state = BORROW_SHARED;
    v->shared_count++;
    v->borrow_loc = loc;
    record_scoped_borrow(name);
}

/* Take a mutable borrow */
static void take_mut_borrow(const char *name, SrcLoc loc) {
    BorrowVar *v = borrowck_find_var(name);
    if (!v) {
        v = borrowck_define_var(name, loc);
        if (!v) return;
    }

    v->state = BORROW_MUT;
    v->borrow_loc = loc;
    record_scoped_borrow(name);
}

/*=== Expression and statement walkers ===*/

static void borrowck_expr(Expr *e);
static void borrowck_stmt(Stmt *s);

/* Extract the identifier name being borrowed from a unary & or &mut expression */
static bool is_borrow_of_variable(Expr *e, const char **out_name, bool *out_is_mut) {
    if (!e || e->base.kind != EXPR_UNARY) return false;

    TokenKind op = e->data.unary_expr.op;
    if (op != OP_BIT_AND) return false;

    Expr *operand = e->data.unary_expr.operand;
    if (!operand) return false;

    /* Check if the operand also has a &mut marker */
    /* In Rune AST: &mut x is represented as &(x) with the type being TY_MUT_REF */
    /* We check resolved_type to determine if it's mutable */
    Type *result_type = e->base.resolved_type;
    *out_is_mut = (result_type && result_type->kind == TY_MUT_REF);

    if (operand->base.kind == EXPR_IDENT) {
        *out_name = operand->data.ident_expr.name;
        return true;
    }

    return false;
}

static void borrowck_expr(Expr *e) {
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
    case EXPR_MEMBER:
        break;

    case EXPR_IDENT:
        /* Variable use — verify no mutable borrow conflict on read */
        /* (Reading through a shared borrow is fine) */
        break;

    case EXPR_UNARY: {
        const char *borrowed_name = NULL;
        bool is_mut = false;

        if (is_borrow_of_variable(e, &borrowed_name, &is_mut)) {
            if (is_mut) {
                if (can_mut_borrow(borrowed_name, loc)) {
                    take_mut_borrow(borrowed_name, loc);
                }
            } else {
                if (can_shared_borrow(borrowed_name, loc)) {
                    take_shared_borrow(borrowed_name, loc);
                }
            }
        } else {
            /* Regular unary (deref, negate, etc.) */
            borrowck_expr(e->data.unary_expr.operand);
        }
        break;
    }

    case EXPR_BINARY: {
        Expr *left = e->data.binary_expr.left;
        Expr *right = e->data.binary_expr.right;
        TokenKind op = e->data.binary_expr.op;

        if (op == OP_EQ) {
            /* Assignment: `x = value` — check that x is not borrowed */
            if (left && left->base.kind == EXPR_IDENT) {
                const char *name = left->data.ident_expr.name;
                BorrowVar *v = borrowck_find_var(name);
                if (v && (v->state == BORROW_SHARED || v->state == BORROW_MUT)) {
                    rune_error(loc,
                        "cannot assign to '%s' because it is borrowed",
                        name);
                    rune_note(v->borrow_loc,
                        "borrow of '%s' occurs here", name);
                    bck.error_count++;
                }
            }
            /* Check if assigning a borrow to a let variable:
               `let r = &x;` — the let statement handles the borrow tracking,
               but the &x in the initializer is caught by EXPR_UNARY above. */
            borrowck_expr(left);
            borrowck_expr(right);
        } else if (op == OP_PLUS_EQ || op == OP_MINUS_EQ ||
                   op == OP_STAR_EQ || op == OP_SLASH_EQ) {
            /* Compound assignment: also a mutation */
            if (left && left->base.kind == EXPR_IDENT) {
                const char *name = left->data.ident_expr.name;
                BorrowVar *v = borrowck_find_var(name);
                if (v && v->state != BORROW_NONE) {
                    rune_error(loc,
                        "cannot mutate '%s' because it is borrowed",
                        name);
                    rune_note(v->borrow_loc,
                        "borrow of '%s' occurs here", name);
                    bck.error_count++;
                }
            }
            borrowck_expr(left);
            borrowck_expr(right);
        } else {
            borrowck_expr(left);
            borrowck_expr(right);
        }
        break;
    }

    case EXPR_CALL: {
        for (int i = 0; i < e->data.call_expr.arg_count; i++) {
            /* Check for &x and &mut x in call arguments */
            borrowck_expr(e->data.call_expr.args[i]);
        }
        borrowck_expr(e->data.call_expr.callee);
        break;
    }

    case EXPR_DOT:
        borrowck_expr(e->data.dot_expr.object);
        break;

    case EXPR_INDEX:
        borrowck_expr(e->data.index_expr.object);
        borrowck_expr(e->data.index_expr.index);
        break;

    case EXPR_IF:
        borrowck_expr(e->data.if_expr.cond);
        borrowck_expr(e->data.if_expr.then_expr);
        if (e->data.if_expr.else_expr)
            borrowck_expr(e->data.if_expr.else_expr);
        break;

    case EXPR_BLOCK:
        borrowck_push_scope();
        for (int i = 0; i < e->data.block_expr.count; i++) {
            borrowck_stmt(e->data.block_expr.stmts[i]);
        }
        if (e->data.block_expr.final_expr)
            borrowck_expr(e->data.block_expr.final_expr);
        borrowck_pop_scope();
        break;

    case EXPR_LAMBDA:
        /* Lambda — push scope for params, check body */
        borrowck_push_scope();
        for (int i = 0; i < e->data.lambda_expr.param_count; i++) {
            borrowck_define_var(e->data.lambda_expr.params[i].name,
                                e->data.lambda_expr.params[i].type->loc);
        }
        borrowck_expr(e->data.lambda_expr.body);
        borrowck_pop_scope();
        break;

    case EXPR_NEW:
        for (int i = 0; i < e->data.new_expr.arg_count; i++)
            borrowck_expr(e->data.new_expr.args[i]);
        break;

    case EXPR_CAST:
        borrowck_expr(e->data.cast_expr.expr);
        break;

    case EXPR_ARRAY_LIT:
        for (int i = 0; i < e->data.array_lit.count; i++)
            borrowck_expr(e->data.array_lit.elements[i]);
        break;

    case EXPR_MAP_LIT:
        for (int i = 0; i < e->data.map_lit.count; i++) {
            borrowck_expr(e->data.map_lit.keys[i]);
            borrowck_expr(e->data.map_lit.vals[i]);
        }
        break;

    case EXPR_STRUCT_LIT:
        for (int i = 0; i < e->data.struct_lit.field_count; i++)
            borrowck_expr(e->data.struct_lit.field_vals[i]);
        break;

    case EXPR_ENUM_VARIANT:
        for (int i = 0; i < e->data.enum_variant.arg_count; i++)
            borrowck_expr(e->data.enum_variant.args[i]);
        break;

    case EXPR_RANGE:
        borrowck_expr(e->data.range_expr.start);
        if (e->data.range_expr.end)
            borrowck_expr(e->data.range_expr.end);
        break;

    case EXPR_QUESTION:
        borrowck_expr(e->data.question_expr.inner);
        break;

    case EXPR_AS:
        borrowck_expr(e->data.as_expr.expr);
        break;

    case EXPR_IS:
        borrowck_expr(e->data.is_expr.expr);
        break;

    case EXPR_MATCH:
        break;

    default:
        break;
    }
}

static void borrowck_stmt(Stmt *s) {
    if (!s) return;

    AstKind kind = s->base.kind;
    SrcLoc loc = s->base.loc;

    switch (kind) {
    case STMT_LET: {
        const char *name = s->data.let_stmt.name;
        Expr *init = s->data.let_stmt.init;

        /* Define the variable */
        borrowck_define_var(name, loc);

        /* Check initializer for borrows */
        if (init) {
            /* Check for `let r = &x;` — the &x is checked by EXPR_UNARY */
            borrowck_expr(init);

            /* If init is a borrow expression `&x`, we want the borrow of x
               to be attributed to the let variable's scope.
               The EXPR_UNARY handler already records the borrow.
               But we should also update the borrow reference to point
               to this let's name for better diagnostics. */
        }
        break;
    }

    case STMT_EXPR:
        borrowck_expr(s->data.expr_stmt.expr);
        break;

    case STMT_RETURN:
        if (s->data.return_stmt.value)
            borrowck_expr(s->data.return_stmt.value);
        break;

    case STMT_IF:
        borrowck_expr(s->data.if_stmt.cond);
        borrowck_push_scope();
        borrowck_stmt(s->data.if_stmt.then_block);
        borrowck_pop_scope();
        if (s->data.if_stmt.else_block) {
            borrowck_push_scope();
            borrowck_stmt(s->data.if_stmt.else_block);
            borrowck_pop_scope();
        }
        break;

    case STMT_WHILE:
        borrowck_expr(s->data.while_stmt.cond);
        borrowck_push_scope();
        borrowck_stmt(s->data.while_stmt.body);
        borrowck_pop_scope();
        break;

    case STMT_FOR:
        borrowck_expr(s->data.for_stmt.iter);
        borrowck_push_scope();
        borrowck_define_var(s->data.for_stmt.var, loc);
        borrowck_stmt(s->data.for_stmt.body);
        borrowck_pop_scope();
        break;

    case STMT_MATCH: {
        borrowck_expr(s->data.match_stmt.target);
        for (int i = 0; i < s->data.match_stmt.arm_count; i++) {
            borrowck_push_scope();
            if (s->data.match_stmt.arms[i].guard)
                borrowck_expr(s->data.match_stmt.arms[i].guard);
            borrowck_stmt(s->data.match_stmt.arms[i].body);
            borrowck_pop_scope();
        }
        break;
    }

    case STMT_BLOCK:
        borrowck_push_scope();
        for (int i = 0; i < s->data.block_stmt.count; i++)
            borrowck_stmt(s->data.block_stmt.stmts[i]);
        borrowck_pop_scope();
        break;

    case STMT_ZONE:
    case STMT_RESOURCE_ZONE:
    case STMT_TRIVIAL_ZONE:
        borrowck_push_scope();
        if (s->data.zone_stmt.name)
            borrowck_define_var(s->data.zone_stmt.name, loc);
        borrowck_stmt(s->data.zone_stmt.body);
        borrowck_pop_scope();
        break;

    case STMT_SPAWN:
        borrowck_expr(s->data.spawn_stmt.call);
        break;

    case STMT_SELECT:
        for (int i = 0; i < s->data.select_stmt.count; i++) {
            borrowck_push_scope();
            if (s->data.select_stmt.arms[i].channel_expr)
                borrowck_expr(s->data.select_stmt.arms[i].channel_expr);
            if (s->data.select_stmt.arms[i].bind_name)
                borrowck_define_var(s->data.select_stmt.arms[i].bind_name, loc);
            borrowck_stmt(s->data.select_stmt.arms[i].body);
            borrowck_pop_scope();
        }
        break;

    case STMT_IMPORT:
    case STMT_STRUCT:
    case STMT_ENUM:
    case STMT_TRAIT:
        break;

    case STMT_IMPL:
        for (int i = 0; i < s->data.impl_stmt.item_count; i++) {
            Stmt *impl_item = s->data.impl_stmt.items[i].fn_def;
            if (impl_item) borrowck_stmt(impl_item);
        }
        break;

    case STMT_FN: {
        /* Check function body with a fresh borrow scope */
        if (!s->data.fn_stmt.body) break;

        borrowck_push_scope();

        /* Define parameters */
        for (int i = 0; i < s->data.fn_stmt.param_count; i++) {
            SrcLoc ploc = s->data.fn_stmt.params[i].type ? s->data.fn_stmt.params[i].type->loc : s->base.loc;
            borrowck_define_var(s->data.fn_stmt.params[i].name, ploc);
        }

        borrowck_stmt(s->data.fn_stmt.body);
        borrowck_pop_scope();
        break;
    }

    case STMT_EXTERN_BLOCK:
        for (int i = 0; i < s->data.extern_block.count; i++)
            borrowck_stmt(s->data.extern_block.decls[i]);
        break;

    case STMT_MACRO:
    case STMT_DERIVE:
        break;

    case STMT_TRY:
        borrowck_push_scope();
        borrowck_stmt(s->data.try_stmt.body);
        borrowck_pop_scope();
        for (int i = 0; i < s->data.try_stmt.catch_count; i++) {
            borrowck_push_scope();
            if (s->data.try_stmt.catches[i].bind_name)
                borrowck_define_var(s->data.try_stmt.catches[i].bind_name, loc);
            borrowck_stmt(s->data.try_stmt.catches[i].body);
            borrowck_pop_scope();
        }
        break;

    default:
        break;
    }
}

/*=== Module entry point ===*/

int borrowck_module(Module *mod) {
    if (!mod) return 0;

    memset(&bck, 0, sizeof(bck));

    borrowck_push_scope(); /* module scope */

    for (int i = 0; i < mod->item_count; i++) {
        Stmt *item = mod->items[i];
        if (!item) continue;

        AstKind kind = item->base.kind;

        switch (kind) {
        case STMT_FN:
        case STMT_IMPL:
        case STMT_ZONE:
        case STMT_RESOURCE_ZONE:
        case STMT_TRIVIAL_ZONE:
            borrowck_stmt(item);
            break;

        default:
            break;
        }
    }

    borrowck_pop_scope(); /* module scope */
    return bck.error_count;
}
