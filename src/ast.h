/*=== ast.h — Abstract Syntax Tree nodes for Rune ===*/

#ifndef RUNE_AST_H
#define RUNE_AST_H

#include "rune_core.h"
#include "token.h"

/* Forward declarations */
typedef struct AstNode AstNode;
typedef struct Type    Type;
typedef struct Stmt    Stmt;
typedef struct Expr    Expr;
typedef struct Pattern Pattern;

/*=== AST Node kinds ===*/
typedef enum {
    /* Statements */
    STMT_LET, STMT_EXPR, STMT_RETURN, STMT_IF, STMT_WHILE,
    STMT_FOR, STMT_MATCH, STMT_BLOCK, STMT_ZONE,
    STMT_RESOURCE_ZONE, STMT_TRIVIAL_ZONE,
    STMT_SPAWN, STMT_SELECT, STMT_IMPORT,
    STMT_STRUCT, STMT_ENUM, STMT_TRAIT, STMT_IMPL,
    STMT_FN, STMT_EXTERN_BLOCK, STMT_MACRO,
    STMT_DERIVE, STMT_TRY,
    STMT_SWITCH, STMT_BREAK, STMT_CONTINUE, STMT_THROW,

    /* Expressions */
    EXPR_INT, EXPR_FLOAT, EXPR_STR, EXPR_CHAR, EXPR_BOOL,
    EXPR_IDENT, EXPR_BINARY, EXPR_UNARY, EXPR_CALL,
    EXPR_DOT, EXPR_INDEX, EXPR_MEMBER,
    EXPR_IF, EXPR_MATCH, EXPR_BLOCK,
    EXPR_LAMBDA, EXPR_NEW, EXPR_CAST,
    EXPR_ARRAY_LIT, EXPR_MAP_LIT, EXPR_STRUCT_LIT,
    EXPR_ENUM_VARIANT, EXPR_RANGE, EXPR_QUESTION,
    EXPR_AS, EXPR_IS, EXPR_NULL,
    EXPR_MACRO_INVOKE,

    /* Patterns */
    PAT_WILD, PAT_IDENT, PAT_INT, PAT_FLOAT, PAT_STR,
    PAT_BOOL, PAT_ENUM, PAT_STRUCT, PAT_OR, PAT_RANGE,

    /* Types */
    TYPE_PRIM, TYPE_PTR, TYPE_REF, TYPE_OWNED,
    TYPE_ARRAY, TYPE_MAP, TYPE_FN, TYPE_ENUM,
    TYPE_STRUCT, TYPE_TRAIT, TYPE_GENERIC,
    TYPE_TUPLE, TYPE_SELF,
} AstKind;

/*=== Type representation ===*/
typedef enum {
    TY_VOID, TY_BOOL, TY_I8, TY_I16, TY_I32, TY_I64,
    TY_U8, TY_U16, TY_U32, TY_U64,
    TY_F32, TY_F64, TY_STR, TY_CHAR, TY_USIZE,
    TY_PTR, TY_REF, TY_MUT_REF, TY_OWNED, TY_BOX,
    TY_ARRAY, TY_MAP, TY_SLICE,
    TY_FN, TY_ENUM, TY_STRUCT, TY_TRAIT,
    TY_GENERIC, TY_TUPLE, TY_ERROR, TY_UNKNOWN,
    TY_NULL, TY_SELF,
} TypeKind;

struct Type {
    TypeKind kind;
    SrcLoc   loc;
    char    *name;        // user-visible name

    // Sub-types (for compound types)
    Type    *inner;       // Ptr, Ref, Owned, Array, Slice inner type
    Type    *key_type;    // Map key type
    Type    *val_type;    // Map value type
    Type    *ret_type;    // Fn return type
    Type   **params;      // Fn param types
    int      param_count;

    // Struct/Enum fields
    struct {
        char **names;
        Type **types;
        int    count;
        bool   has_defaults; // for enum variants with data
    } fields;

    // Trait methods
    struct {
        char  **names;
        Type  **sig_types;  // function types
        int     count;
    } methods;

    // Generic parameters
    char **generic_params;
    int    generic_count;

    // Trait bounds on this type
    char **trait_bounds;
    int    trait_bound_count;

    // For trait objects
    Type  *trait_type;

