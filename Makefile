CC ?= cc
CFLAGS ?= -std=c17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -g
SRCS := $(wildcard src/*.c)
OBJS := $(SRCS:.c=.o)

.PHONY: all lint check-lint clean

all: server

server: $(OBJS)
	$(CC) $(CFLAGS) -pthread -o $@ $^

%.o: %.c
	$(CC) $(CFLAGS) -pthread -c $< -o $@

lint:
	@echo "--- clang-format check ---"
	@if command -v clang-format >/dev/null 2>&1; then \
		clang-format --dry-run --Werror $(SRCS); \
	else \
		echo "clang-format not found, skipping"; \
	fi
	@echo "--- clang-tidy ---"
	@if command -v clang-tidy >/dev/null 2>&1; then \
		clang-tidy $(SRCS) -- $(CFLAGS) -pthread; \
	else \
		echo "clang-tidy not found, skipping"; \
	fi
	@echo "--- cppcheck ---"
	@if command -v cppcheck >/dev/null 2>&1; then \
		cppcheck --enable=warning,style,performance,portability --std=c17 --error-exitcode=1 $(SRCS); \
	else \
		echo "cppcheck not found, skipping"; \
	fi

check-lint:
	$(MAKE) clean
	$(MAKE) CFLAGS="$(CFLAGS) -Werror" all
	$(MAKE) lint

clean:
	rm -f $(OBJS) server
