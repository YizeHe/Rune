/*=== parser.c — Recursive-descent parser for the Rune language ===*/

#include "parser.h"
#include "../lexer/lexer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/*===================================================================
 *  PARSER STRUCT
 *===================================================================*/

typedef struct Parser {
    Lexer    *lexer;
    Arena    *arena;
    Token     cur;
    bool      had_error;
    int       error_count;
    bool      prev_had_newline;  /* newline before current token */
} Parser;

/*===================================================================
 *  FORWARD DECLARATIONS
 *===================================================================*/

static void      advance(Parser *p);
static void      advance_noskip(Parser *p);
static bool      consume(Parser *p, TokenKind k);
static bool      consume_colon(Parser *p);
static bool      expect_consume(Parser *p, TokenKind k, const char *msg);
static void      expect_semi(Parser *p);
static void      sync(Parser *p);

static Stmt     *parse_top_level_item(Parser *p);
static Stmt     *parse_stmt(Parser *p);
static Stmt     *parse_let_stmt(Parser *p);
static Stmt     *parse_return_stmt(Parser *p);
static Stmt     *parse_if_stmt(Parser *p);
static Stmt     *parse_while_stmt(Parser *p);
static Stmt     *parse_for_stmt(Parser *p);
static Stmt     *parse_match_stmt(Parser *p);
static Stmt     *parse_zone_stmt(Parser *p, AstKind kind);
static Stmt     *parse_spawn_stmt(Parser *p);
static Stmt     *parse_select_stmt(Parser *p);
static Stmt     *parse_try_stmt(Parser *p);
static Stmt     *parse_block(Parser *p);
static Stmt     *parse_expr_stmt(Parser *p);
static Stmt     *parse_import_stmt(Parser *p);
static Stmt     *parse_fn_def(Parser *p, bool is_pub, bool extern_only);
static Stmt     *parse_struct_def(Parser *p, Stmt *derive, bool has_repr_c);
static Stmt     *parse_enum_def(Parser *p, Stmt *derive);
static Stmt     *parse_trait_def(Parser *p);
static Stmt     *parse_impl_block(Parser *p);
static Stmt     *parse_extern_block(Parser *p);
static Stmt     *parse_derive_attr(Parser *p);
static Stmt     *parse_macro_def(Parser *p);

/* GLTK compatibility parsing */
static Stmt     *parse_switch_stmt(Parser *p);
static Stmt     *parse_throw_stmt(Parser *p);
static Stmt     *parse_break_stmt(Parser *p);
static Stmt     *parse_continue_stmt(Parser *p);
static Stmt     *parse_gltk_try_stmt(Parser *p);

static Expr     *parse_expr(Parser *p);
static Expr     *parse_precedence(Parser *p, int min_prec);
static Expr     *parse_prefix(Parser *p);
static Expr     *parse_postfix(Parser *p);
static Expr     *parse_atom(Parser *p);

static Type     *parse_type(Parser *p);
static Type     *parse_type_primary(Parser *p);

static Pattern  *parse_pattern(Parser *p);
static Pattern  *parse_or_pattern(Parser *p);
static Pattern  *parse_primary_pattern(Parser *p);

static FnParam  *parse_fn_params(Parser *p, int *out_count);
static Type     *parse_fn_ret_type(Parser *p);

/*===================================================================
 *  NODE ALLOCATION HELPERS
 *===================================================================*/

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

static Pattern *new_pattern(Arena *a, AstKind kind, SrcLoc loc) {
    Pattern *p = arena_alloc(a, sizeof(Pattern));
    memset(p, 0, sizeof(Pattern));
    p->base.kind = kind;
    p->base.loc = loc;
    return p;
}

static Type *new_type(Arena *a, TypeKind kind, SrcLoc loc) {
    Type *t = arena_alloc(a, sizeof(Type));
    memset(t, 0, sizeof(Type));
    t->kind = kind;
    t->loc = loc;
    return t;
}

/*===================================================================
 *  LEXER HELPERS
 *===================================================================*/

static void advance(Parser *p) {
    p->prev_had_newline = false;
    for (;;) {
        Token t = lexer_next(p->lexer);
        if (t.has_newline_before) {
            p->prev_had_newline = true;
        }
        if (t.kind == TK_NEWLINE) {
            p->prev_had_newline = true;
            continue;
        }
        p->cur = t;
        break;
    }
}

static void advance_noskip(Parser *p) {
    p->cur = lexer_next(p->lexer);
}

static bool consume(Parser *p, TokenKind k) {
    if (p->cur.kind == k) { advance(p); return true; }
    return false;
}

static bool consume_colon(Parser *p) {
    return consume(p, OP_COLON);
}

static bool expect_consume(Parser *p, TokenKind k, const char *msg) {
    if (p->cur.kind == k) { advance(p); return true; }
    rune_error(p->cur.loc, "expected %s, got %s", msg, token_kind_name(p->cur.kind));
    p->had_error = true;
    p->error_count++;
    return false;
}

static void expect_semi(Parser *p) {
    if (p->cur.kind == DL_SEMICOLON) { advance(p); return; }
    if (p->cur.kind == DL_COMMA) { advance(p); return; }
    if (p->prev_had_newline) return;
    if (p->cur.kind == DL_RBRACE || p->cur.kind == TK_EOF) return;
    rune_error(p->cur.loc, "expected ';' or newline, got %s", token_kind_name(p->cur.kind));
    p->had_error = true;
    p->error_count++;
}

static void sync(Parser *p) {
    p->had_error = true;
    while (p->cur.kind != TK_EOF) {
        if (p->prev_had_newline) return;
        switch (p->cur.kind) {
        case DL_SEMICOLON: advance(p); return;
        case DL_RBRACE: return;
        case KW_LET: case KW_RETURN: case KW_IF: case KW_WHILE:
        case KW_FOR: case KW_MATCH: case KW_ZONE:
        case KW_RESOURCE_ZONE: case KW_TRIVIAL_ZONE:
        case KW_SPAWN: case KW_SELECT: case KW_TRY:
        case KW_FN: case KW_STRUCT: case KW_ENUM: case KW_TRAIT:
        case KW_IMPL: case KW_EXTERN: case KW_IMPORT: case KW_PUB:
            return;
        default: advance(p); break;
        }
    }
}

/*===================================================================
 *  EXPRESSION PRECEDENCE TABLE
 *===================================================================*/

static int infix_prec(TokenKind k) {
    switch (k) {
        case OP_EQ:         return 1;
        case OP_DOT_DOT:    return 3;
        case OP_OR:         return 4;
        case OP_AND:        return 5;
        case OP_BIT_OR:     return 6;
        case OP_BIT_XOR:    return 7;
        case OP_BIT_AND:    return 8;
        case OP_EQ_EQ: case OP_NE:             return 9;
        case OP_LT:  case OP_LE:
        case OP_GT:  case OP_GE:               return 10;
        case OP_SHL: case OP_SHR:              return 11;
        case OP_PLUS: case OP_MINUS:            return 12;
        case KW_AS:  case KW_IS:               return 13;
        case OP_STAR: case OP_SLASH: case OP_PERCENT: return 14;
        case OP_QUESTION: return 1; /* GLTK ternary: lowest precedence, right-assoc */
        default: return -1;
    }
}

static bool is_right_assoc(int prec) { return prec == 1; }

/*===================================================================
 *  EXPRESSION PARSING
 *===================================================================*/

static Expr *parse_expr(Parser *p) {
    return parse_precedence(p, 0);
}

static Expr *parse_precedence(Parser *p, int min_prec) {
    Expr *left = parse_prefix(p);

    for (;;) {
        if (p->prev_had_newline) break;

        TokenKind op = p->cur.kind;
        int prec = infix_prec(op);

        if (op == OP_QUESTION) {
            /* Ternary: cond ? then_expr : else_expr — handles at any min_prec */
            SrcLoc loc = p->cur.loc;
            advance(p); /* consume '?' */
            Expr *then_expr = parse_expr(p);
            expect_consume(p, OP_COLON, "':' in ternary expression");
            Expr *else_expr = parse_precedence(p, 1); /* right-assoc */
            Expr *tern = new_expr(p->arena, EXPR_IF, loc);
            tern->data.if_expr.cond = left;
            tern->data.if_expr.then_expr = then_expr;
            tern->data.if_expr.else_expr = else_expr;
            left = tern;
            continue;
        }

        if (prec < min_prec) break;

        if (op == KW_AS || op == KW_IS) {
            bool is_as = (op == KW_AS);
            SrcLoc loc = p->cur.loc;
            advance(p);
            Type *ty = parse_type(p);
            Expr *node = new_expr(p->arena, is_as ? EXPR_AS : EXPR_IS, loc);
            if (is_as) {
                node->data.as_expr.expr = left;
                node->data.as_expr.target_type = ty;
            } else {
                node->data.is_expr.expr = left;
                node->data.is_expr.check_type = ty;
            }
            left = node;
            continue;
        }

        /* Standard binary */
        SrcLoc loc = p->cur.loc;
        advance(p);
        int next_min = is_right_assoc(prec) ? prec : prec + 1;
        Expr *right = parse_precedence(p, next_min);
        Expr *bin = new_expr(p->arena, EXPR_BINARY, loc);
        bin->data.binary_expr.op = op;
        bin->data.binary_expr.left = left;
        bin->data.binary_expr.right = right;
        left = bin;
    }
    return left;
}

static Expr *parse_prefix(Parser *p) {
    SrcLoc loc = p->cur.loc;
    TokenKind op = p->cur.kind;

    switch (op) {
    case OP_MINUS:
    case OP_NOT:
    case OP_BIT_NOT:
        advance(p);
        { Expr *e = new_expr(p->arena, EXPR_UNARY, loc);
          e->data.unary_expr.op = op;
          e->data.unary_expr.operand = parse_prefix(p);
          return e; }

    case OP_STAR:
        advance(p);
        { Expr *e = new_expr(p->arena, EXPR_UNARY, loc);
          e->data.unary_expr.op = OP_STAR;
          e->data.unary_expr.operand = parse_prefix(p);
          return e; }

    case OP_BIT_AND:
        advance(p);
        if (consume(p, KW_MUT)) {
            /* &mut expr */
            Expr *e = new_expr(p->arena, EXPR_UNARY, loc);
            /* Use OP_BIT_AND for now; codegen distinguishes & vs &mut via resolved type */
            e->data.unary_expr.op = OP_BIT_AND;
            e->data.unary_expr.operand = parse_prefix(p);
            return e;
        }
        { Expr *e = new_expr(p->arena, EXPR_UNARY, loc);
          e->data.unary_expr.op = OP_BIT_AND;
          e->data.unary_expr.operand = parse_prefix(p);
          return e; }

    default: break;
    }
    return parse_postfix(p);
}