    // Memory layout
    size_t size;
    size_t align;
    bool   is_copy;      // trivially copyable
    bool   needs_drop;   // has Drop impl
    bool   is_sync;      // safe to share across fibers
    bool   is_send;      // safe to move across fibers

    Type   *next;        // linked list in type table
};

/*=== Base AST node header ===*/
struct AstNode {
    AstKind kind;
    SrcLoc  loc;
    Type   *resolved_type; // filled by type checker
};

/*=== Statements ===*/
struct Stmt {
    AstNode base;

    union {
        /* STMT_LET */
        struct { char *name; Type *annotated_type; Expr *init; bool is_mut; } let_stmt;
        /* STMT_EXPR */
        struct { Expr *expr; } expr_stmt;
        /* STMT_RETURN */
        struct { Expr *value; } return_stmt;
        /* STMT_IF */
        struct { Expr *cond; Stmt *then_block; Stmt *else_block; } if_stmt;
        /* STMT_WHILE */
        struct { Expr *cond; Stmt *body; } while_stmt;
        /* STMT_FOR */
        struct { char *var; Expr *iter; Stmt *body; } for_stmt;
        /* STMT_MATCH */
        struct { Expr *target; struct MatchArm *arms; int arm_count; } match_stmt;
        /* STMT_BLOCK */
        struct { Stmt **stmts; int count; } block_stmt;
        /* STMT_ZONE / STMT_RESOURCE_ZONE / STMT_TRIVIAL_ZONE */
        struct { char *name; Stmt *body; bool is_resource; bool is_trivial; } zone_stmt;
        /* STMT_SPAWN */
        struct { Expr *call; } spawn_stmt;
        /* STMT_SELECT */
        struct { struct SelectArm *arms; int count; } select_stmt;
        /* STMT_IMPORT */
        struct { char *path; char *alias; } import_stmt;
        /* STMT_STRUCT */
        struct { char *name; char **generic_params; int generic_count;
                 struct StructField *fields; int field_count;
                 char **derive_traits; int derive_count; } struct_stmt;
        /* STMT_ENUM */
        struct { char *name; char **generic_params; int generic_count;
                 struct EnumVariant *variants; int variant_count; } enum_stmt;
        /* STMT_TRAIT */
        struct { char *name; char **generic_params; int generic_count;
                 struct TraitMethod *methods; int method_count;
                 char **supertraits; int supertrait_count; } trait_stmt;
        /* STMT_IMPL */
        struct { Type *target_type; char *trait_name;
                 struct ImplItem *items; int item_count; } impl_stmt;
        /* STMT_FN */
        struct { char *name; char **generic_params; int generic_count;
                 struct FnParam *params; int param_count;
                 Type *ret_type; Stmt *body;
                 bool is_pub; bool is_async; bool is_extern; } fn_stmt;
        /* STMT_EXTERN_BLOCK */
        struct { Stmt **decls; int count; char *abi; } extern_block;
        /* STMT_MACRO */
        struct { char *name; char **params; int param_count; Stmt *body; } macro_stmt;
        /* STMT_DERIVE */
        struct { char **traits; int count; Stmt *target; } derive_stmt;
        /* STMT_TRY */
        struct { Stmt *body; struct CatchArm *catches; int catch_count; } try_stmt;
        /* STMT_SWITCH */
        struct { Expr *tag; struct SwitchCase *cases; int case_count; Stmt *default_body; } switch_stmt;
        /* STMT_BREAK */
        struct { int dummy; } break_stmt;
        /* STMT_CONTINUE */
        struct { int dummy; } continue_stmt;
        /* STMT_THROW */
        struct { Expr *value; } throw_stmt;
    } data;
};

/*=== Expressions ===*/
struct Expr {
    AstNode base;

