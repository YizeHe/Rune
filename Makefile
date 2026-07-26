# Rune Compiler Makefile
# Build with: make

CC = gcc
CFLAGS = -Wall -Wextra -O2 -Isrc -I.
LDFLAGS = -lm

SRC = src/main.c \
      src/rune_core.c \
      src/token.c \
      src/lexer/lexer.c \
      src/parser/parser.c \
      src/types/types.c \
      src/checker/typecheck.c \
      src/checker/zoneck.c \
      src/checker/borrowck.c \
      src/checker/macro_expand.c \
      src/checker/macro_expand.c \
      src/codegen.c \
      src/runtime/zone.c \
      src/runtime/fiber.c \
      src/runtime/std_rune.c \
      src/runtime/rune_rt.c

OBJ = $(SRC:.c=.o)
TARGET = runec

ifeq ($(OS),Windows_NT)
    TARGET = runec.exe
    LDFLAGS += -lws2_32
endif

.PHONY: all clean test run-test

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJ) $(TARGET)
	rm -rf build/

# Test the compiler with example programs
test: $(TARGET)
	@echo "=== Running Rune Tests ==="
	@for f in tests/*.rune; do \
		echo "--- $$f ---"; \
		./$(TARGET) $$f -o build/test_output 2>&1 || true; \
	done

run-test: $(TARGET)
	./$(TARGET) tests/hello.rune -o build/hello && ./build/hello
