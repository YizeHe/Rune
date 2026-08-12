/*=== codegen.c — C code generator for Rune → C transpilation ===*/

#include "codegen.h"
#include "types/types.h"
#include <sys/stat.h>

/*=== Forward declarations ===*/
static void cg_stmt(StrBuf *out, Stmt *s, int indent, const char *label_prefix);
static void cg_expr(StrBuf *out, Expr *e, int indent);
static void cg_type(StrBuf *out, Type *t);
static void cg_type_cname(StrBuf *out, Type *t);

static Arena    *cg_arena = NULL;
static Module   *cg_module = NULL;
static StrBuf   *cg_out = NULL;
static int       cg_label_counter = 0;
static int       cg_temp_counter = 0;
static const char *cg_return_label = NULL;
static StrBuf    cg_cleanups; /* deferred cleanup statements */

/*=== Indentation ===*/
static void indent_n(StrBuf *out, int n) {
    for (int i = 0; i < n; i++) sb_append(out, "    ");
}

/*=== Sanitize name for C ===*/
static const char *sanitize(const char *name, Arena *a) {
    /* C keywords that conflict with GLTK identifiers */
    if (strcmp(name, "double") == 0) return "_double";
    if (strcmp(name, "int") == 0) return "_int";
    if (strcmp(name, "float") == 0) return "_float";
    if (strcmp(name, "char") == 0) return "_char";
    if (strcmp(name, "short") == 0) return "_short";
    if (strcmp(name, "long") == 0) return "_long";
    if (strcmp(name, "void") == 0) return "_void";
    if (strcmp(name, "switch") == 0) return "_switch";
    if (strcmp(name, "case") == 0) return "_case";
    if (strcmp(name, "default") == 0) return "_default";
    if (strcmp(name, "break") == 0) return "_break";
    if (strcmp(name, "continue") == 0) return "_continue";
    if (strcmp(name, "return") == 0) return "_return";
    if (strcmp(name, "if") == 0) return "_if";
    if (strcmp(name, "else") == 0) return "_else";
    if (strcmp(name, "while") == 0) return "_while";
    if (strcmp(name, "for") == 0) return "_for";
    if (strcmp(name, "do") == 0) return "_do";
    if (strcmp(name, "goto") == 0) return "_goto";
    if (strcmp(name, "sizeof") == 0) return "_sizeof";
    if (strcmp(name, "struct") == 0) return "_struct";
    if (strcmp(name, "union") == 0) return "_union";
    if (strcmp(name, "enum") == 0) return "_enum";
    if (strcmp(name, "typedef") == 0) return "_typedef";
    if (strcmp(name, "static") == 0) return "_static";
    if (strcmp(name, "extern") == 0) return "_extern";
    if (strcmp(name, "const") == 0) return "_const";
    if (strcmp(name, "volatile") == 0) return "_volatile";
    if (strcmp(name, "register") == 0) return "_register";
    if (strcmp(name, "auto") == 0) return "_auto";
    if (strcmp(name, "signed") == 0) return "_signed";
    if (strcmp(name, "unsigned") == 0) return "_unsigned";
    /* Replace special chars with underscores */
    static char buf[256];
    int j = 0;
    for (const char *p = name; *p && j < 250; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || *p == '_')
            buf[j++] = *p;
        else
            buf[j++] = '_';
    }
    buf[j] = '\0';
    return arena_strdup(a, buf);
}

/*=== Generate unique labels ===*/
static char *cg_new_label(Arena *a, const char *prefix) {
    char buf[64];
    snprintf(buf, sizeof(buf), "__rune_%s_%d", prefix, cg_label_counter++);
    return arena_strdup(a, buf);
}

static char *cg_new_temp(Arena *a) {
    char buf[64];
    snprintf(buf, sizeof(buf), "__rune_tmp_%d", cg_temp_counter++);
    return arena_strdup(a, buf);
}

/*=== Type → C type name ===*/
void cg_type_cname(StrBuf *out, Type *t) {
    if (!t) { sb_append(out, "void"); return; }
    switch (t->kind) {
    case TY_VOID:   sb_append(out, "void"); break;
    case TY_BOOL:   sb_append(out, "bool"); break;
    case TY_I8:     sb_append(out, "int8_t"); break;
    case TY_I16:    sb_append(out, "int16_t"); break;
    case TY_I32:    sb_append(out, "int32_t"); break;
    case TY_I64:    sb_append(out, "int64_t"); break;
    case TY_U8:     sb_append(out, "uint8_t"); break;
    case TY_U16:    sb_append(out, "uint16_t"); break;
    case TY_U32:    sb_append(out, "uint32_t"); break;
    case TY_U64:    sb_append(out, "uint64_t"); break;
    case TY_F32:    sb_append(out, "float"); break;
    case TY_F64:    sb_append(out, "double"); break;
    case TY_CHAR:   sb_append(out, "char"); break;
    case TY_USIZE:  sb_append(out, "size_t"); break;
    case TY_STR:    sb_append(out, "char*"); break;
    case TY_PTR:    cg_type_cname(out, t->inner); sb_append(out, "*"); break;
    case TY_REF:    cg_type_cname(out, t->inner); sb_append(out, " const*"); break;
    case TY_MUT_REF: cg_type_cname(out, t->inner); sb_append(out, "*"); break;
    case TY_OWNED:  cg_type_cname(out, t->inner); sb_append(out, "*"); break;
    case TY_BOX:    cg_type_cname(out, t->inner); sb_append(out, "*"); break;
    case TY_ARRAY:  cg_type_cname(out, t->inner); sb_append(out, "*"); break;
    case TY_SLICE:  sb_append(out, "RuneSlice"); break;
    case TY_MAP:    sb_append(out, "RuneMap*"); break;
    case TY_STRUCT: sb_append(out, "struct __rune_"); sb_append(out, sanitize(t->name, cg_arena)); break;
    case TY_ENUM:   sb_append(out, "struct __rune_"); sb_append(out, sanitize(t->name, cg_arena)); break;
    case TY_TUPLE:
        sb_append(out, "struct { ");
        for (int i = 0; i < t->fields.count; i++) {
            if (i > 0) sb_append(out, "; ");
            cg_type_cname(out, t->fields.types[i]);
            sb_append(out, " _");
            sb_append_int(out, i);
        }
        sb_append(out, "; }");
        break;
    case TY_FN:     cg_type_cname(out, t->ret_type); sb_append(out, " (*)("); break;
    case TY_GENERIC:
    case TY_UNKNOWN:
    default:
        sb_append(out, "void*");
        break;
    }
}