static Expr *parse_postfix(Parser *p) {
    Expr *expr = parse_atom(p);

    for (;;) {
        switch (p->cur.kind) {
        case DL_LPAREN: {
            SrcLoc loc = p->cur.loc;
            advance(p);
            Expr *argbuf[64]; int n = 0;
            if (p->cur.kind != DL_RPAREN) {
                do {
                    if (n >= 64) { rune_error(p->cur.loc, "too many arguments"); break; }
                    argbuf[n++] = parse_expr(p);
                } while (consume(p, DL_COMMA));
            }
            expect_consume(p, DL_RPAREN, "')' after arguments");
            Expr *call = new_expr(p->arena, EXPR_CALL, loc);
            call->data.call_expr.callee = expr;
            call->data.call_expr.arg_count = n;
            if (n > 0) {
                call->data.call_expr.args = arena_alloc(p->arena, sizeof(Expr*) * n);
                memcpy(call->data.call_expr.args, argbuf, sizeof(Expr*) * n);
            }
            expr = call;
            break;
        }
        case OP_DOT: {
            SrcLoc loc = p->cur.loc;
            advance(p);
            if (p->cur.kind != TK_IDENT) {
                rune_error(p->cur.loc, "expected field name after '.', got %s", token_kind_name(p->cur.kind));
                p->had_error = true;
                return expr;
            }
            char *name = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);
            Expr *dot = new_expr(p->arena, EXPR_DOT, loc);
            dot->data.dot_expr.object = expr;
            dot->data.dot_expr.member = name;
            expr = dot;
            break;
        }
        case DL_LBRACKET: {
            SrcLoc loc = p->cur.loc;
            advance(p);
            Expr *idx = parse_expr(p);
            expect_consume(p, DL_RBRACKET, "']' after index");
            Expr *ix = new_expr(p->arena, EXPR_INDEX, loc);
            ix->data.index_expr.object = expr;
            ix->data.index_expr.index = idx;
            expr = ix;
            break;
        }
        case OP_QUESTION: {
            SrcLoc loc = p->cur.loc;
            advance(p);
            Expr *q = new_expr(p->arena, EXPR_QUESTION, loc);
            q->data.question_expr.inner = expr;
            expr = q;
            break;
        }
        default: return expr;
        }
    }
}

static Expr *parse_atom(Parser *p) {
    SrcLoc loc = p->cur.loc;

    switch (p->cur.kind) {
    /* Macro invocation: @macro_name!(args) */
    case DL_AT: {
        advance(p); /* consume '@' */
        if (p->cur.kind != TK_IDENT) {
            rune_error(p->cur.loc, "expected macro name after '@'");
            return NULL;
        }
        char *macro_name = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p);
        /* Expect '!' */
        if (p->cur.kind != OP_NOT) {
            rune_error(p->cur.loc, "expected '!' after macro name in invocation");
            return NULL;
        }
        advance(p);
        /* Parse args in parentheses */
        expect_consume(p, DL_LPAREN, "'(' for macro arguments");
        Expr *argbuf[64]; int n = 0;
        if (p->cur.kind != DL_RPAREN) {
            do {
                if (n >= 64) { rune_error(p->cur.loc, "too many macro arguments"); break; }
                argbuf[n++] = parse_expr(p);
            } while (consume(p, DL_COMMA));
        }
        expect_consume(p, DL_RPAREN, "')' after macro arguments");
        Expr *mi = new_expr(p->arena, EXPR_MACRO_INVOKE, loc);
        mi->data.macro_invoke_expr.name = macro_name;
        mi->data.macro_invoke_expr.arg_count = n;
        if (n > 0) {
            mi->data.macro_invoke_expr.args = arena_alloc(p->arena, sizeof(Expr*) * n);
            memcpy(mi->data.macro_invoke_expr.args, argbuf, sizeof(Expr*) * n);
        }
        return mi;
    }

    /* Literals */
    case TK_INT_LIT: {
        Expr *e = new_expr(p->arena, EXPR_INT, loc);
        e->data.int_expr.val = p->cur.value.int_val;
        advance(p); return e;
    }
    case TK_FLOAT_LIT: {
        Expr *e = new_expr(p->arena, EXPR_FLOAT, loc);
        e->data.float_expr.val = p->cur.value.float_val;
        advance(p); return e;
    }
    case TK_STR_LIT: {
        Expr *e = new_expr(p->arena, EXPR_STR, loc);
        e->data.str_expr.val = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p); return e;
    }
    case TK_CHAR_LIT: {
        Expr *e = new_expr(p->arena, EXPR_CHAR, loc);
        e->data.char_expr.val = p->cur.value.str_val ? p->cur.value.str_val[0] : '\0';
        advance(p); return e;
    }
    case TK_BOOL_LIT:
    case KW_TRUE:
    case KW_FALSE: {
        Expr *e = new_expr(p->arena, EXPR_BOOL, loc);
        bool v = (p->cur.kind == KW_TRUE || (p->cur.kind == TK_BOOL_LIT && p->cur.value.bool_val));
        e->data.bool_expr.val = v;
        advance(p); return e;
    }
    case KW_NULL: {
        Expr *e = new_expr(p->arena, EXPR_NULL, loc);
        advance(p); return e;
    }

    case KW_SELF: {
        Expr *e = new_expr(p->arena, EXPR_IDENT, loc);
        e->data.ident_expr.name = arena_strdup(p->arena, "self");
        advance(p); return e;
    }

    /* Identifier: many possibilities */
    case TK_IDENT: {
        char *name = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p);

        /* "new" expression: `new Type(args)` or `new Type { fields }` */
        if (strcmp(name, "new") == 0) {
            Type *alloc_ty = parse_type(p);
            Expr *argbuf[32]; int n = 0;
            if (p->cur.kind == DL_LPAREN) {
                advance(p);
                if (p->cur.kind != DL_RPAREN) {
                    do {
                        if (n >= 32) break;
                        argbuf[n++] = parse_expr(p);
                    } while (consume(p, DL_COMMA));
                }
                expect_consume(p, DL_RPAREN, "')' after new args");
            }
            Expr *ne = new_expr(p->arena, EXPR_NEW, loc);
            ne->data.new_expr.alloc_type = alloc_ty;
            ne->data.new_expr.arg_count = n;
            if (n > 0) {
                ne->data.new_expr.args = arena_alloc(p->arena, sizeof(Expr*) * n);
                memcpy(ne->data.new_expr.args, argbuf, sizeof(Expr*) * n);
            }
            return ne;
        }

        /* Type::Variant */
        if (p->cur.kind == OP_COLON_COLON) {
            advance(p);
            if (p->cur.kind != TK_IDENT) {
                rune_error(p->cur.loc, "expected variant name after '::'");
                Expr *e = new_expr(p->arena, EXPR_IDENT, loc);
                e->data.ident_expr.name = name;
                return e;
            }
            char *variant = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);

            if (p->cur.kind == DL_LPAREN) {
                advance(p);
                Expr *argbuf[32]; int n = 0;
                if (p->cur.kind != DL_RPAREN) {
                    do {
                        if (n >= 32) break;
                        argbuf[n++] = parse_expr(p);
                    } while (consume(p, DL_COMMA));
                }
                expect_consume(p, DL_RPAREN, "')' after variant args");
                Expr *ev = new_expr(p->arena, EXPR_ENUM_VARIANT, loc);
                ev->data.enum_variant.enum_name = name;
                ev->data.enum_variant.variant = variant;
                ev->data.enum_variant.arg_count = n;
                if (n > 0) {
                    ev->data.enum_variant.args = arena_alloc(p->arena, sizeof(Expr*) * n);
                    memcpy(ev->data.enum_variant.args, argbuf, sizeof(Expr*) * n);
                }
                return ev;
            }

            Expr *ev = new_expr(p->arena, EXPR_ENUM_VARIANT, loc);
            ev->data.enum_variant.enum_name = name;
            ev->data.enum_variant.variant = variant;
            return ev;
        }

        /* Struct literal: Type { field: val, ... } — only if:
           1. No newline before {
           2. Peek shows identifier followed by : or , (struct lit pattern, not a block) */
        if (p->cur.kind == DL_LBRACE && !p->prev_had_newline) {
            Token peek_tok = lexer_peek(p->lexer);
            if (peek_tok.kind == TK_IDENT) {
                Token peek2 = lexer_peek2(p->lexer);
                if (peek2.kind == OP_COLON || peek2.kind == DL_COMMA || peek2.kind == DL_RBRACE) {
                    /* Looks like struct literal */
                    advance(p); /* consume '{' */
                    int fc = 0, fcap = 8;
                    char **fnames = arena_alloc(p->arena, sizeof(char*) * fcap);
                    Expr **fvals  = arena_alloc(p->arena, sizeof(Expr*) * fcap);

                    if (p->cur.kind != DL_RBRACE) {
                        do {
                            if (fc >= fcap) {
                                fcap *= 2;
                                char **nn = arena_alloc(p->arena, sizeof(char*) * fcap);
                                Expr **nv = arena_alloc(p->arena, sizeof(Expr*) * fcap);
                                memcpy(nn, fnames, sizeof(char*) * fc);
                                memcpy(nv, fvals, sizeof(Expr*) * fc);
                                fnames = nn; fvals = nv;
                            }
                            if (p->cur.kind != TK_IDENT) {
                                rune_error(p->cur.loc, "expected field name, got %s", token_kind_name(p->cur.kind));
                                break;
                            }
                            fnames[fc] = arena_strdup(p->arena, p->cur.value.str_val);
                            advance(p);
                            consume_colon(p);
                            fvals[fc] = parse_expr(p);
                            fc++;
                        } while (consume(p, DL_COMMA));
                    }
                    expect_consume(p, DL_RBRACE, "'}' after struct literal");

                    Expr *sl = new_expr(p->arena, EXPR_STRUCT_LIT, loc);
                    sl->data.struct_lit.struct_name = name;
                    sl->data.struct_lit.field_names = fnames;
                    sl->data.struct_lit.field_vals = fvals;
                    sl->data.struct_lit.field_count = fc;
                    return sl;
                }
            }
        }

        /* Plain identifier */
        Expr *e = new_expr(p->arena, EXPR_IDENT, loc);
        e->data.ident_expr.name = name;
        return e;
    }

    /* Group: (expr) */
    case DL_LPAREN: {
        advance(p);
        Expr *inner = parse_expr(p);
        expect_consume(p, DL_RPAREN, "')' after expression");
        return inner;
    }

    /* Block expression or Map literal: { stmt* [expr] } or { key: val, ... } */
    case DL_LBRACE: {
        /* Peek to distinguish map literal { key: val } from block { stmt } */
        Token peek_tok = lexer_peek(p->lexer);
        if (peek_tok.kind == TK_IDENT || peek_tok.kind == TK_STR_LIT) {
            Token peek2 = lexer_peek2(p->lexer);
            if (peek2.kind == OP_COLON || peek2.kind == DL_COMMA) {
                /* Map literal: { key: val, ... } */
                advance(p); /* consume '{' */
                int mc = 0, mcap = 8;
                Expr **keys = arena_alloc(p->arena, sizeof(Expr*) * mcap);
                Expr **vals = arena_alloc(p->arena, sizeof(Expr*) * mcap);

                if (p->cur.kind != DL_RBRACE) {
                    do {
                        if (mc >= mcap) {
                            mcap *= 2;
                            Expr **nk = arena_alloc(p->arena, sizeof(Expr*) * mcap);
                            Expr **nv = arena_alloc(p->arena, sizeof(Expr*) * mcap);
                            memcpy(nk, keys, sizeof(Expr*) * mc);
                            memcpy(nv, vals, sizeof(Expr*) * mc);
                            keys = nk; vals = nv;
                        }
                        /* Key: identifier or string */
                        if (p->cur.kind == TK_IDENT) {
                            keys[mc] = new_expr(p->arena, EXPR_STR, p->cur.loc);
                            keys[mc]->data.str_expr.val = arena_strdup(p->arena, p->cur.value.str_val);
                            advance(p);
                        } else if (p->cur.kind == TK_STR_LIT) {
                            keys[mc] = new_expr(p->arena, EXPR_STR, p->cur.loc);
                            keys[mc]->data.str_expr.val = arena_strdup(p->arena, p->cur.value.str_val);
                            advance(p);
                        } else {
                            rune_error(p->cur.loc, "expected map key, got %s", token_kind_name(p->cur.kind));
                            break;
                        }
                        consume_colon(p);
                        vals[mc] = parse_expr(p);
                        mc++;
                    } while (consume(p, DL_COMMA));
                }
                expect_consume(p, DL_RBRACE, "'}' after map literal");

                Expr *me = new_expr(p->arena, EXPR_MAP_LIT, loc);
                me->data.map_lit.keys = keys;
                me->data.map_lit.vals = vals;
                me->data.map_lit.count = mc;
                return me;
            }
        }
        /* Plain block */
        Stmt *block = parse_block(p);
        Expr *be = new_expr(p->arena, EXPR_BLOCK, loc);
        be->data.block_expr.stmts = block->data.block_stmt.stmts;
        be->data.block_expr.count = block->data.block_stmt.count;
        be->data.block_expr.final_expr = NULL;
        /* Extract trailing expression if last stmt is an expr_stmt */
        if (be->data.block_expr.count > 0) {
            Stmt *last = be->data.block_expr.stmts[be->data.block_expr.count - 1];
            if (last->base.kind == STMT_EXPR) {
                be->data.block_expr.final_expr = last->data.expr_stmt.expr;
                be->data.block_expr.count--;
            }
        }
        return be;
    }

    /* If-expression: if expr { } else { } */
    case KW_IF: {
        advance(p);
        Expr *cond = parse_expr(p);
        Stmt *then_block = parse_block(p);
        Expr *else_expr = NULL;
        if (consume(p, KW_ELSE)) {
            if (p->cur.kind == KW_IF) {
                else_expr = parse_atom(p);
            } else {
                Stmt *eb = parse_block(p);
                else_expr = new_expr(p->arena, EXPR_BLOCK, loc);
                else_expr->data.block_expr.stmts = eb->data.block_stmt.stmts;
                else_expr->data.block_expr.count = eb->data.block_stmt.count;
            }
        }
        Expr *then_expr = new_expr(p->arena, EXPR_BLOCK, loc);
        then_expr->data.block_expr.stmts = then_block->data.block_stmt.stmts;
        then_expr->data.block_expr.count = then_block->data.block_stmt.count;
        Expr *ife = new_expr(p->arena, EXPR_IF, loc);
        ife->data.if_expr.cond = cond;
        ife->data.if_expr.then_expr = then_expr;
        ife->data.if_expr.else_expr = else_expr;
        return ife;
    }

    /* Lambda / closure: |params| expr, move |params| { }, ref |params| { }, copy |params| { } */
    case OP_PIPE:
    case KW_MOVE:
    case KW_REF:
    case KW_COPY: {
        bool is_move = false, is_ref = false, is_copy = false;
        TokenKind start_kind = p->cur.kind;

        if (start_kind == KW_MOVE)   { is_move = true; advance(p); }
        else if (start_kind == KW_REF)  { is_ref = true; advance(p); }
        else if (start_kind == KW_COPY) { is_copy = true; advance(p); }

        if (p->cur.kind != OP_PIPE) {
            rune_error(p->cur.loc, "expected '|' to start lambda params");
            return new_expr(p->arena, EXPR_IDENT, loc);
        }
        advance(p); /* consume '|' */

        int pc = 0, pcap = 4;
        FnParam *params = arena_alloc(p->arena, sizeof(FnParam) * pcap);

        if (p->cur.kind != OP_PIPE) {
            do {
                if (pc >= pcap) {
                    pcap *= 2;
                    FnParam *np = arena_alloc(p->arena, sizeof(FnParam) * pcap);
                    memcpy(np, params, sizeof(FnParam) * pc);
                    params = np;
                }
                if (p->cur.kind != TK_IDENT) {
                    rune_error(p->cur.loc, "expected parameter name, got %s", token_kind_name(p->cur.kind));
                    break;
                }
                memset(&params[pc], 0, sizeof(FnParam));
                params[pc].name = arena_strdup(p->arena, p->cur.value.str_val);
                advance(p);
                if (consume_colon(p)) {
                    params[pc].type = parse_type(p);
                }
                pc++;
            } while (consume(p, DL_COMMA));
        }
        expect_consume(p, OP_PIPE, "'|' after lambda params");

        Type *ret_type = NULL;
        if (consume(p, OP_ARROW)) ret_type = parse_type(p);

        Expr *body;
        if (p->cur.kind == DL_LBRACE) {
            Stmt *block = parse_block(p);
            body = new_expr(p->arena, EXPR_BLOCK, loc);
            body->data.block_expr.stmts = block->data.block_stmt.stmts;
            body->data.block_expr.count = block->data.block_stmt.count;
        } else {
            body = parse_expr(p);
        }

        Expr *lam = new_expr(p->arena, EXPR_LAMBDA, loc);
        lam->data.lambda_expr.params = params;
        lam->data.lambda_expr.param_count = pc;
        lam->data.lambda_expr.ret_type = ret_type;
        lam->data.lambda_expr.body = body;
        lam->data.lambda_expr.is_move = is_move;
        lam->data.lambda_expr.is_ref = is_ref;
        lam->data.lambda_expr.is_copy = is_copy;
        return lam;
    }

    /* Array literal: [elem, ...] */
    case DL_LBRACKET: {
        advance(p);
        Expr *buf[64]; int n = 0;
        if (p->cur.kind != DL_RBRACKET) {
            do {
                if (n >= 64) break;
                buf[n++] = parse_expr(p);
            } while (consume(p, DL_COMMA));
        }
        expect_consume(p, DL_RBRACKET, "']' after array elements");
        Expr *arr = new_expr(p->arena, EXPR_ARRAY_LIT, loc);
        arr->data.array_lit.count = n;
        if (n > 0) {
            arr->data.array_lit.elements = arena_alloc(p->arena, sizeof(Expr*) * n);
            memcpy(arr->data.array_lit.elements, buf, sizeof(Expr*) * n);
        }
        return arr;
    }

    default:
        rune_error(loc, "unexpected token %s in expression", token_kind_name(p->cur.kind));
        p->had_error = true;
        advance(p);
        return new_expr(p->arena, EXPR_IDENT, loc);
    }
}

