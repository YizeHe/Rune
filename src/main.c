/*=== main.c — Rune Compiler entry point ===*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rune_core.h"
#include "lexer/lexer.h"
#include "parser/parser.h"
#include "checker/typecheck.h"
#include "checker/zoneck.h"
#include "checker/borrowck.h"
#include "checker/macro_expand.h"
#include "codegen.h"

static void print_usage(const char *prog) {
    printf("Rune (符文) Compiler v0.1.0\n\n");
    printf("Usage: %s [options] <file.rune>\n\n", prog);
    printf("Options:\n");
    printf("  -o <file>      Output file (default: a.out or a.exe)\n");
    printf("  -c             Compile only, do not link (emit .c file)\n");
    printf("  -S             Emit C source only, do not compile\n");
    printf("  --dump-tokens  Dump token stream\n");
    printf("  --dump-ast     Dump AST\n");
    printf("  --dump-c       Print generated C code\n");
    printf("  --keep-c       Keep generated C file\n");
    printf("  -O             Enable optimizations\n");
    printf("  -v, --verbose  Verbose output\n");
    printf("  -h, --help     Show this help\n");
    printf("\n");
}

int main(int argc, char **argv) {
    CompileFlags flags = {0};
    const char *input_file = NULL;

    /* Parse arguments */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            flags.output = argv[++i];
        } else if (strcmp(argv[i], "-c") == 0) {
            flags.keep_c = true;
        } else if (strcmp(argv[i], "-S") == 0) {
            flags.dump_c = true;
            flags.keep_c = true;
        } else if (strcmp(argv[i], "--dump-tokens") == 0) {
            flags.dump_tokens = true;
        } else if (strcmp(argv[i], "--dump-ast") == 0) {
            flags.dump_ast = true;
        } else if (strcmp(argv[i], "--dump-c") == 0) {
            flags.dump_c = true;
        } else if (strcmp(argv[i], "--keep-c") == 0) {
            flags.keep_c = true;
        } else if (strcmp(argv[i], "-O") == 0) {
            flags.optimize = true;
        } else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0) {
            flags.verbose = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (argv[i][0] != '-') {
            input_file = argv[i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    if (!input_file) {
        print_usage(argv[0]);
        return 1;
    }

    /* Read source file */
    FILE *f = fopen(input_file, "rb");
    if (!f) {
        fprintf(stderr, "error: cannot open file '%s'\n", input_file);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *source = malloc(sz + 1);
    fread(source, 1, sz, f);
    source[sz] = '\0';
    fclose(f);

    /* Compiler arena */
    Arena *arena = arena_new(1024 * 1024); /* 1MB */

    /* Phase 1: Lex */
    Lexer *lexer = lexer_new(source, input_file);
    if (flags.dump_tokens) {
        printf("=== Tokens ===\n");
        Token t;
        do {
            t = lexer_next(lexer);
            printf("%-20s '%.*s'\n", token_kind_name(t.kind), t.len > 30 ? 30 : t.len,
                   t.kind == TK_STR_LIT || t.kind == TK_IDENT ? t.value.str_val : "");
        } while (t.kind != TK_EOF);
        lexer_free(lexer);
        /* Re-create for parser */
        lexer = lexer_new(source, input_file);
    }

    /* Phase 2: Parse */
    g_current_file = input_file;
    fprintf(stderr, "[DEBUG] Starting parse...\n");
    Module *mod = rune_parse(source, input_file, arena);
    fprintf(stderr, "[DEBUG] Parse done, mod=%p\n", (void*)mod);
    free(source);
    lexer_free(lexer);

    if (!mod) {
        fprintf(stderr, "error: parsing failed\n");
        arena_free_all(arena);
        return 1;
    }

    fprintf(stderr, "[DEBUG] mod=%p, items=%d\n", (void*)mod, mod->item_count);

    if (flags.dump_ast) {
        printf("=== AST ===\n");
        printf("Module '%s': %d items\n", mod->name ? mod->name : "(unnamed)", mod->item_count);
        for (int i = 0; i < mod->item_count; i++) {
            Stmt *item = mod->items[i];
            printf("  [%d] ", i);
            switch (item->base.kind) {
            case STMT_FN:   printf("fn %s", item->data.fn_stmt.name); break;
            case STMT_STRUCT: printf("struct %s", item->data.struct_stmt.name); break;
            case STMT_ENUM: printf("enum %s", item->data.enum_stmt.name); break;
            case STMT_TRAIT: printf("trait %s", item->data.trait_stmt.name); break;
            case STMT_IMPORT: printf("import %s", item->data.import_stmt.path); break;
            default: printf("kind=%d", item->base.kind); break;
            }
            printf("\n");
        }
    }

    /* Phase 2.5: Macro expansion */
    fprintf(stderr, "[DEBUG] Starting macro expansion...\n");
    int me_errors = macro_expand_module(mod, arena);
    fprintf(stderr, "[DEBUG] Macro expansion done, errors=%d\n", me_errors);
    if (me_errors > 0) {
        fprintf(stderr, "error: macro expansion failed with %d errors\n", me_errors);
        arena_free_all(arena);
        return 1;
    }
    if (flags.verbose) printf("[runec] Macro expansion passed.\n");

    /* Phase 3: Type check */
    fprintf(stderr, "[DEBUG] Starting typecheck...\n");
    typecheck_init(arena);
    fprintf(stderr, "[DEBUG] Typecheck init done, starting module check...\n");
    int tc_errors = typecheck_module(mod);
    fprintf(stderr, "[DEBUG] Typecheck done, errors=%d\n", tc_errors);
    if (tc_errors > 0) {
        fprintf(stderr, "error: type checking failed with %d errors\n", tc_errors);
        arena_free_all(arena);
        return 1;
    }
    if (flags.verbose) printf("[runec] Type checking passed.\n");

    /* Phase 3.5: Zone escape analysis */
    int zc_errors = zoneck_module(mod);
    if (zc_errors > 0) {
        fprintf(stderr, "error: zone check failed with %d errors\n", zc_errors);
        arena_free_all(arena);
        return 1;
    }
    if (flags.verbose) printf("[runec] Zone escape analysis passed.\n");

    /* Phase 3.6: Borrow checking */
    int bc_errors = borrowck_module(mod);
    if (bc_errors > 0) {
        fprintf(stderr, "error: borrow check failed with %d errors\n", bc_errors);
        arena_free_all(arena);
        return 1;
    }
    if (flags.verbose) printf("[runec] Borrow checking passed.\n");

    /* Phase 4: Code generation */
    if (flags.keep_c && !flags.dump_c) {
        /* -c flag: only generate C, don't compile */
        if (codegen_module(mod, flags.output ? flags.output : "a.c", &flags) != 0) {
            arena_free_all(arena);
            return 1;
        }
    } else if (flags.dump_c || flags.keep_c) {
        /* --dump-c or --keep-c: generate C and optionally compile */
        if (codegen_build(mod, &flags) != 0) {
            arena_free_all(arena);
            return 1;
        }
    } else {
        /* Default: full build */
        if (codegen_build(mod, &flags) != 0) {
            fprintf(stderr, "error: compilation failed\n");
            arena_free_all(arena);
            return 1;
        }
    }

    if (flags.verbose) printf("[runec] Build succeeded.\n");
    arena_free_all(arena);
    return 0;
}