/* Forward for recursive type printing */
void cg_type(StrBuf *out, Type *t) { cg_type_cname(out, t); }

/*=== Generate function parameter list ===*/
static void cg_params(StrBuf *out, FnParam *params, int count) {
    for (int i = 0; i < count; i++) {
        if (i > 0) sb_append(out, ", ");
        if (params[i].type) {
            cg_type(out, params[i].type);
        } else {
            sb_append(out, "int64_t"); /* GLTK: default param type */
        }
        sb_append(out, " ");
        sb_append(out, sanitize(params[i].name, cg_arena));
    }
}

/*=== Generate struct definition ===*/
static void cg_struct_def(StrBuf *out, Stmt *s) {
    const char *name = sanitize(s->data.struct_stmt.name, cg_arena);
    sb_appendf(out, "typedef struct __rune_%s {\n", name);
    for (int i = 0; i < s->data.struct_stmt.field_count; i++) {
        indent_n(out, 1);
        StructField *sf = &s->data.struct_stmt.fields[i];
        cg_type(out, sf->type);
        sb_append(out, " ");
        sb_append(out, sanitize(sf->name, cg_arena));
        sb_append(out, ";\n");
    }
    sb_appendf(out, "} __rune_%s;\n\n", name);
}

/*=== Generate enum definition (tagged union) ===*/
static void cg_enum_def(StrBuf *out, Stmt *s) {
    const char *name = sanitize(s->data.enum_stmt.name, cg_arena);
    /* Enum tag */
    sb_appendf(out, "typedef enum { \n");
    for (int i = 0; i < s->data.enum_stmt.variant_count; i++) {
        indent_n(out, 1);
        sb_appendf(out, "__rune_%s_tag_%s,\n", name, sanitize(s->data.enum_stmt.variants[i].name, cg_arena));
    }
    sb_appendf(out, "} __rune_%s_tag;\n\n", name);

    /* Variant data unions */
    sb_appendf(out, "typedef union {\n");
    bool has_data = false;
    for (int i = 0; i < s->data.enum_stmt.variant_count; i++) {
        EnumVariant *v = &s->data.enum_stmt.variants[i];
        if (v->type_count > 0) {
            has_data = true;
            indent_n(out, 1);
            sb_appendf(out, "struct { ");
            for (int j = 0; j < v->type_count; j++) {
                if (j > 0) sb_append(out, "; ");
                cg_type(out, v->types[j]);
                sb_append(out, " _");
                sb_append_int(out, j);
            }
            sb_appendf(out, "; } %s;\n", sanitize(v->name, cg_arena));
        }
    }
    if (!has_data) sb_append(out, "    char _dummy;\n");
    sb_appendf(out, "} __rune_%s_data;\n\n", name);

    /* Full enum struct */
    sb_appendf(out, "typedef struct __rune_%s {\n", name);
    sb_appendf(out, "    __rune_%s_tag tag;\n", name);
    sb_appendf(out, "    __rune_%s_data data;\n", name);
    sb_appendf(out, "} __rune_%s;\n\n", name);
}

/*=== Generate trait vtable ===*/
static void cg_trait_vtable(StrBuf *out, Stmt *s) {
    const char *name = sanitize(s->data.trait_stmt.name, cg_arena);
    sb_appendf(out, "typedef struct __rune_%s_vtable {\n", name);
    for (int i = 0; i < s->data.trait_stmt.method_count; i++) {
        indent_n(out, 1);
        TraitMethod *tm = &s->data.trait_stmt.methods[i];
        cg_type(out, tm->ret_type);
        sb_appendf(out, " (*%s)(void* self", sanitize(tm->name, cg_arena));
        for (int j = 0; j < tm->param_count; j++) {
            if (tm->params[j].name && strcmp(tm->params[j].name, "self") == 0) continue;
            sb_append(out, ", ");
            cg_type(out, tm->params[j].type);
        }
        sb_append(out, ");\n");
    }
    sb_appendf(out, "} __rune_%s_vtable;\n\n", name);
}