/*===================================================================
 *  TYPE PARSING
 *===================================================================*/

static TypeKind ident_to_type_kind(const char *name) {
    if (!name) return TY_UNKNOWN;
    if (strcmp(name, "void") == 0)  return TY_VOID;
    if (strcmp(name, "bool") == 0)  return TY_BOOL;
    if (strcmp(name, "i8") == 0)    return TY_I8;
    if (strcmp(name, "i16") == 0)   return TY_I16;
    if (strcmp(name, "i32") == 0)   return TY_I32;
    if (strcmp(name, "i64") == 0)   return TY_I64;
    if (strcmp(name, "u8") == 0)    return TY_U8;
    if (strcmp(name, "u16") == 0)   return TY_U16;
    if (strcmp(name, "u32") == 0)   return TY_U32;
    if (strcmp(name, "u64") == 0)   return TY_U64;
    if (strcmp(name, "f32") == 0)   return TY_F32;
    if (strcmp(name, "f64") == 0)   return TY_F64;
    if (strcmp(name, "str") == 0)   return TY_STR;
    if (strcmp(name, "char") == 0)  return TY_CHAR;
    if (strcmp(name, "usize") == 0) return TY_USIZE;
    return TY_UNKNOWN;
}

static Type *parse_type(Parser *p) {
    Type *ty = parse_type_primary(p);
    if (!ty) return NULL;

    for (;;) {
        SrcLoc loc = p->cur.loc;

        if (p->cur.kind == OP_STAR) {
            advance(p);
            Type *ptr = new_type(p->arena, TY_PTR, loc);
            ptr->inner = ty;
            ptr->name = arena_strdup(p->arena, "*");
            ty = ptr;
            continue;
        }

        if (p->cur.kind == OP_BIT_AND) {
            advance(p);
            TypeKind rk = TY_REF;
            if (consume(p, KW_MUT)) rk = TY_MUT_REF;
            Type *ref = new_type(p->arena, rk, loc);
            ref->inner = ty;
            ref->name = arena_strdup(p->arena, rk == TY_MUT_REF ? "&mut" : "&");
            ty = ref;
            continue;
        }

        if (p->cur.kind == KW_OWNED) {
            advance(p);
            Type *own = new_type(p->arena, TY_OWNED, loc);
            own->inner = ty;
            own->name = arena_strdup(p->arena, "owned");
            ty = own;
            continue;
        }

        break;
    }
    return ty;
}