    union {
        /* Literals */
        struct { int64_t val; } int_expr;
        struct { double val; } float_expr;
        struct { char *val; } str_expr;
        struct { char val; } char_expr;
        struct { bool val; } bool_expr;
        struct { void *null; } null_expr;
        /* EXPR_IDENT */
        struct { char *name; } ident_expr;
        /* EXPR_BINARY */
        struct { TokenKind op; Expr *left; Expr *right; } binary_expr;
        /* EXPR_UNARY */
        struct { TokenKind op; Expr *operand; } unary_expr;
        /* EXPR_CALL */
        struct { Expr *callee; Expr **args; int arg_count; } call_expr;
        /* EXPR_DOT */
        struct { Expr *object; char *member; } dot_expr;
        /* EXPR_INDEX */
        struct { Expr *object; Expr *index; } index_expr;
        /* EXPR_MEMBER (enum::variant) */
        struct { char *enum_name; char *variant; } member_expr;
        /* EXPR_IF (ternary) */
        struct { Expr *cond; Expr *then_expr; Expr *else_expr; } if_expr;
        /* EXPR_BLOCK */
        struct { Stmt **stmts; int count; Expr *final_expr; } block_expr;
        /* EXPR_LAMBDA */
        struct { struct FnParam *params; int param_count;
                 Type *ret_type; Expr *body; bool is_move; bool is_ref; bool is_copy; } lambda_expr;
        /* EXPR_NEW (heap allocation) */
        struct { Type *alloc_type; Expr **args; int arg_count; char *zone_name; } new_expr;
        /* EXPR_CAST */
        struct { Expr *expr; Type *target_type; } cast_expr;
        /* EXPR_ARRAY_LIT */
        struct { Expr **elements; int count; } array_lit;
        /* EXPR_MAP_LIT */
        struct { Expr **keys; Expr **vals; int count; } map_lit;
        /* EXPR_STRUCT_LIT */
        struct { char *struct_name; char **field_names; Expr **field_vals; int field_count; } struct_lit;
        /* EXPR_ENUM_VARIANT */
        struct { char *enum_name; char *variant; Expr **args; int arg_count; } enum_variant;
        /* EXPR_RANGE */
        struct { Expr *start; Expr *end; bool inclusive; } range_expr;
        /* EXPR_QUESTION (?) */
        struct { Expr *inner; } question_expr;
        /* EXPR_AS */
        struct { Expr *expr; Type *target_type; } as_expr;
        /* EXPR_IS */
        struct { Expr *expr; Type *check_type; } is_expr;
        /* EXPR_MACRO_INVOKE */
        struct { char *name; Expr **args; int arg_count; } macro_invoke_expr;
    } data;
};

/*=== Patterns ===*/
struct Pattern {
    AstNode base;
    union {
        struct { /* wild */ } wild;
        struct { char *name; } ident;
        struct { int64_t val; } int_pat;
        struct { double val; } float_pat;
        struct { char *val; } str_pat;
        struct { bool val; } bool_pat;
        struct { char *enum_name; char *variant; char **bindings; int bind_count; } enum_pat;
        struct { char *struct_name; struct { char *field; Pattern *pat; } *fields; int count; } struct_pat;
        struct { Pattern *left; Pattern *right; } or_pat;
        struct { Pattern *start; Pattern *end; } range_pat;
    } data;
};

/*=== Auxiliary structures ===*/
typedef struct FnParam {
    char *name;
    Type *type;
    bool  has_default;
    Expr *default_val;
} FnParam;

typedef struct StructField {
    char *name;
    Type *type;
    bool  is_pub;
    Expr *default_val;
} StructField;

typedef struct EnumVariant {
    char   *name;
    Type  **types;     // associated data types
    char  **field_names;
    int     type_count;
} EnumVariant;

typedef struct TraitMethod {
    char  *name;
    FnParam *params;
    int     param_count;
    Type   *ret_type;
    bool    has_default_impl;
    Stmt   *default_body;
} TraitMethod;

typedef struct ImplItem {
    char   *name;
    Stmt   *fn_def;
} ImplItem;

typedef struct MatchArm {
    Pattern *pat;
    Expr    *guard;
    Stmt    *body;
} MatchArm;

typedef struct SelectArm {
    Expr  *channel_expr;
    char  *bind_name;
    Stmt  *body;
} SelectArm;

typedef struct CatchArm {
    char   *bind_name;
    Type   *error_type;
    Stmt   *body;
} CatchArm;

typedef struct SwitchCase {
    Expr  **values;
    int     value_count;
    Stmt   *body;
} SwitchCase;

/*=== Module (top-level compilation unit) ===*/
typedef struct Module {
    char   *name;
    char   *file_path;
    Stmt  **items;
    int     item_count;
    Arena  *arena; // module-local arena
    struct Module *next;
} Module;

#endif /* RUNE_AST_H */