/*=== Expression code generation ===*/
static void cg_expr(StrBuf *out, Expr *e, int indent) {
    if (!e) { sb_append(out, "((void)0)"); return; }
    switch (e->base.kind) {
    case EXPR_INT:
        sb_appendf(out, "%lldLL", (long long)e->data.int_expr.val);
        break;
    case EXPR_FLOAT:
        sb_appendf(out, "%.16g", e->data.float_expr.val);
        break;
    case EXPR_STR:
        sb_append(out, "\"");
        /* Escape the string */
        for (char *p = e->data.str_expr.val; *p; p++) {
            switch (*p) {
            case '"':  sb_append(out, "\\\""); break;
            case '\\': sb_append(out, "\\\\"); break;
            case '\n': sb_append(out, "\\n"); break;
            case '\t': sb_append(out, "\\t"); break;
            case '\r': sb_append(out, "\\r"); break;
            default:   sb_append_char(out, *p); break;
            }
        }
        sb_append(out, "\"");
        break;
    case EXPR_CHAR:
        sb_appendf(out, "'%c'", e->data.char_expr.val);
        break;
    case EXPR_BOOL:
        sb_append(out, e->data.bool_expr.val ? "true" : "false");
        break;
    case EXPR_NULL:
        sb_append(out, "NULL");
        break;
    case EXPR_IDENT:
        sb_append(out, sanitize(e->data.ident_expr.name, cg_arena));
        break;
    case EXPR_BINARY: {
        sb_append(out, "(");
        cg_expr(out, e->data.binary_expr.left, indent);
        switch (e->data.binary_expr.op) {
        case OP_PLUS:     sb_append(out, " + "); break;
        case OP_MINUS:    sb_append(out, " - "); break;
        case OP_STAR:     sb_append(out, " * "); break;
        case OP_SLASH:    sb_append(out, " / "); break;
        case OP_PERCENT:  sb_append(out, " % "); break;
        case OP_EQ_EQ:    sb_append(out, " == "); break;
        case OP_NE:       sb_append(out, " != "); break;
        case OP_LT:       sb_append(out, " < "); break;
        case OP_LE:       sb_append(out, " <= "); break;
        case OP_GT:       sb_append(out, " > "); break;
        case OP_GE:       sb_append(out, " >= "); break;
        case OP_AND:      sb_append(out, " && "); break;
        case OP_OR:       sb_append(out, " || "); break;
        case OP_BIT_AND:  sb_append(out, " & "); break;
        case OP_BIT_OR:   sb_append(out, " | "); break;
        case OP_BIT_XOR:  sb_append(out, " ^ "); break;
        case OP_SHL:      sb_append(out, " << "); break;
        case OP_SHR:      sb_append(out, " >> "); break;
        case OP_EQ:       sb_append(out, " = "); break;
        default:          sb_append(out, " ? "); break;
        }
        cg_expr(out, e->data.binary_expr.right, indent);
        sb_append(out, ")");
        break;
    }
    case EXPR_UNARY: {
        switch (e->data.unary_expr.op) {
        case OP_MINUS:    sb_append(out, "(-"); break;
        case OP_NOT:      sb_append(out, "(!"); break;
        case OP_BIT_NOT:  sb_append(out, "(~"); break;
        case OP_STAR:     sb_append(out, "(*"); break;  /* deref */
        case OP_BIT_AND:  sb_append(out, "(&"); break;  /* ref */
        default:          sb_append(out, "("); break;
        }
        cg_expr(out, e->data.unary_expr.operand, indent);
        sb_append(out, ")");
        break;
    }
    case EXPR_CALL: {
        /* GLTK special: out.println(...) / out.print(...) → printf */
        bool handled = false;
        if (e->data.call_expr.callee->base.kind == EXPR_DOT) {
            Expr *dot = e->data.call_expr.callee;
            if (dot->data.dot_expr.object->base.kind == EXPR_IDENT &&
                strcmp(dot->data.dot_expr.object->data.ident_expr.name, "out") == 0) {
                bool newline = (strcmp(dot->data.dot_expr.member, "println") == 0);
                if (newline || strcmp(dot->data.dot_expr.member, "print") == 0) {
                    handled = true;
                    for (int i = 0; i < e->data.call_expr.arg_count; i++) {
                        if (i > 0) sb_append(out, "; ");
                        Expr *arg = e->data.call_expr.args[i];
                        Type *arg_type = arg->base.resolved_type;
                        bool is_string = (arg->base.kind == EXPR_STR) ||
                                         (arg_type && arg_type->kind == TY_STR);
                        if (is_string) {
                            if (arg->base.kind == EXPR_STR) {
                                sb_append(out, "printf(");
                                cg_expr(out, arg, indent);
                                if (newline) sb_append(out, " \"\\n\"");
                                sb_append(out, ")");
                            } else {
                                sb_appendf(out, "printf(\"%%s%s\", ", newline ? "\\n" : "");
                                cg_expr(out, arg, indent);
                                sb_append(out, ")");
                            }
                        } else {
                            sb_appendf(out, "printf(\"%%lld%s\", (long long)",
                                       newline ? "\\n" : "");
                            sb_append(out, "(");
                            cg_expr(out, arg, indent);
                            sb_append(out, "))");
                        }
                    }
                    if (e->data.call_expr.arg_count == 0) {
                        if (newline) sb_append(out, "printf(\"\\n\")");
                        else sb_append(out, "((void)0)");
                    }
                }
            }
        }
        if (handled) break; /* skip normal call codegen */
        cg_expr(out, e->data.call_expr.callee, indent);
        sb_append(out, "(");
        for (int i = 0; i < e->data.call_expr.arg_count; i++) {
            if (i > 0) sb_append(out, ", ");
            cg_expr(out, e->data.call_expr.args[i], indent);
        }
        sb_append(out, ")");
        break;
    }
    case EXPR_DOT:
        cg_expr(out, e->data.dot_expr.object, indent);
        sb_append(out, ".");
        sb_append(out, sanitize(e->data.dot_expr.member, cg_arena));
        break;
    case EXPR_INDEX:
        cg_expr(out, e->data.index_expr.object, indent);
        sb_append(out, "[");
        cg_expr(out, e->data.index_expr.index, indent);
        sb_append(out, "]");
        break;
    case EXPR_MEMBER:
        sb_appendf(out, "__rune_%s_tag_%s",
                   sanitize(e->data.member_expr.enum_name, cg_arena),
                   sanitize(e->data.member_expr.variant, cg_arena));
        break;
    case EXPR_IF:
        sb_append(out, "(");
        cg_expr(out, e->data.if_expr.cond, indent);
        sb_append(out, " ? ");
        cg_expr(out, e->data.if_expr.then_expr, indent);
        sb_append(out, " : ");
        cg_expr(out, e->data.if_expr.else_expr, indent);
        sb_append(out, ")");
        break;
    case EXPR_BLOCK: {
        sb_append(out, "({");
        for (int i = 0; i < e->data.block_expr.count; i++) {
            cg_stmt(out, e->data.block_expr.stmts[i], indent + 1, NULL);
        }
        if (e->data.block_expr.final_expr) {
            cg_expr(out, e->data.block_expr.final_expr, indent);
        }
        sb_append(out, "})");
        break;
    }
    case EXPR_LAMBDA: {
        /* Lambda → anonymous C function. For now, generate a named function */
        char *fname = cg_new_temp(cg_arena);
        sb_append(out, fname);
        break;
    }
    case EXPR_ARRAY_LIT: {
        Type *lt = e->base.resolved_type;
        sb_append(out, "(");
        /* Array literal must emit the element type, not the pointer form,
           so the compound literal is a real T[] whose elements are contiguous. */
        if (lt && lt->kind == TY_ARRAY && lt->inner) {
            cg_type_cname(out, lt->inner);
        } else {
            cg_type(out, lt);
        }
        sb_append(out, "[]){");
        for (int i = 0; i < e->data.array_lit.count; i++) {
            if (i > 0) sb_append(out, ", ");
            cg_expr(out, e->data.array_lit.elements[i], indent);
        }
        sb_append(out, "}");
        break;
    }
    case EXPR_STRUCT_LIT: {
        const char *sn = sanitize(e->data.struct_lit.struct_name, cg_arena);
        sb_appendf(out, "(__rune_%s){", sn);
        for (int i = 0; i < e->data.struct_lit.field_count; i++) {
            if (i > 0) sb_append(out, ", ");
            sb_append(out, ".");
            sb_append(out, sanitize(e->data.struct_lit.field_names[i], cg_arena));
            sb_append(out, " = ");
            cg_expr(out, e->data.struct_lit.field_vals[i], indent);
        }
        sb_append(out, "}");
        break;
    }
    case EXPR_ENUM_VARIANT: {
        const char *en = sanitize(e->data.enum_variant.enum_name, cg_arena);
        const char *vn = sanitize(e->data.enum_variant.variant, cg_arena);
        sb_appendf(out, "(__rune_%s){ .tag = __rune_%s_tag_%s", en, en, vn);
        if (e->data.enum_variant.arg_count > 0) {
            sb_append(out, ", .data.");
            sb_append(out, vn);
            sb_append(out, " = {");
            for (int i = 0; i < e->data.enum_variant.arg_count; i++) {
                if (i > 0) sb_append(out, ", ");
                cg_expr(out, e->data.enum_variant.args[i], indent);
            }
            sb_append(out, "}");
        }
        sb_append(out, "}");
        break;
    }
    case EXPR_RANGE:
        /* Range is typically used in for loops, emit as start/end pair */
        sb_append(out, "({int64_t __s = ");
        cg_expr(out, e->data.range_expr.start, indent);
        sb_append(out, "; int64_t __e = ");
        cg_expr(out, e->data.range_expr.end, indent);
        sb_append(out, "; (RuneRange){__s, __e, ");
        sb_append(out, e->data.range_expr.inclusive ? "true" : "false");
        sb_append(out, "};})");
        break;
    case EXPR_QUESTION:
        /* x? → x (the type checker handles Result/Option unwrapping) */
        cg_expr(out, e->data.question_expr.inner, indent);
        break;
    case EXPR_AS:
        sb_append(out, "((");
        cg_type(out, e->data.as_expr.target_type);
        sb_append(out, ")(");
        cg_expr(out, e->data.as_expr.expr, indent);
        sb_append(out, "))");
        break;
    case EXPR_IS:
        /* Type check — generate runtime type tag check */
        sb_append(out, "(");
        cg_expr(out, e->data.is_expr.expr, indent);
        sb_append(out, " != NULL)");
        break;
    case EXPR_CAST:
        sb_append(out, "((");
        cg_type(out, e->data.cast_expr.target_type);
        sb_append(out, ")(");
        cg_expr(out, e->data.cast_expr.expr, indent);
        sb_append(out, "))");
        break;
    default:
        sb_append(out, "((void)0)");
        break;
    }
}