static Type *parse_type_primary(Parser *p) {
    SrcLoc loc = p->cur.loc;

    if (p->cur.kind == KW_SELF) {
        advance(p);
        Type *t = new_type(p->arena, TY_SELF, loc);
        t->name = arena_strdup(p->arena, "Self");
        return t;
    }

    if (p->cur.kind == TK_IDENT) {
        char *name = arena_strdup(p->arena, p->cur.value.str_val);
        TypeKind pk = ident_to_type_kind(name);
        advance(p);

        if (pk != TY_UNKNOWN) {
            Type *t = new_type(p->arena, pk, loc);
            t->name = name;
            return t;
        }

        /* Map<K, V> special form */
        if (strcmp(name, "Map") == 0) {
            if (!consume(p, OP_LT)) {
                Type *t = new_type(p->arena, TY_MAP, loc);
                t->name = name;
                return t;
            }
            Type *key_ty = parse_type(p);
            expect_consume(p, DL_COMMA, "',' in Map<Key, Value>");
            Type *val_ty = parse_type(p);
            expect_consume(p, OP_GT, "'>' after Map type params");
            Type *t = new_type(p->arena, TY_MAP, loc);
            t->name = arena_strdup(p->arena, "Map");
            t->inner = key_ty;
            t->val_type = val_ty;
            return t;
        }

        /* Generic: Type<A, B> */
        if (p->cur.kind == OP_LT) {
            advance(p);
            int gc = 0, gcap = 4;
            char **gparams = arena_alloc(p->arena, sizeof(char*) * gcap);
            do {
                if (gc >= gcap) {
                    gcap *= 2;
                    char **np = arena_alloc(p->arena, sizeof(char*) * gcap);
                    memcpy(np, gparams, sizeof(char*) * gc);
                    gparams = np;
                }
                if (p->cur.kind != TK_IDENT) {
                    rune_error(p->cur.loc, "expected type parameter");
                    break;
                }
                gparams[gc++] = arena_strdup(p->arena, p->cur.value.str_val);
                advance(p);
            } while (consume(p, DL_COMMA));
            expect_consume(p, OP_GT, "'>' after generic type params");
            Type *t = new_type(p->arena, TY_GENERIC, loc);
            t->name = name;
            t->generic_params = gparams;
            t->generic_count = gc;
            return t;
        }

        /* Named type */
        Type *t = new_type(p->arena, TY_UNKNOWN, loc);
        t->name = name;
        return t;
    }

    /* [Type] or [Type; N] */
    if (p->cur.kind == DL_LBRACKET) {
        advance(p);
        Type *inner = parse_type(p);
        if (consume(p, DL_SEMICOLON)) {
            int64_t size = 0;
            if (p->cur.kind == TK_INT_LIT) { size = p->cur.value.int_val; advance(p); }
            else { rune_error(p->cur.loc, "expected array size integer"); }
            expect_consume(p, DL_RBRACKET, "']' after array type");
            Type *t = new_type(p->arena, TY_ARRAY, loc);
            t->inner = inner;
            t->size = (size_t)size;
            t->name = arena_strdup(p->arena, "[]");
            return t;
        }
        expect_consume(p, DL_RBRACKET, "']' after slice type");
        Type *t = new_type(p->arena, TY_SLICE, loc);
        t->inner = inner;
        t->name = arena_strdup(p->arena, "[]");
        return t;
    }

    /* fn(params) -> RetType */
    if (p->cur.kind == KW_FN) {
        advance(p);
        expect_consume(p, DL_LPAREN, "'(' after fn");
        int pc = 0, pcap = 4;
        Type **ptypes = arena_alloc(p->arena, sizeof(Type*) * pcap);
        if (p->cur.kind != DL_RPAREN) {
            do {
                if (pc >= pcap) { pcap *= 2; Type **np = arena_alloc(p->arena, sizeof(Type*) * pcap); memcpy(np, ptypes, sizeof(Type*) * pc); ptypes = np; }
                ptypes[pc++] = parse_type(p);
            } while (consume(p, DL_COMMA));
        }
        expect_consume(p, DL_RPAREN, "')' after fn params");
        Type *ret = NULL;
        if (consume(p, OP_ARROW)) ret = parse_type(p);
        Type *t = new_type(p->arena, TY_FN, loc);
        t->params = ptypes;
        t->param_count = pc;
        t->ret_type = ret;
        t->name = arena_strdup(p->arena, "fn");
        return t;
    }

    /* (Type, ...) tuple or (Type) grouping */
    if (p->cur.kind == DL_LPAREN) {
        advance(p);
        Type *first = parse_type(p);
        if (p->cur.kind == DL_COMMA) {
            int tc = 1, tcap = 4;
            Type **types = arena_alloc(p->arena, sizeof(Type*) * tcap);
            types[0] = first;
            do {
                advance(p);
                if (tc >= tcap) { tcap *= 2; Type **np = arena_alloc(p->arena, sizeof(Type*) * tcap); memcpy(np, types, sizeof(Type*) * tc); types = np; }
                types[tc++] = parse_type(p);
            } while (p->cur.kind == DL_COMMA);
            expect_consume(p, DL_RPAREN, "')' after tuple type");
            Type *t = new_type(p->arena, TY_TUPLE, loc);
            t->params = types;
            t->param_count = tc;
            t->name = arena_strdup(p->arena, "tuple");
            return t;
        }
        expect_consume(p, DL_RPAREN, "')' after type");
        return first;
    }

    rune_error(loc, "expected type, got %s", token_kind_name(p->cur.kind));
    p->had_error = true;
    Type *t = new_type(p->arena, TY_UNKNOWN, loc);
    t->name = arena_strdup(p->arena, "?");
    return t;
}

/*===================================================================
 *  PATTERN PARSING
 *===================================================================*/

static Pattern *parse_pattern(Parser *p) { return parse_or_pattern(p); }

static Pattern *parse_or_pattern(Parser *p) {
    Pattern *left = parse_primary_pattern(p);
    while (p->cur.kind == OP_PIPE) {
        SrcLoc loc = p->cur.loc;
        advance(p);
        Pattern *right = parse_primary_pattern(p);
        Pattern *or = new_pattern(p->arena, PAT_OR, loc);
        or->data.or_pat.left = left;
        or->data.or_pat.right = right;
        left = or;
    }
    return left;
}

static Pattern *parse_primary_pattern(Parser *p) {
    SrcLoc loc = p->cur.loc;

    /* Wildcard: _ */
    if (p->cur.kind == TK_IDENT && p->cur.value.str_val &&
        strcmp(p->cur.value.str_val, "_") == 0) {
        advance(p);
        return new_pattern(p->arena, PAT_WILD, loc);
    }

    /* Identifier — could be binding, enum pattern, or struct pattern */
    if (p->cur.kind == TK_IDENT) {
        char *name = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p);

        if (p->cur.kind == OP_COLON_COLON) {
            /* Enum::Variant(bindings) */
            advance(p);
            if (p->cur.kind != TK_IDENT) {
                rune_error(p->cur.loc, "expected variant name after '::'");
                Pattern *patt = new_pattern(p->arena, PAT_IDENT, loc);
                patt->data.ident.name = name;
                return patt;
            }
            char *variant = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);

            char **bindings = NULL; int bc = 0;
            if (p->cur.kind == DL_LPAREN) {
                advance(p);
                char *bbuf[32];
                if (p->cur.kind != DL_RPAREN) {
                    do {
                        if (bc >= 32) break;
                        if (p->cur.kind != TK_IDENT) {
                            rune_error(p->cur.loc, "expected binding name");
                            break;
                        }
                        bbuf[bc++] = arena_strdup(p->arena, p->cur.value.str_val);
                        advance(p);
                    } while (consume(p, DL_COMMA));
                }
                expect_consume(p, DL_RPAREN, "')' after enum bindings");
                if (bc > 0) { bindings = arena_alloc(p->arena, sizeof(char*) * bc); memcpy(bindings, bbuf, sizeof(char*) * bc); }
            }

            Pattern *patt = new_pattern(p->arena, PAT_ENUM, loc);
            patt->data.enum_pat.enum_name = name;
            patt->data.enum_pat.variant = variant;
            patt->data.enum_pat.bindings = bindings;
            patt->data.enum_pat.bind_count = bc;
            return patt;
        }

        if (p->cur.kind == DL_LBRACE) {
            /* Struct pattern: Name { field: pattern, ... } */
            advance(p);
            int fc = 0, fcap = 4;
            struct { char *field; Pattern *pat; } *fields =
                arena_alloc(p->arena, sizeof(*fields) * fcap);

            if (p->cur.kind != DL_RBRACE) {
                do {
                    if (fc >= fcap) {
                        fcap *= 2;
                        void *nf = arena_alloc(p->arena, sizeof(*fields) * fcap);
                        memcpy(nf, fields, sizeof(*fields) * fc);
                        fields = nf;
                    }
                    if (p->cur.kind != TK_IDENT) {
                        rune_error(p->cur.loc, "expected field name");
                        break;
                    }
                    fields[fc].field = arena_strdup(p->arena, p->cur.value.str_val);
                    advance(p);
                    consume_colon(p);
                    fields[fc].pat = parse_pattern(p);
                    fc++;
                } while (consume(p, DL_COMMA));
            }
            expect_consume(p, DL_RBRACE, "'}' after struct pattern");

            Pattern *patt = new_pattern(p->arena, PAT_STRUCT, loc);
            patt->data.struct_pat.struct_name = name;
            patt->data.struct_pat.fields = fields;
            patt->data.struct_pat.count = fc;
            return patt;
        }

        Pattern *patt = new_pattern(p->arena, PAT_IDENT, loc);
        patt->data.ident.name = name;
        return patt;
    }

    /* Literal patterns */
    if (p->cur.kind == TK_INT_LIT) {
        Pattern *patt = new_pattern(p->arena, PAT_INT, loc);
        patt->data.int_pat.val = p->cur.value.int_val;
        advance(p); return patt;
    }
    if (p->cur.kind == TK_FLOAT_LIT) {
        Pattern *patt = new_pattern(p->arena, PAT_FLOAT, loc);
        patt->data.float_pat.val = p->cur.value.float_val;
        advance(p); return patt;
    }
    if (p->cur.kind == TK_STR_LIT) {
        Pattern *patt = new_pattern(p->arena, PAT_STR, loc);
        patt->data.str_pat.val = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p); return patt;
    }
    if (p->cur.kind == TK_BOOL_LIT || p->cur.kind == KW_TRUE || p->cur.kind == KW_FALSE) {
        Pattern *patt = new_pattern(p->arena, PAT_BOOL, loc);
        patt->data.bool_pat.val = (p->cur.kind == KW_TRUE || (p->cur.kind == TK_BOOL_LIT && p->cur.value.bool_val));
        advance(p); return patt;
    }

    /* (pattern) */
    if (p->cur.kind == DL_LPAREN) {
        advance(p);
        Pattern *inner = parse_pattern(p);
        expect_consume(p, DL_RPAREN, "')' after pattern");
        return inner;
    }

    rune_error(loc, "expected pattern, got %s", token_kind_name(p->cur.kind));
    p->had_error = true;
    return new_pattern(p->arena, PAT_WILD, loc);
}

