CC       ?= cc
BUILD    ?= build
TARGET   := spindle

BASE_CFLAGS := -std=c99 -Wall -Wextra -Werror -Wpedantic -Iinclude -Isrc -I.

ifeq ($(RELEASE),1)
    OPT_CFLAGS := -O2 -DNDEBUG
else
    OPT_CFLAGS := -O0 -g
endif

ifeq ($(ASAN),1)
    SAN_CFLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g
    SAN_LDFLAGS := -fsanitize=address,undefined
else
    SAN_CFLAGS :=
    SAN_LDFLAGS :=
endif

CFLAGS  := $(BASE_CFLAGS) $(OPT_CFLAGS) $(SAN_CFLAGS) $(EXTRA_CFLAGS)
LDFLAGS := $(SAN_LDFLAGS) $(EXTRA_LDFLAGS)

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Linux)
    LDFLAGS += -lutil -lpthread
else ifeq ($(UNAME_S),Darwin)
    LDFLAGS += -lpthread
endif

CORE_SRCS := src/util_buf.c src/util_ring.c src/utf8.c \
             src/sys_pty.c src/sys_tty.c src/event.c \
             src/vt_parser.c src/grid.c src/term.c src/render.c \
             src/layout.c src/session.c src/input.c src/copy.c \
             src/ipc.c src/server.c src/client.c src/cli.c
MAIN_SRC  := src/main.c
VENDOR_OBJ := $(BUILD)/vendor.o
CORE_OBJS  := $(patsubst src/%.c,$(BUILD)/%.o,$(CORE_SRCS))
MAIN_OBJ   := $(BUILD)/main.o

TEST_SRCS := $(wildcard tests/test_*.c)
TEST_BINS := $(patsubst tests/%.c,$(BUILD)/%,$(TEST_SRCS))

PREFIX   ?= /usr/local
BINDIR   := $(PREFIX)/bin
MANDIR   := $(PREFIX)/share/man/man1

.PHONY: all test check install uninstall clean

all: $(TARGET)

$(BUILD):
	@mkdir -p $(BUILD)

$(VENDOR_OBJ): vendor.c include/machina/base.h include/machina/os.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: src/%.c config.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(VENDOR_OBJ) $(CORE_OBJS) $(MAIN_OBJ)
	$(CC) $(LDFLAGS) $^ -o $@

$(BUILD)/test_%: tests/test_%.c $(VENDOR_OBJ) $(CORE_OBJS) tests/test.h | $(BUILD)
	$(CC) $(CFLAGS) $< $(VENDOR_OBJ) $(CORE_OBJS) $(LDFLAGS) -o $@

test: $(TEST_BINS)
	@if [ -z "$(TEST_BINS)" ]; then \
		echo "No tests yet."; \
	else \
		for t in $(TEST_BINS); do \
			echo "==> $$t"; \
			./$$t || exit 1; \
		done; \
	fi

check:
	@$(MAKE) clean
	@$(MAKE) ASAN=1 test

install: $(TARGET)
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(TARGET) $(DESTDIR)$(BINDIR)/$(TARGET)
	@if [ -f spindle.1 ]; then \
		install -d $(DESTDIR)$(MANDIR); \
		install -m 644 spindle.1 $(DESTDIR)$(MANDIR)/spindle.1; \
	fi

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(TARGET) $(DESTDIR)$(MANDIR)/spindle.1

clean:
	rm -rf $(BUILD) $(TARGET)