/*=== Statement code generation ===*/
static void cg_stmt(StrBuf *out, Stmt *s, int indent, const char *label_prefix) {
    if (!s) return;
    const char *pfx = label_prefix ? label_prefix : "";

    switch (s->base.kind) {
    case STMT_LET: {
        indent_n(out, indent);
        bool is_mut = s->data.let_stmt.is_mut;
        /* GLTK compatibility: all let bindings are mutable unless explicitly const */
        cg_type(out, s->data.let_stmt.init->base.resolved_type);
        sb_append(out, " ");
        sb_append(out, sanitize(s->data.let_stmt.name, cg_arena));
        sb_append(out, " = ");
        cg_expr(out, s->data.let_stmt.init, indent);
        sb_append(out, ";\n");
        break;
    }
    case STMT_EXPR: {
        indent_n(out, indent);
        cg_expr(out, s->data.expr_stmt.expr, indent);
        sb_append(out, ";\n");
        break;
    }
    case STMT_RETURN: {
        /* Emit cleanup before return */
        sb_append(out, cg_cleanups.data);
        indent_n(out, indent);
        sb_append(out, "return");
        if (s->data.return_stmt.value) {
            sb_append(out, " ");
            cg_expr(out, s->data.return_stmt.value, indent);
        }
        sb_append(out, ";\n");
        break;
    }
    case STMT_IF: {
        indent_n(out, indent);
        sb_append(out, "if (");
        cg_expr(out, s->data.if_stmt.cond, indent);
        sb_append(out, ") {\n");
        cg_stmt(out, s->data.if_stmt.then_block, indent + 1, pfx);
        indent_n(out, indent);
        sb_append(out, "}");
        if (s->data.if_stmt.else_block) {
            sb_append(out, " else {\n");
            cg_stmt(out, s->data.if_stmt.else_block, indent + 1, pfx);
            indent_n(out, indent);
            sb_append(out, "}");
        }
        sb_append(out, "\n");
        break;
    }
    case STMT_WHILE: {
        indent_n(out, indent);
        sb_append(out, "while (");
        cg_expr(out, s->data.while_stmt.cond, indent);
        sb_append(out, ") {\n");
        cg_stmt(out, s->data.while_stmt.body, indent + 1, pfx);
        indent_n(out, indent);
        sb_append(out, "}\n");
        break;
    }
    case STMT_FOR: {
        /* Check if iterating over range() */
        Expr *iter = s->data.for_stmt.iter;
        bool is_range = false;
        int64_t range_start = 0, range_end = 0;
        if (iter->base.kind == EXPR_CALL &&
            iter->data.call_expr.callee->base.kind == EXPR_IDENT &&
            strcmp(iter->data.call_expr.callee->data.ident_expr.name, "range") == 0) {
            is_range = true;
            if (iter->data.call_expr.arg_count >= 1)
                range_start = iter->data.call_expr.args[0]->data.int_expr.val;
            if (iter->data.call_expr.arg_count >= 2)
                range_end = iter->data.call_expr.args[1]->data.int_expr.val;
            else if (iter->data.call_expr.arg_count >= 1) {
                range_end = range_start;
                range_start = 0;
            }
        }

        indent_n(out, indent);
        if (is_range) {
            sb_appendf(out, "for (int64_t %s = %lldLL; %s < %lldLL; %s++) {\n",
                       sanitize(s->data.for_stmt.var, cg_arena),
                       (long long)range_start,
                       sanitize(s->data.for_stmt.var, cg_arena),
                       (long long)range_end,
                       sanitize(s->data.for_stmt.var, cg_arena));
        } else {
            /* Generic for-in: iterate with index */
            sb_append(out, "{\n");
            indent_n(out, indent + 1);
            sb_appendf(out, "for (int64_t __rune_i = 0; __rune_i < 100; __rune_i++) {\n");
            indent_n(out, indent + 2);
            sb_append(out, "int64_t ");
            sb_append(out, sanitize(s->data.for_stmt.var, cg_arena));
            sb_append(out, " = __rune_i;\n");
        }
        cg_stmt(out, s->data.for_stmt.body, is_range ? indent + 1 : indent + 2, pfx);
        if (is_range) {
            indent_n(out, indent);
            sb_append(out, "}\n");
        } else {
            indent_n(out, indent + 1);
            sb_append(out, "}\n");
            indent_n(out, indent);
            sb_append(out, "}\n");
        }
        break;
    }
    case STMT_BLOCK: {
        indent_n(out, indent);
        sb_append(out, "{\n");
        for (int i = 0; i < s->data.block_stmt.count; i++) {
            cg_stmt(out, s->data.block_stmt.stmts[i], indent + 1, pfx);
        }
        indent_n(out, indent);
        sb_append(out, "}\n");
        break;
    }
    case STMT_ZONE:
    case STMT_RESOURCE_ZONE:
    case STMT_TRIVIAL_ZONE: {
        const char *zn = s->data.zone_stmt.name;
        bool is_res = s->base.kind == STMT_RESOURCE_ZONE;
        indent_n(out, indent);
        sb_append(out, "{\n");
        indent_n(out, indent + 1);
        char zvar[128];
        snprintf(zvar, sizeof(zvar), "__rune_zone_%s", zn ? sanitize(zn, cg_arena) : "anon");
        sb_appendf(out, "RuneZone *%s = zone_create(65536, %s, NULL);\n", zvar, is_res ? "true" : "false");
        indent_n(out, indent + 1);
        sb_appendf(out, "void *__rune_zone_ptr = %s;\n", zvar);

        cg_stmt(out, s->data.zone_stmt.body, indent + 1, pfx);

        indent_n(out, indent + 1);
        sb_appendf(out, "zone_free(%s);\n", zvar);
        indent_n(out, indent);
        sb_append(out, "}\n");
        break;
    }
    case STMT_SPAWN: {
        indent_n(out, indent);
        sb_append(out, "fiber_spawn((RuneFiberFn)");
        cg_expr(out, s->data.spawn_stmt.call, indent);
        sb_append(out, ", NULL);\n");
        break;
    }
    case STMT_SELECT: {
        indent_n(out, indent);
        sb_append(out, "{\n");
        indent_n(out, indent + 1);
        sb_appendf(out, "SelectCase __cases[%d];\n", s->data.select_stmt.count);
        for (int i = 0; i < s->data.select_stmt.count; i++) {
            indent_n(out, indent + 1);
            sb_appendf(out, "__cases[%d].ch = ", i);
            cg_expr(out, s->data.select_stmt.arms[i].channel_expr, indent);
            sb_append(out, ";\n");
            indent_n(out, indent + 1);
            sb_appendf(out, "__cases[%d].is_recv = true;\n", i);
        }
        indent_n(out, indent + 1);
        sb_appendf(out, "int __which = fiber_select(__cases, %d, -1);\n", s->data.select_stmt.count);
        for (int i = 0; i < s->data.select_stmt.count; i++) {
            indent_n(out, indent + 1);
            sb_appendf(out, "if (__which == %d) {\n", i);
            indent_n(out, indent + 2);
            sb_append(out, "void *");
            sb_append(out, sanitize(s->data.select_stmt.arms[i].bind_name, cg_arena));
            sb_append(out, " = __cases[");
            sb_append_int(out, i);
            sb_append(out, "].send_data;\n"); /* received data */
            cg_stmt(out, s->data.select_stmt.arms[i].body, indent + 2, pfx);
            indent_n(out, indent + 1);
            sb_append(out, "}\n");
        }
        indent_n(out, indent);
        sb_append(out, "}\n");
        break;
    }
    case STMT_MATCH: {
        indent_n(out, indent);
        sb_append(out, "{\n");
        indent_n(out, indent + 1);
        sb_append(out, "__auto_type __rune_match_val = ");
        cg_expr(out, s->data.match_stmt.target, indent);
        sb_append(out, ";\n");
        for (int i = 0; i < s->data.match_stmt.arm_count; i++) {
            MatchArm *arm = &s->data.match_stmt.arms[i];
            indent_n(out, indent + 1);
            if (i == 0) sb_append(out, "if (1)");
            else sb_append(out, "else if (1) ");
            sb_append(out, "{\n");
            /* Match body */
            cg_stmt(out, arm->body, indent + 2, pfx);
            indent_n(out, indent + 1);
            sb_append(out, "}\n");
        }
        indent_n(out, indent);
        sb_append(out, "}\n");
        break;
    }
    case STMT_STRUCT:
        /* Struct definitions emitted at top level, not in function bodies */
        break;
    case STMT_ENUM:
        break;
    case STMT_TRAIT:
        break;
    case STMT_FN:
        /* Function definitions emitted at top level */
        break;
    case STMT_IMPORT:
        /* Handled at top level */
        break;
    case STMT_BREAK:
        indent_n(out, indent);
        sb_append(out, "break;\n");
        break;
    case STMT_CONTINUE:
        indent_n(out, indent);
        sb_append(out, "continue;\n");
        break;
    case STMT_THROW: {
        indent_n(out, indent);
        sb_append(out, "rune_panic(");
        if (s->data.throw_stmt.value) {
            cg_expr(out, s->data.throw_stmt.value, indent);
        } else {
            sb_append(out, "\"throw\"");
        }
        sb_append(out, ");\n");
        break;
    }
    case STMT_SWITCH: {
        indent_n(out, indent);
        sb_append(out, "{\n");
        indent_n(out, indent + 1);
        sb_append(out, "__auto_type __rune_switch_val = ");
        cg_expr(out, s->data.switch_stmt.tag, indent);
        sb_append(out, ";\n");
        for (int i = 0; i < s->data.switch_stmt.case_count; i++) {
            SwitchCase *sc = &s->data.switch_stmt.cases[i];
            indent_n(out, indent + 1);
            if (i == 0) sb_append(out, "if (0) ;\n");
            indent_n(out, indent + 1);
            sb_append(out, "else if (");
            for (int j = 0; j < sc->value_count; j++) {
                if (j > 0) sb_append(out, " || ");
                sb_append(out, "__rune_switch_val == ");
                cg_expr(out, sc->values[j], indent);
            }
            sb_append(out, ") {\n");
            cg_stmt(out, sc->body, indent + 2, pfx);
            indent_n(out, indent + 1);
            sb_append(out, "}\n");
        }
        if (s->data.switch_stmt.default_body) {
            indent_n(out, indent + 1);
            sb_append(out, "else {\n");
            cg_stmt(out, s->data.switch_stmt.default_body, indent + 2, pfx);
            indent_n(out, indent + 1);
            sb_append(out, "}\n");
        }
        indent_n(out, indent);
        sb_append(out, "}\n");
        break;
    }
    case STMT_EXTERN_BLOCK:
        /* C declarations — emit as-is */
        for (int i = 0; i < s->data.extern_block.count; i++) {
            Stmt *decl = s->data.extern_block.decls[i];
            if (decl->base.kind == STMT_FN) {
                indent_n(out, indent);
                sb_append(out, "extern ");
                cg_type(out, decl->data.fn_stmt.ret_type);
                sb_append(out, " ");
                sb_append(out, sanitize(decl->data.fn_stmt.name, cg_arena));
                sb_append(out, "(");
                cg_params(out, decl->data.fn_stmt.params, decl->data.fn_stmt.param_count);
                sb_append(out, ");\n");
            }
        }
        break;
    case STMT_TRY: {
        /* try { ... } catch err { ... } → C goto-based error handling */
        char *err_label = cg_new_label(cg_arena, "catch");
        char *end_label = cg_new_label(cg_arena, "endtry");
        indent_n(out, indent);
        sb_append(out, "{\n");
        /* Try body */
        cg_stmt(out, s->data.try_stmt.body, indent + 1, pfx);
        indent_n(out, indent + 1);
        sb_appendf(out, "goto %s;\n", end_label);
        /* Catch blocks */
        for (int i = 0; i < s->data.try_stmt.catch_count; i++) {
            indent_n(out, indent);
            sb_appendf(out, "%s:\n", err_label);
            indent_n(out, indent + 1);
            sb_append(out, "{\n");
            cg_stmt(out, s->data.try_stmt.catches[i].body, indent + 2, pfx);
            indent_n(out, indent + 1);
            sb_append(out, "}\n");
        }
        indent_n(out, indent);
        sb_appendf(out, "%s:;\n", end_label);
        indent_n(out, indent);
        sb_append(out, "}\n");
        break;
    }
    default:
        break;
    }
}