/*===================================================================
 *  STATEMENT PARSING
 *===================================================================*/

static Stmt *parse_stmt(Parser *p) {
    switch (p->cur.kind) {
    case KW_LET:       return parse_let_stmt(p);
    case KW_RETURN:    return parse_return_stmt(p);
    case KW_IF:        return parse_if_stmt(p);
    case KW_WHILE:     return parse_while_stmt(p);
    case KW_FOR:       return parse_for_stmt(p);
    case KW_MATCH:     return parse_match_stmt(p);
    case KW_ZONE:      return parse_zone_stmt(p, STMT_ZONE);
    case KW_RESOURCE_ZONE: return parse_zone_stmt(p, STMT_RESOURCE_ZONE);
    case KW_TRIVIAL_ZONE:  return parse_zone_stmt(p, STMT_TRIVIAL_ZONE);
    case KW_SPAWN:     return parse_spawn_stmt(p);
    case KW_SELECT:    return parse_select_stmt(p);
    case KW_TRY:       return parse_gltk_try_stmt(p);
    case KW_SWITCH:    return parse_switch_stmt(p);
    case KW_BREAK:     return parse_break_stmt(p);
    case KW_CONTINUE:  return parse_continue_stmt(p);
    case KW_THROW:     return parse_throw_stmt(p);
    case DL_LBRACE:    return parse_block(p);
    case DL_SEMICOLON: advance(p); return NULL;
    default:           return parse_expr_stmt(p);
    }
}

static Stmt *parse_let_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p); /* 'let' */
    bool is_mut = consume(p, KW_MUT);

    if (p->cur.kind != TK_IDENT) {
        rune_error(p->cur.loc, "expected variable name after 'let'");
        sync(p); return NULL;
    }
    char *name = arena_strdup(p->arena, p->cur.value.str_val);
    advance(p);

    Type *ann_type = NULL;
    if (consume_colon(p)) ann_type = parse_type(p);

    Expr *init = NULL;
    if (consume(p, OP_EQ)) init = parse_expr(p);

    expect_semi(p);

    Stmt *s = new_stmt(p->arena, STMT_LET, loc);
    s->data.let_stmt.name = name;
    s->data.let_stmt.annotated_type = ann_type;
    s->data.let_stmt.init = init;
    s->data.let_stmt.is_mut = is_mut;
    return s;
}

static Stmt *parse_return_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p); /* 'return' */
    Expr *value = NULL;
    if (p->cur.kind != DL_SEMICOLON && p->cur.kind != DL_RBRACE && !p->prev_had_newline)
        value = parse_expr(p);
    expect_semi(p);
    Stmt *s = new_stmt(p->arena, STMT_RETURN, loc);
    s->data.return_stmt.value = value;
    return s;
}

static Stmt *parse_if_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);
    Expr *cond = parse_expr(p);
    Stmt *then_block = parse_block(p);
    Stmt *else_block = NULL;
    if (consume(p, KW_ELSE)) {
        else_block = (p->cur.kind == KW_IF) ? parse_if_stmt(p) : parse_block(p);
    }
    Stmt *s = new_stmt(p->arena, STMT_IF, loc);
    s->data.if_stmt.cond = cond;
    s->data.if_stmt.then_block = then_block;
    s->data.if_stmt.else_block = else_block;
    return s;
}

static Stmt *parse_while_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);
    Expr *cond = parse_expr(p);
    Stmt *body = parse_block(p);
    Stmt *s = new_stmt(p->arena, STMT_WHILE, loc);
    s->data.while_stmt.cond = cond;
    s->data.while_stmt.body = body;
    return s;
}

static Stmt *parse_for_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);
    if (p->cur.kind != TK_IDENT) {
        rune_error(p->cur.loc, "expected loop variable after 'for'");
        sync(p); return NULL;
    }
    char *var = arena_strdup(p->arena, p->cur.value.str_val);
    advance(p);
    expect_consume(p, KW_IN, "'in' after for variable");
    Expr *iter = parse_expr(p);
    Stmt *body = parse_block(p);
    Stmt *s = new_stmt(p->arena, STMT_FOR, loc);
    s->data.for_stmt.var = var;
    s->data.for_stmt.iter = iter;
    s->data.for_stmt.body = body;
    return s;
}

static Stmt *parse_match_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);
    Expr *target = parse_expr(p);
    expect_consume(p, DL_LBRACE, "'{' after match expr");

    int ac = 0, acap = 4;
    MatchArm *arms = arena_alloc(p->arena, sizeof(MatchArm) * acap);

    while (p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
        if (ac >= acap) { acap *= 2; MatchArm *na = arena_alloc(p->arena, sizeof(MatchArm) * acap); memcpy(na, arms, sizeof(MatchArm) * ac); arms = na; }
        Pattern *pat = parse_pattern(p);
        Expr *guard = NULL;
        if (p->cur.kind == KW_IF) { advance(p); guard = parse_expr(p); }
        expect_consume(p, OP_FAT_ARROW, "'=>' in match arm");
        Stmt *body = parse_block(p);
        arms[ac].pat = pat;
        arms[ac].guard = guard;
        arms[ac].body = body;
        ac++;
        consume(p, DL_COMMA);
    }
    expect_consume(p, DL_RBRACE, "'}' after match arms");
    Stmt *s = new_stmt(p->arena, STMT_MATCH, loc);
    s->data.match_stmt.target = target;
    s->data.match_stmt.arms = arms;
    s->data.match_stmt.arm_count = ac;
    return s;
}

static Stmt *parse_zone_stmt(Parser *p, AstKind kind) {
    SrcLoc loc = p->cur.loc;
    advance(p);
    char *name = NULL;
    if (p->cur.kind == TK_IDENT) { name = arena_strdup(p->arena, p->cur.value.str_val); advance(p); }
    Stmt *body = parse_block(p);
    Stmt *s = new_stmt(p->arena, kind, loc);
    s->data.zone_stmt.name = name;
    s->data.zone_stmt.body = body;
    s->data.zone_stmt.is_resource = (kind == STMT_RESOURCE_ZONE);
    s->data.zone_stmt.is_trivial = (kind == STMT_TRIVIAL_ZONE);
    return s;
}

static Stmt *parse_spawn_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);
    Expr *call = parse_expr(p);
    expect_semi(p);
    Stmt *s = new_stmt(p->arena, STMT_SPAWN, loc);
    s->data.spawn_stmt.call = call;
    return s;
}

static Stmt *parse_select_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);
    expect_consume(p, DL_LBRACE, "'{' after select");

    int ac = 0, acap = 4;
    SelectArm *arms = arena_alloc(p->arena, sizeof(SelectArm) * acap);

    while (p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
        if (ac >= acap) { acap *= 2; SelectArm *na = arena_alloc(p->arena, sizeof(SelectArm) * acap); memcpy(na, arms, sizeof(SelectArm) * ac); arms = na; }

        char *bind_name = NULL;
        Expr *chan_expr;

        /* name = expr => or just expr => */
        if (p->cur.kind == TK_IDENT) {
            /* Peek ahead to see if it's "name = expr" */
            Token peek = lexer_peek(p->lexer);
            if (peek.kind == OP_EQ) {
                bind_name = arena_strdup(p->arena, p->cur.value.str_val);
                advance(p); /* name */
                advance(p); /* = */
                chan_expr = parse_expr(p);
            } else {
                /* Just expr starting with identifier */
                chan_expr = parse_expr(p);
                /* parse_expr will consume the identifier */
            }
        } else {
            chan_expr = parse_expr(p);
        }

        expect_consume(p, OP_FAT_ARROW, "'=>' in select arm");
        Stmt *body = parse_block(p);
        arms[ac].channel_expr = chan_expr;
        arms[ac].bind_name = bind_name;
        arms[ac].body = body;
        ac++;
        consume(p, DL_COMMA);
    }
    expect_consume(p, DL_RBRACE, "'}' after select arms");
    Stmt *s = new_stmt(p->arena, STMT_SELECT, loc);
    s->data.select_stmt.arms = arms;
    s->data.select_stmt.count = ac;
    return s;
}

static Stmt *parse_try_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);
    Stmt *body = parse_block(p);
    expect_consume(p, KW_CATCH, "'catch' after try");

    int cc = 0, ccap = 2;
    CatchArm *catches = arena_alloc(p->arena, sizeof(CatchArm) * ccap);

    do {
        if (cc >= ccap) { ccap *= 2; CatchArm *nc = arena_alloc(p->arena, sizeof(CatchArm) * ccap); memcpy(nc, catches, sizeof(CatchArm) * cc); catches = nc; }
        CatchArm *ca = &catches[cc];
        memset(ca, 0, sizeof(CatchArm));
        if (p->cur.kind == TK_IDENT) {
            ca->bind_name = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);
            consume_colon(p);
        }
        ca->error_type = parse_type(p);
        ca->body = parse_block(p);
        cc++;
    } while (consume(p, KW_CATCH));

    Stmt *s = new_stmt(p->arena, STMT_TRY, loc);
    s->data.try_stmt.body = body;
    s->data.try_stmt.catches = catches;
    s->data.try_stmt.catch_count = cc;
    return s;
}

