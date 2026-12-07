CC ?= cc
CFLAGS ?= -std=c17 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -g
LDFLAGS ?= -pthread
DEPFLAGS = -MMD -MP

SRCS := $(wildcard src/*.c)
HDRS := $(wildcard src/*.h)
OBJS := $(SRCS:.c=.o)
DEPS := $(SRCS:.c=.d)

LDLIBS += -lz
BIN_DIR := build
SERVER := $(BIN_DIR)/server
LEAK_BIN := $(BIN_DIR)/server-leak

.PHONY: all run restart watch leak leak-check format lint check-lint clean

all: $(SERVER)

$(BIN_DIR):
	@mkdir -p $(BIN_DIR)

$(SERVER): $(OBJS) | $(BIN_DIR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

%.o: %.c | $(BIN_DIR)
	$(CC) $(CFLAGS) $(DEPFLAGS) -c $< -o $@

-include $(DEPS)

# Build and run the server locally
run: $(SERVER)
	./$(SERVER) $(ARGS)

# Kill any running local instance of the server and start a fresh build
restart:
	@-pkill -f "[./]$(SERVER)" 2>/dev/null || true
	$(MAKE) run

# Auto-rebuild and restart when any .c or .h file changes (requires `entr`)
watch:
	@if command -v entr >/dev/null 2>&1; then \
		find src -name '*.c' -o -name '*.h' | entr -r $(MAKE) restart; \
	else \
		echo "entr not installed (e.g. brew install entr)"; \
	fi

# Build a debug binary dedicated to runtime leak checking
$(LEAK_BIN): $(SRCS) | $(BIN_DIR)
	$(CC) $(CFLAGS) -O0 -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(SRCS) $(LDLIBS)

# Run leak checks under Valgrind (Linux) or `leaks` (macOS)
leak: $(LEAK_BIN)
	@if command -v valgrind >/dev/null 2>&1; then \
		valgrind --leak-check=full --show-leak-kinds=all --track-origins=yes ./$(LEAK_BIN) $(ARGS); \
	elif command -v leaks >/dev/null 2>&1; then \
		leaks --atExit -- ./$(LEAK_BIN) $(ARGS); \
	else \
		echo "No leak checker found (install valgrind on Linux or use macOS `leaks`)"; \
		exit 1; \
	fi

# Static leak analysis via cppcheck and clang static analyzer
leak-check:
	@if command -v cppcheck >/dev/null 2>&1; then \
		cppcheck --enable=warning,style,performance,portability --check-level=exhaustive --std=c17 --error-exitcode=1 $(SRCS); \
	else \
		echo "cppcheck not found, skipping"; \
	fi
	@if command -v clang >/dev/null 2>&1; then \
		clang --analyze $(CFLAGS) $(LDFLAGS) $(SRCS) $(LDLIBS); \
	fi

# Auto-format source and header files in place
format:
	@if command -v clang-format >/dev/null 2>&1; then \
		clang-format -i $(SRCS) $(HDRS); \
	else \
		echo "clang-format not found"; \
	fi

lint:
	@echo "--- clang-format check ---"
	@if command -v clang-format >/dev/null 2>&1; then \
		clang-format --dry-run --Werror $(SRCS) $(HDRS); \
	else \
		echo "clang-format not found, skipping"; \
	fi
	@echo "--- clang-tidy ---"
	@if command -v clang-tidy >/dev/null 2>&1; then \
		clang-tidy $(SRCS) -- $(CFLAGS) $(LDFLAGS); \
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
	$(MAKE) leak-check

clean:
	rm -f $(OBJS) $(DEPS) server
	rm -rf $(BIN_DIR)