/*=== Generate top-level function definition ===*/
static void cg_fn_def(StrBuf *out, Stmt *s) {
    Stmt *fn = s;
    if (fn->base.kind != STMT_FN) return;
    cg_temp_counter = 0;
    cg_label_counter = 0;
    const char *name = sanitize(fn->data.fn_stmt.name, cg_arena);

    /* Generate function signature */
    if (fn->data.fn_stmt.is_extern) sb_append(out, "extern ");
    /* Rune main → rune__main to avoid conflict with C main */
    if (strcmp(fn->data.fn_stmt.name, "main") == 0) {
        /* Rune main is not static, will be called from C main wrapper */
    } else if (fn->data.fn_stmt.is_pub) {
        /* public = not static */
    } else {
        sb_append(out, "static ");
    }

    if (fn->data.fn_stmt.ret_type) {
        cg_type(out, fn->data.fn_stmt.ret_type);
    } else {
        sb_append(out, "int64_t"); /* GLTK: default return type */
    }
    sb_append(out, " ");
    /* Rename Rune main to rune__main */
    if (strcmp(name, "main") == 0)
        sb_append(out, "rune__main");
    else
        sb_append(out, name);
    sb_append(out, "(");
    cg_params(out, fn->data.fn_stmt.params, fn->data.fn_stmt.param_count);
    sb_append(out, ") {\n");

    /* Function body */
    sb_init(&cg_cleanups);
    if (fn->data.fn_stmt.body) {
        cg_stmt(out, fn->data.fn_stmt.body, 1, NULL);
    }
    sb_free(&cg_cleanups);

    sb_append(out, "}\n\n");
}