/*=== GLTK compatibility: switch/case/default ===*/
static Stmt *parse_switch_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p); /* 'switch' */
    Expr *tag = parse_expr(p);
    expect_consume(p, DL_LBRACE, "'{' after switch expr");

    int cc = 0, ccap = 4;
    SwitchCase *cases = arena_alloc(p->arena, sizeof(SwitchCase) * ccap);
    Stmt *default_body = NULL;

    while (p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
        if (p->cur.kind == KW_DEFAULT) {
            advance(p);
            expect_consume(p, OP_COLON, "':' after default");
            default_body = parse_block(p);
        } else if (p->cur.kind == KW_CASE) {
            advance(p);
            if (cc >= ccap) { ccap *= 2; SwitchCase *nc = arena_alloc(p->arena, sizeof(SwitchCase) * ccap); memcpy(nc, cases, sizeof(SwitchCase) * cc); cases = nc; }
            memset(&cases[cc], 0, sizeof(SwitchCase));

            /* Parse case values: case val1, val2, val3: */
            int vc = 0, vcap = 4;
            Expr **vals = arena_alloc(p->arena, sizeof(Expr*) * vcap);
            do {
                if (vc >= vcap) { vcap *= 2; Expr **nv = arena_alloc(p->arena, sizeof(Expr*) * vcap); memcpy(nv, vals, sizeof(Expr*) * vc); vals = nv; }
                vals[vc++] = parse_expr(p);
            } while (consume(p, DL_COMMA));
            expect_consume(p, OP_COLON, "':' after case values");

            cases[cc].values = vals;
            cases[cc].value_count = vc;
            cases[cc].body = parse_block(p);
            cc++;
        } else {
            rune_error(p->cur.loc, "expected 'case' or 'default' in switch");
            advance(p);
        }
    }
    expect_consume(p, DL_RBRACE, "'}' after switch body");

    Stmt *s = new_stmt(p->arena, STMT_SWITCH, loc);
    s->data.switch_stmt.tag = tag;
    s->data.switch_stmt.cases = cases;
    s->data.switch_stmt.case_count = cc;
    s->data.switch_stmt.default_body = default_body;
    return s;
}

/*=== GLTK compatibility: break ===*/
static Stmt *parse_break_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p); /* 'break' */
    expect_semi(p);
    Stmt *s = new_stmt(p->arena, STMT_BREAK, loc);
    return s;
}

/*=== GLTK compatibility: continue ===*/
static Stmt *parse_continue_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p); /* 'continue' */
    expect_semi(p);
    Stmt *s = new_stmt(p->arena, STMT_CONTINUE, loc);
    return s;
}

/*=== GLTK compatibility: throw ===*/
static Stmt *parse_throw_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p); /* 'throw' */
    Expr *value = parse_expr(p);
    expect_semi(p);
    Stmt *s = new_stmt(p->arena, STMT_THROW, loc);
    s->data.throw_stmt.value = value;
    return s;
}

/*=== GLTK compatibility: try/catch (single catch) ===*/
static Stmt *parse_gltk_try_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p); /* 'try' */
    Stmt *body = parse_block(p);

    int cc = 0, ccap = 2;
    CatchArm *catches = arena_alloc(p->arena, sizeof(CatchArm) * ccap);

    while (p->cur.kind == KW_CATCH) {
        advance(p); /* 'catch' */
        if (cc >= ccap) { ccap *= 2; CatchArm *nc = arena_alloc(p->arena, sizeof(CatchArm) * ccap); memcpy(nc, catches, sizeof(CatchArm) * cc); catches = nc; }
        memset(&catches[cc], 0, sizeof(CatchArm));
        if (p->cur.kind == TK_IDENT) {
            catches[cc].bind_name = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);
        }
        catches[cc].body = parse_block(p);
        cc++;
    }

    Stmt *s = new_stmt(p->arena, STMT_TRY, loc);
    s->data.try_stmt.body = body;
    s->data.try_stmt.catches = catches;
    s->data.try_stmt.catch_count = cc;
    return s;
}

static Stmt *parse_block(Parser *p) {
    SrcLoc loc = p->cur.loc;
    expect_consume(p, DL_LBRACE, "'{'");

    int sc = 0, scap = 8;
    Stmt **stmts = arena_alloc(p->arena, sizeof(Stmt*) * scap);

    while (p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
        Stmt *s = parse_stmt(p);
        if (s) {
            if (sc >= scap) { scap *= 2; Stmt **ns = arena_alloc(p->arena, sizeof(Stmt*) * scap); memcpy(ns, stmts, sizeof(Stmt*) * sc); stmts = ns; }
            stmts[sc++] = s;
        }
        if (p->had_error && p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
            sync(p); p->had_error = false;
        }
    }
    expect_consume(p, DL_RBRACE, "'}'");
    Stmt *s = new_stmt(p->arena, STMT_BLOCK, loc);
    s->data.block_stmt.stmts = stmts;
    s->data.block_stmt.count = sc;
    return s;
}

static Stmt *parse_expr_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    Expr *expr = parse_expr(p);
    expect_semi(p);
    Stmt *s = new_stmt(p->arena, STMT_EXPR, loc);
    s->data.expr_stmt.expr = expr;
    return s;
}

/*===================================================================
 *  TOP-LEVEL HELPERS: Params & Return Type
 *===================================================================*/

static FnParam *parse_fn_params(Parser *p, int *out_count) {
    expect_consume(p, DL_LPAREN, "'('");
    int pc = 0, pcap = 4;
    FnParam *params = arena_alloc(p->arena, sizeof(FnParam) * pcap);

    if (p->cur.kind != DL_RPAREN) {
        do {
            if (pc >= pcap) { pcap *= 2; FnParam *np = arena_alloc(p->arena, sizeof(FnParam) * pcap); memcpy(np, params, sizeof(FnParam) * pc); params = np; }
            FnParam *fp = &params[pc];
            memset(fp, 0, sizeof(FnParam));

            if (p->cur.kind == KW_SELF) {
                fp->name = arena_strdup(p->arena, "self");
                advance(p);
            } else {
                if (p->cur.kind != TK_IDENT) {
                    rune_error(p->cur.loc, "expected parameter name");
                    break;
                }
                fp->name = arena_strdup(p->arena, p->cur.value.str_val);
                advance(p);
                /* Type annotation is optional for GLTK compatibility */
                if (consume_colon(p)) {
                    fp->type = parse_type(p);
                }
                if (consume(p, OP_EQ)) { fp->has_default = true; fp->default_val = parse_expr(p); }
            }
            pc++;
        } while (consume(p, DL_COMMA));
    }
    expect_consume(p, DL_RPAREN, "')'");
    *out_count = pc;
    return params;
}

static Type *parse_fn_ret_type(Parser *p) {
    if (consume(p, OP_ARROW)) return parse_type(p);
    return NULL;
}

/*===================================================================
 *  TOP-LEVEL DEFINITIONS
 *===================================================================*/

static Stmt *parse_fn_def(Parser *p, bool is_pub, bool extern_only) {
    SrcLoc loc = p->cur.loc;
    advance(p); /* 'fn' */

    if (p->cur.kind != TK_IDENT) {
        rune_error(p->cur.loc, "expected function name");
        sync(p); return NULL;
    }
    char *name = arena_strdup(p->arena, p->cur.value.str_val);
    advance(p);

    /* Optional generic params: <A, B> */
    int gc = 0, gcap = 4;
    char **gparams = NULL;
    if (p->cur.kind == OP_LT) {
        advance(p);
        gparams = arena_alloc(p->arena, sizeof(char*) * gcap);
        do {
            if (gc >= gcap) { gcap *= 2; char **np = arena_alloc(p->arena, sizeof(char*) * gcap); memcpy(np, gparams, sizeof(char*) * gc); gparams = np; }
            if (p->cur.kind != TK_IDENT) { rune_error(p->cur.loc, "expected generic param"); break; }
            gparams[gc++] = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);
        } while (consume(p, DL_COMMA));
        expect_consume(p, OP_GT, "'>'");
    }

    /* Params + return type */
    int pc = 0;
    FnParam *params = parse_fn_params(p, &pc);
    Type *ret_type = parse_fn_ret_type(p);

    /* Body: { } or ; (for extern) */
    Stmt *body = NULL;
    if (extern_only || p->cur.kind == DL_SEMICOLON) {
        expect_semi(p);
    } else {
        body = parse_block(p);
    }

    Stmt *s = new_stmt(p->arena, STMT_FN, loc);
    s->data.fn_stmt.name = name;
    s->data.fn_stmt.generic_params = gparams;
    s->data.fn_stmt.generic_count = gc;
    s->data.fn_stmt.params = params;
    s->data.fn_stmt.param_count = pc;
    s->data.fn_stmt.ret_type = ret_type;
    s->data.fn_stmt.body = body;
    s->data.fn_stmt.is_pub = is_pub;
    s->data.fn_stmt.is_extern = extern_only;
    s->data.fn_stmt.is_async = false;
    return s;
}

static Stmt *parse_struct_def(Parser *p, Stmt *derive, bool has_repr_c) {
    SrcLoc loc = p->cur.loc;
    advance(p); /* 'struct' */

    if (p->cur.kind != TK_IDENT) { rune_error(p->cur.loc, "expected struct name"); sync(p); return NULL; }
    char *name = arena_strdup(p->arena, p->cur.value.str_val);
    advance(p);

    int gc = 0, gcap = 4;
    char **gparams = NULL;
    if (p->cur.kind == OP_LT) {
        advance(p); gparams = arena_alloc(p->arena, sizeof(char*) * gcap);
        do {
            if (gc >= gcap) { gcap *= 2; char **np = arena_alloc(p->arena, sizeof(char*) * gcap); memcpy(np, gparams, sizeof(char*) * gc); gparams = np; }
            if (p->cur.kind != TK_IDENT) break;
            gparams[gc++] = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);
        } while (consume(p, DL_COMMA));
        expect_consume(p, OP_GT, "'>'");
    }

    if (consume(p, KW_WHERE)) {
        while (p->cur.kind != DL_LBRACE && p->cur.kind != TK_EOF) advance(p);
    }

    expect_consume(p, DL_LBRACE, "'{'");

    int fc = 0, fcap = 8;
    StructField *fields = arena_alloc(p->arena, sizeof(StructField) * fcap);

    while (p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
        if (fc >= fcap) { fcap *= 2; StructField *nf = arena_alloc(p->arena, sizeof(StructField) * fcap); memcpy(nf, fields, sizeof(StructField) * fc); fields = nf; }
        bool pub_field = consume(p, KW_PUB);
        if (p->cur.kind != TK_IDENT) { rune_error(p->cur.loc, "expected field name"); break; }
        fields[fc].name = arena_strdup(p->arena, p->cur.value.str_val);
        fields[fc].is_pub = pub_field;
        fields[fc].default_val = NULL;
        advance(p);
        consume_colon(p);
        fields[fc].type = parse_type(p);
        if (consume(p, OP_EQ)) fields[fc].default_val = parse_expr(p);
        fc++;
        expect_semi(p);
        consume(p, DL_COMMA);
    }
    expect_consume(p, DL_RBRACE, "'}'");

    Stmt *s = new_stmt(p->arena, STMT_STRUCT, loc);
    s->data.struct_stmt.name = name;
    s->data.struct_stmt.generic_params = gparams;
    s->data.struct_stmt.generic_count = gc;
    s->data.struct_stmt.fields = fields;
    s->data.struct_stmt.field_count = fc;
    s->data.struct_stmt.derive_traits = derive ? derive->data.derive_stmt.traits : NULL;
    s->data.struct_stmt.derive_count = derive ? derive->data.derive_stmt.count : 0;
    /* has_repr_c is NOT stored in the AST (no field for it); codegen can inspect the Attribute */
    (void)has_repr_c;
    return s;
}

