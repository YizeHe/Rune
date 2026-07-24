/*=== codegen.h — C code generator for Rune compiler ===*/

#ifndef RUNE_CODEGEN_H
#define RUNE_CODEGEN_H

#include "rune_core.h"
#include "ast.h"

/* Generate C code from a typed Module.
   Returns 0 on success, writes C code to output_path. */
int codegen_module(Module *mod, const char *output_path, CompileFlags *flags);

/* Compile the generated C code using system C compiler (gcc/clang/msvc).
   Returns 0 on success. */
int codegen_compile_c(const char *c_file, const char *output_exe, CompileFlags *flags);

/* Full pipeline: generate C, compile to binary */
int codegen_build(Module *mod, CompileFlags *flags);

#endif /* RUNE_CODEGEN_H */