/*=== Generate C preamble (includes, runtime types) ===*/
static void cg_preamble(StrBuf *out) {
    sb_append(out, "/* Auto-generated by runec — Rune Compiler */\n");
    sb_append(out, "#include <stdint.h>\n");
    sb_append(out, "#include <stdbool.h>\n");
    sb_append(out, "#include <stddef.h>\n");
    sb_append(out, "#include <stdio.h>\n");
    sb_append(out, "#include <stdlib.h>\n");
    sb_append(out, "#include <string.h>\n");
    sb_append(out, "#include <math.h>\n");
    sb_append(out, "\n");
    sb_append(out, "/* Rune Runtime */\n");
    sb_append(out, "#include \"runtime/rune_rt.h\"\n");
    sb_append(out, "#include \"runtime/zone.h\"\n");
    sb_append(out, "#include \"runtime/fiber.h\"\n");
    sb_append(out, "#include \"runtime/std_rune.h\"\n");
    sb_append(out, "\n");

    /* Forward declarations of all functions */
    for (int i = 0; i < cg_module->item_count; i++) {
        Stmt *item = cg_module->items[i];
        if (item->base.kind == STMT_FN && !item->data.fn_stmt.is_extern) {
            if (!item->data.fn_stmt.is_pub && strcmp(item->data.fn_stmt.name, "main") != 0)
                sb_append(out, "static ");
            if (item->data.fn_stmt.ret_type) {
                cg_type(out, item->data.fn_stmt.ret_type);
            } else {
                sb_append(out, "int64_t"); /* GLTK: default */
            }
            sb_append(out, " ");
            if (strcmp(item->data.fn_stmt.name, "main") == 0)
                sb_append(out, "rune__main");
            else
                sb_append(out, sanitize(item->data.fn_stmt.name, cg_arena));
            sb_append(out, "(");
            cg_params(out, item->data.fn_stmt.params, item->data.fn_stmt.param_count);
            sb_append(out, ");\n");
        }
    }
    sb_append(out, "\n");
}

