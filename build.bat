@echo off
REM Rune Compiler Windows Build Script
REM Requires GCC (MinGW-w64) in PATH

echo Building Rune Compiler...

gcc -Wall -O2 -Isrc -I. ^
    src/main.c ^
    src/rune_core.c ^
    src/token.c ^
    src/lexer/lexer.c ^
    src/parser/parser.c ^
    src/types/types.c ^
    src/checker/typecheck.c ^
    src/checker/zoneck.c ^
    src/checker/borrowck.c ^
    src/checker/macro_expand.c ^
    src/codegen.c ^
    src/runtime/zone.c ^
    src/runtime/fiber.c ^
    src/runtime/std_rune.c ^
    src/runtime/rune_rt.c ^
    -o runec.exe -lm -lws2_32

if %ERRORLEVEL% EQU 0 (
    echo Build successful: runec.exe
) else (
    echo Build failed!
    exit /b 1
)