static Stmt *parse_enum_def(Parser *p, Stmt *derive) {
    SrcLoc loc = p->cur.loc;
    advance(p);

    if (p->cur.kind != TK_IDENT) { rune_error(p->cur.loc, "expected enum name"); sync(p); return NULL; }
    char *name = arena_strdup(p->arena, p->cur.value.str_val);
    advance(p);

    int gc = 0, gcap = 4;
    char **gparams = NULL;
    if (p->cur.kind == OP_LT) {
        advance(p); gparams = arena_alloc(p->arena, sizeof(char*) * gcap);
        do {
            if (gc >= gcap) { gcap *= 2; char **np = arena_alloc(p->arena, sizeof(char*) * gcap); memcpy(np, gparams, sizeof(char*) * gc); gparams = np; }
            if (p->cur.kind != TK_IDENT) break;
            gparams[gc++] = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);
        } while (consume(p, DL_COMMA));
        expect_consume(p, OP_GT, "'>'");
    }

    expect_consume(p, DL_LBRACE, "'{'");

    int vc = 0, vcap = 8;
    EnumVariant *variants = arena_alloc(p->arena, sizeof(EnumVariant) * vcap);

    while (p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
        if (vc >= vcap) { vcap *= 2; EnumVariant *nv = arena_alloc(p->arena, sizeof(EnumVariant) * vcap); memcpy(nv, variants, sizeof(EnumVariant) * vc); variants = nv; }
        if (p->cur.kind != TK_IDENT) { rune_error(p->cur.loc, "expected variant name"); break; }
        memset(&variants[vc], 0, sizeof(EnumVariant));
        variants[vc].name = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p);

        if (p->cur.kind == DL_LPAREN) {
            advance(p);
            int tc = 0, tcap = 4;
            Type **types = arena_alloc(p->arena, sizeof(Type*) * tcap);
            if (p->cur.kind != DL_RPAREN) {
                do {
                    if (tc >= tcap) { tcap *= 2; Type **nt = arena_alloc(p->arena, sizeof(Type*) * tcap); memcpy(nt, types, sizeof(Type*) * tc); types = nt; }
                    types[tc++] = parse_type(p);
                } while (consume(p, DL_COMMA));
            }
            expect_consume(p, DL_RPAREN, "')'");
            variants[vc].types = types;
            variants[vc].type_count = tc;
        } else if (p->cur.kind == DL_LBRACE) {
            advance(p);
            int fc = 0, fcap = 4;
            char **fnames = arena_alloc(p->arena, sizeof(char*) * fcap);
            Type **ftypes = arena_alloc(p->arena, sizeof(Type*) * fcap);
            if (p->cur.kind != DL_RBRACE) {
                do {
                    if (fc >= fcap) { fcap *= 2; char **nn = arena_alloc(p->arena, sizeof(char*) * fcap); Type **nt = arena_alloc(p->arena, sizeof(Type*) * fcap); memcpy(nn, fnames, sizeof(char*) * fc); memcpy(nt, ftypes, sizeof(Type*) * fc); fnames = nn; ftypes = nt; }
                    if (p->cur.kind != TK_IDENT) break;
                    fnames[fc] = arena_strdup(p->arena, p->cur.value.str_val);
                    advance(p);
                    consume_colon(p);
                    ftypes[fc] = parse_type(p);
                    fc++;
                } while (consume(p, DL_COMMA));
            }
            expect_consume(p, DL_RBRACE, "'}'");
            variants[vc].field_names = fnames;
            variants[vc].types = ftypes;
            variants[vc].type_count = fc;
        }
        vc++;
        consume(p, DL_COMMA);
    }
    expect_consume(p, DL_RBRACE, "'}'");

    Stmt *s = new_stmt(p->arena, STMT_ENUM, loc);
    s->data.enum_stmt.name = name;
    s->data.enum_stmt.generic_params = gparams;
    s->data.enum_stmt.generic_count = gc;
    s->data.enum_stmt.variants = variants;
    s->data.enum_stmt.variant_count = vc;
    (void)derive; /* enum_stmt has no derive field yet */
    return s;
}

static Stmt *parse_trait_def(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);

    if (p->cur.kind != TK_IDENT) { rune_error(p->cur.loc, "expected trait name"); sync(p); return NULL; }
    char *name = arena_strdup(p->arena, p->cur.value.str_val);
    advance(p);

    int gc = 0, gcap = 4;
    char **gparams = NULL;
    if (p->cur.kind == OP_LT) {
        advance(p); gparams = arena_alloc(p->arena, sizeof(char*) * gcap);
        do {
            if (gc >= gcap) { gcap *= 2; char **np = arena_alloc(p->arena, sizeof(char*) * gcap); memcpy(np, gparams, sizeof(char*) * gc); gparams = np; }
            if (p->cur.kind != TK_IDENT) break;
            gparams[gc++] = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);
        } while (consume(p, DL_COMMA));
        expect_consume(p, OP_GT, "'>'");
    }

    int sc = 0, scap = 2;
    char **supertraits = NULL;
    if (consume_colon(p)) {
        supertraits = arena_alloc(p->arena, sizeof(char*) * scap);
        do {
            if (sc >= scap) { scap *= 2; char **ns = arena_alloc(p->arena, sizeof(char*) * scap); memcpy(ns, supertraits, sizeof(char*) * sc); supertraits = ns; }
            if (p->cur.kind != TK_IDENT) break;
            supertraits[sc++] = arena_strdup(p->arena, p->cur.value.str_val);
            advance(p);
        } while (consume(p, OP_PLUS));
    }

    expect_consume(p, DL_LBRACE, "'{'");

    int mc = 0, mcap = 8;
    TraitMethod *methods = arena_alloc(p->arena, sizeof(TraitMethod) * mcap);

    while (p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
        if (mc >= mcap) { mcap *= 2; TraitMethod *nm = arena_alloc(p->arena, sizeof(TraitMethod) * mcap); memcpy(nm, methods, sizeof(TraitMethod) * mc); methods = nm; }
        if (p->cur.kind != KW_FN) { rune_error(p->cur.loc, "expected 'fn' in trait"); break; }
        advance(p);
        if (p->cur.kind != TK_IDENT) { rune_error(p->cur.loc, "expected method name"); break; }
        methods[mc].name = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p);
        int pc = 0;
        methods[mc].params = parse_fn_params(p, &pc);
        methods[mc].param_count = pc;
        methods[mc].ret_type = parse_fn_ret_type(p);
        if (p->cur.kind == DL_LBRACE) {
            methods[mc].has_default_impl = true;
            methods[mc].default_body = parse_block(p);
        } else {
            methods[mc].has_default_impl = false;
            methods[mc].default_body = NULL;
            expect_semi(p);
        }
        mc++;
    }
    expect_consume(p, DL_RBRACE, "'}'");

    Stmt *s = new_stmt(p->arena, STMT_TRAIT, loc);
    s->data.trait_stmt.name = name;
    s->data.trait_stmt.generic_params = gparams;
    s->data.trait_stmt.generic_count = gc;
    s->data.trait_stmt.methods = methods;
    s->data.trait_stmt.method_count = mc;
    s->data.trait_stmt.supertraits = supertraits;
    s->data.trait_stmt.supertrait_count = sc;
    return s;
}

static Stmt *parse_impl_block(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);

    char *trait_name = NULL;
    Type *target_type = NULL;

    /* Optional generic params on impl */
    if (p->cur.kind == OP_LT) {
        advance(p);
        while (p->cur.kind != OP_GT && p->cur.kind != TK_EOF) advance(p);
        expect_consume(p, OP_GT, "'>'");
    }

    if (p->cur.kind == TK_IDENT) {
        char *first = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p);

        /* Generic args on trait: Trait<A> or Type<A> */
        if (p->cur.kind == OP_LT) {
            advance(p);
            while (p->cur.kind != OP_GT && p->cur.kind != TK_EOF) advance(p);
            expect_consume(p, OP_GT, "'>'");
        }

        if (p->cur.kind == KW_FOR) {
            trait_name = first;
            advance(p);
            target_type = parse_type(p);
        } else {
            /* Inherent impl: just the type name */
            target_type = new_type(p->arena, TY_UNKNOWN, loc);
            target_type->name = first;
        }
    } else {
        rune_error(p->cur.loc, "expected type name after 'impl'");
        sync(p); return NULL;
    }

    if (consume(p, KW_WHERE)) {
        while (p->cur.kind != DL_LBRACE && p->cur.kind != TK_EOF) advance(p);
    }

    expect_consume(p, DL_LBRACE, "'{'");

    int ic = 0, icap = 8;
    ImplItem *items = arena_alloc(p->arena, sizeof(ImplItem) * icap);

    while (p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
        if (ic >= icap) { icap *= 2; ImplItem *ni = arena_alloc(p->arena, sizeof(ImplItem) * icap); memcpy(ni, items, sizeof(ImplItem) * ic); items = ni; }
        consume(p, KW_PUB);
        if (p->cur.kind != KW_FN) { rune_error(p->cur.loc, "expected 'fn' in impl"); break; }
        Stmt *fn = parse_fn_def(p, false, false);
        if (fn) { items[ic].name = fn->data.fn_stmt.name; items[ic].fn_def = fn; ic++; }
    }
    expect_consume(p, DL_RBRACE, "'}'");

    Stmt *s = new_stmt(p->arena, STMT_IMPL, loc);
    s->data.impl_stmt.target_type = target_type;
    s->data.impl_stmt.trait_name = trait_name;
    s->data.impl_stmt.items = items;
    s->data.impl_stmt.item_count = ic;
    return s;
}

static Stmt *parse_extern_block(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);

    char *abi = NULL;
    if (p->cur.kind == TK_STR_LIT) {
        abi = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p);
    }

    expect_consume(p, DL_LBRACE, "'{'");

    int dc = 0, dcap = 8;
    Stmt **decls = arena_alloc(p->arena, sizeof(Stmt*) * dcap);

    while (p->cur.kind != DL_RBRACE && p->cur.kind != TK_EOF) {
        if (dc >= dcap) { dcap *= 2; Stmt **nd = arena_alloc(p->arena, sizeof(Stmt*) * dcap); memcpy(nd, decls, sizeof(Stmt*) * dc); decls = nd; }
        consume(p, KW_PUB);
        if (p->cur.kind == KW_FN) {
            /* Extern fn declarations have no body (signatures only) */
            Stmt *fn = parse_fn_def(p, false, true);
            if (fn) { decls[dc++] = fn; }
        } else {
            rune_error(p->cur.loc, "expected 'fn' in extern block");
            advance(p);
        }
    }
    expect_consume(p, DL_RBRACE, "'}'");

    Stmt *s = new_stmt(p->arena, STMT_EXTERN_BLOCK, loc);
    s->data.extern_block.decls = decls;
    s->data.extern_block.count = dc;
    s->data.extern_block.abi = abi;
    return s;
}