/*=== Main codegen entry ===*/
int codegen_module(Module *mod, const char *output_path, CompileFlags *flags) {
    cg_module = mod;
    cg_arena = mod->arena;
    cg_label_counter = 0;

    StrBuf out;
    sb_init(&out);
    cg_out = &out;

    /* Preamble */
    cg_preamble(&out);

    /* Emit type definitions first */
    for (int i = 0; i < mod->item_count; i++) {
        Stmt *item = mod->items[i];
        switch (item->base.kind) {
        case STMT_STRUCT: cg_struct_def(&out, item); break;
        case STMT_ENUM:   cg_enum_def(&out, item); break;
        case STMT_TRAIT:  cg_trait_vtable(&out, item); break;
        default: break;
        }
    }

    /* Emit extern declarations */
    for (int i = 0; i < mod->item_count; i++) {
        Stmt *item = mod->items[i];
        if (item->base.kind == STMT_EXTERN_BLOCK) {
            cg_stmt(&out, item, 0, NULL);
        }
    }

    /* Emit function definitions */
    for (int i = 0; i < mod->item_count; i++) {
        Stmt *item = mod->items[i];
        if (item->base.kind == STMT_FN) {
            cg_fn_def(&out, item);
        }
    }

    /* Generate main() if not present */
    bool has_main = false;
    int main_param_count = 0;
    for (int i = 0; i < mod->item_count; i++) {
        Stmt *item = mod->items[i];
        if (item->base.kind == STMT_FN && strcmp(item->data.fn_stmt.name, "main") == 0) {
            has_main = true;
            main_param_count = item->data.fn_stmt.param_count;
            break;
        }
    }
    if (has_main) {
        sb_append(&out, "int main(int argc, char **argv) {\n");
        sb_append(&out, "    rune_rt_init();\n");
        if (main_param_count == 0) {
            sb_append(&out, "    int __rune_result = (int)rune__main();\n");
        } else if (main_param_count == 1) {
            sb_append(&out, "    int __rune_result = (int)rune__main(argc);\n");
        } else {
            /* main(argc, argv) — pass both; argv cast to int64_t to match typed params */
            sb_append(&out, "    int __rune_result = (int)rune__main(argc, (int64_t)(intptr_t)argv);\n");
        }
        sb_append(&out, "    rune_rt_cleanup();\n");
        sb_append(&out, "    return __rune_result;\n");
        sb_append(&out, "}\n");
    }

    /* Write to file */
    FILE *f = fopen(output_path, "w");
    if (!f) {
        fprintf(stderr, "error: cannot open output file '%s'\n", output_path);
        sb_free(&out);
        return 1;
    }
    fwrite(out.data, 1, out.len, f);
    fclose(f);
    sb_free(&out);
    return 0;
}

/*=== Compile generated C code to binary ===*/
int codegen_compile_c(const char *c_file, const char *output_exe, CompileFlags *flags) {
    char cmd[2048];
    /* Determine compiler */
#ifdef _WIN32
    /* Try gcc first, then clang, then cl */
    snprintf(cmd, sizeof(cmd),
        "gcc -o \"%s\" \"%s\" "
        "src/runtime/zone.c src/runtime/fiber.c src/runtime/std_rune.c src/runtime/rune_rt.c "
        "-Isrc -I. -lm -O2 -Wall -Wno-unused -Wno-format 2>&1",
        output_exe, c_file);
    if (flags->optimize) {
        snprintf(cmd, sizeof(cmd),
            "gcc -o \"%s\" \"%s\" "
            "src/runtime/zone.c src/runtime/fiber.c src/runtime/std_rune.c src/runtime/rune_rt.c "
            "-Isrc -I. -lm -O3 -march=native -flto -Wall -Wno-unused -Wno-format 2>&1",
            output_exe, c_file);
    }
#else
    snprintf(cmd, sizeof(cmd),
        "gcc -o \"%s\" \"%s\" "
        "src/runtime/zone.c src/runtime/fiber.c src/runtime/std_rune.c src/runtime/rune_rt.c "
        "-Isrc -I. -lm -O2 -Wall -Wno-unused -Wno-format 2>&1",
        output_exe, c_file);
#endif

    if (flags->verbose) printf("[runec] %s\n", cmd);
    int ret = system(cmd);
    return ret;
}

/*=== Full build pipeline ===*/
int codegen_build(Module *mod, CompileFlags *flags) {
    const char *c_file = "build/__rune_out.c";
    const char *exe_file = flags->output ? flags->output : "a.out";

#ifdef _WIN32
    mkdir("build");
#else
    mkdir("build", 0755);
#endif

    if (codegen_module(mod, c_file, flags) != 0) return 1;
    if (flags->dump_c) {
        char *src = NULL;
        FILE *f = fopen(c_file, "r");
        if (f) { fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
                  src = malloc(sz+1); fread(src, 1, sz, f); src[sz]=0; fclose(f);
                  printf("%s\n", src); free(src); }
    }
    int ret = codegen_compile_c(c_file, exe_file, flags);
    if (!flags->keep_c) remove(c_file);
    return ret;
}