static Stmt *parse_derive_attr(Parser *p) {
    SrcLoc loc = p->cur.loc;
    /* Called AFTER '@' has been consumed by caller.
       So cur token should be KW_DERIVE. */
    if (!consume(p, KW_DERIVE)) {
        rune_error(p->cur.loc, "expected 'derive' after '@'");
        return NULL;
    }
    expect_consume(p, DL_LPAREN, "'('");
    int tc = 0, tcap = 4;
    char **traits = arena_alloc(p->arena, sizeof(char*) * tcap);
    do {
        if (tc >= tcap) { tcap *= 2; char **nt = arena_alloc(p->arena, sizeof(char*) * tcap); memcpy(nt, traits, sizeof(char*) * tc); traits = nt; }
        if (p->cur.kind != TK_IDENT) { rune_error(p->cur.loc, "expected trait name in @derive"); break; }
        traits[tc++] = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p);
    } while (consume(p, DL_COMMA));
    expect_consume(p, DL_RPAREN, "')'");
    Stmt *s = new_stmt(p->arena, STMT_DERIVE, loc);
    s->data.derive_stmt.traits = traits;
    s->data.derive_stmt.count = tc;
    return s;
}

static Stmt *parse_macro_def(Parser *p) {
    SrcLoc loc = p->cur.loc;
    /* Called AFTER '@' has been consumed by caller. cur token is KW_MACRO. */
    if (!consume(p, KW_MACRO)) {
        rune_error(p->cur.loc, "expected 'macro' after '@'");
        return NULL;
    }
    if (p->cur.kind != TK_IDENT) { rune_error(p->cur.loc, "expected macro name"); sync(p); return NULL; }
    char *name = arena_strdup(p->arena, p->cur.value.str_val);
    advance(p);

    expect_consume(p, DL_LPAREN, "'('");
    int pc = 0, pcap = 4;
    char **params = arena_alloc(p->arena, sizeof(char*) * pcap);
    if (p->cur.kind != DL_RPAREN) {
        do {
            if (pc >= pcap) { pcap *= 2; char **np = arena_alloc(p->arena, sizeof(char*) * pcap); memcpy(np, params, sizeof(char*) * pc); params = np; }
            /* $name:kind or just $name */
            /* The '$' prefix... lexer may emit it differently. For now, consume the identifier directly. */
            if (p->cur.kind == TK_IDENT) {
                params[pc] = arena_strdup(p->arena, p->cur.value.str_val);
                advance(p);
                /* Optional :kind */
                if (consume_colon(p) && p->cur.kind == TK_IDENT) {
                    /* kind: expr, ident, ty, pat, stmt, tt */
                    advance(p);
                }
                pc++;
            } else {
                rune_error(p->cur.loc, "expected macro parameter");
                break;
            }
        } while (consume(p, DL_COMMA));
    }
    expect_consume(p, DL_RPAREN, "')'");

    Stmt *body = parse_block(p);
    Stmt *s = new_stmt(p->arena, STMT_MACRO, loc);
    s->data.macro_stmt.name = name;
    s->data.macro_stmt.params = params;
    s->data.macro_stmt.param_count = pc;
    s->data.macro_stmt.body = body;
    return s;
}

static Stmt *parse_import_stmt(Parser *p) {
    SrcLoc loc = p->cur.loc;
    advance(p);

    char *path = NULL;
    char *alias = NULL;

    if (p->cur.kind == TK_STR_LIT) {
        /* Path import: import "path/to/lib.glk" [as alias] */
        path = arena_strdup(p->arena, p->cur.value.str_val);
        advance(p);
        if (p->cur.kind == KW_AS) {
            advance(p);
            if (p->cur.kind == TK_IDENT) { alias = arena_strdup(p->arena, p->cur.value.str_val); advance(p); }
        }
    } else if (p->cur.kind == TK_IDENT) {
        /* Bare import: import out, fs, json  — comma separated native modules */
        StrBuf sb; sb_init(&sb);
        while (p->cur.kind == TK_IDENT) {
            if (sb.len > 0) sb_append_char(&sb, ',');
            sb_append(&sb, p->cur.value.str_val);
            advance(p);
            if (p->cur.kind == DL_COMMA) {
                sb_append_char(&sb, ',');
                advance(p);
            } else {
                break;
            }
        }
        path = arena_strdup(p->arena, sb.data);
        sb_free(&sb);
    } else {
        rune_error(p->cur.loc, "expected import path"); sync(p); return NULL;
    }
    expect_semi(p);

    Stmt *s = new_stmt(p->arena, STMT_IMPORT, loc);
    s->data.import_stmt.path = path;
    s->data.import_stmt.alias = alias;
    return s;
}

/*===================================================================
 *  TOP-LEVEL ITEM DISPATCH
 *===================================================================*/

static Stmt *parse_top_level_item(Parser *p) {
    SrcLoc loc = p->cur.loc;

    /* @derive(...) or @macro name() */
    if (p->cur.kind == DL_AT) {
        advance(p); /* consume '@' */
        TokenKind after_at = p->cur.kind;
        if (after_at == KW_DERIVE) {
            Stmt *derive = parse_derive_attr(p);
            if (p->cur.kind == KW_STRUCT) return parse_struct_def(p, derive, false);
            if (p->cur.kind == KW_ENUM)   return parse_enum_def(p, derive);
            rune_error(p->cur.loc, "expected struct or enum after @derive");
            return NULL;
        } else if (after_at == KW_MACRO) {
            return parse_macro_def(p);
        } else {
            rune_error(p->cur.loc, "expected 'derive' or 'macro' after '@'");
            return NULL;
        }
    }

    /* #[repr(C)] outer attribute */
    if (p->cur.kind == DL_HASH_LBRACKET) {
        advance(p); /* consume '#[' */
        bool is_repr_c = false;
        if (p->cur.kind == TK_IDENT && strcmp(p->cur.value.str_val, "repr") == 0) {
            advance(p);
            expect_consume(p, DL_LPAREN, "'('");
            if (p->cur.kind == TK_IDENT) {
                if (strcmp(p->cur.value.str_val, "C") == 0) is_repr_c = true;
                advance(p);
            }
            expect_consume(p, DL_RPAREN, "')'");
        }
        expect_consume(p, DL_RBRACKET, "']'");
        if (p->cur.kind == KW_STRUCT) return parse_struct_def(p, NULL, is_repr_c);
        rune_error(p->cur.loc, "expected struct after #[repr(C)]");
        return NULL;
    }

    /* pub prefix */
    bool is_pub = consume(p, KW_PUB);

    switch (p->cur.kind) {
    case KW_FN:     return parse_fn_def(p, is_pub, false);
    case KW_STRUCT: return parse_struct_def(p, NULL, false);
    case KW_ENUM:   return parse_enum_def(p, NULL);
    case KW_TRAIT:  return parse_trait_def(p);
    case KW_IMPL:   return parse_impl_block(p);
    case KW_EXTERN: return parse_extern_block(p);
    case KW_IMPORT: return parse_import_stmt(p);
    case KW_MOD:
        advance(p);
        if (p->cur.kind == TK_IDENT) advance(p);
        expect_semi(p);
        return NULL;
    default:
        rune_error(loc, "unexpected token %s at top level", token_kind_name(p->cur.kind));
        sync(p);
        return NULL;
    }
}

/*===================================================================
 *  MODULE PARSING
 *===================================================================*/

static void parse_module_items(Parser *p, Stmt ***out_items, int *out_count) {
    int cap = 16;
    Stmt **items = arena_alloc(p->arena, sizeof(Stmt*) * cap);
    int count = 0;

    advance(p);
    while (p->cur.kind == TK_NEWLINE) advance_noskip(p);

    while (p->cur.kind != TK_EOF) {
        if (p->cur.kind == DL_SEMICOLON) { advance(p); continue; }

        Stmt *item = parse_top_level_item(p);
        if (item) {
            if (count >= cap) {
                cap *= 2;
                Stmt **ni = arena_alloc(p->arena, sizeof(Stmt*) * cap);
                memcpy(ni, items, sizeof(Stmt*) * count);
                items = ni;
            }
            items[count++] = item;
        }
        while (p->cur.kind == DL_SEMICOLON) advance(p);
    }

    *out_items = items;
    *out_count = count;
}

/*===================================================================
 *  PUBLIC API
 *===================================================================*/

Module *rune_parse(const char *source, const char *filename, Arena *arena) {
    Parser p;
    memset(&p, 0, sizeof(p));
    p.lexer = lexer_new(source, filename);
    p.arena = arena;

    Module *mod = arena_alloc(arena, sizeof(Module));
    memset(mod, 0, sizeof(Module));
    mod->arena = arena;

    if (filename) {
        const char *base = strrchr(filename, '/');
        if (!base) base = strrchr(filename, '\\');
        if (base) base++; else base = filename;
        const char *dot = strrchr(base, '.');
        if (dot) {
            size_t len = dot - base;
            char *name = arena_alloc(arena, len + 1);
            memcpy(name, base, len);
            name[len] = '\0';
            mod->name = name;
        } else {
            mod->name = arena_strdup(arena, base);
        }
        mod->file_path = arena_strdup(arena, filename);
    } else {
        mod->name = arena_strdup(arena, "<source>");
    }

    parse_module_items(&p, &mod->items, &mod->item_count);
    lexer_free(p.lexer);

    if (p.error_count > 0) {
        fprintf(stderr, "parse: %d error(s) in '%s'\n", p.error_count,
                filename ? filename : "<source>");
    }

    return mod;
}

Module *rune_parse_file(const char *filepath, Arena *arena) {
    FILE *f = fopen(filepath, "rb");
    if (!f) {
        fprintf(stderr, "error: cannot open file '%s'\n", filepath);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *source = arena_alloc(arena, fsize + 1);
    if (!source) { fclose(f); return NULL; }
    size_t nread = fread(source, 1, fsize, f);
    source[nread] = '\0';
    fclose(f);
    return rune_parse(source, filepath, arena);
}
