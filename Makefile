CC ?= cc
VERSION ?= 0.2.0

# Optional cross-compilation target name (e.g. TARGET=x86_64-w64-mingw32,
# TARGET=aarch64-linux-musl, TARGET=aarch64-macos). When set, build artifacts
# are isolated under build/$(TARGET)/.
TARGET ?=

# Detect target triple from TARGET or compiler -dumpmachine (fallback: host OS)
TARGET_TRIPLE := $(if $(TARGET),$(TARGET),$(shell $(CC) -dumpmachine 2>/dev/null || uname -s))

EXE :=
ifneq (,$(filter %mingw32 %mingw64 %windows %windows-gnu %windows-msvc %win32 %cygwin,$(TARGET_TRIPLE)))
EXE := .exe
else ifneq (,$(findstring mingw,$(TARGET_TRIPLE)))
EXE := .exe
else ifneq (,$(findstring windows,$(TARGET_TRIPLE)))
EXE := .exe
endif

PLATFORM_FLAGS :=
ifneq (,$(findstring darwin,$(TARGET_TRIPLE)))
PLATFORM_FLAGS += -D_DARWIN_C_SOURCE
else ifneq (,$(findstring Darwin,$(TARGET_TRIPLE)))
PLATFORM_FLAGS += -D_DARWIN_C_SOURCE
else ifneq (,$(findstring macos,$(TARGET_TRIPLE)))
PLATFORM_FLAGS += -D_DARWIN_C_SOURCE
endif

# Strict C11 flags
STD_FLAGS    := -std=c11
WARN_FLAGS   := -Wall -Wextra -Werror -Wpedantic
INC_FLAGS    := -Iinclude
DEP_FLAGS    := -MMD -MP

CFLAGS       ?= -O2
EXTRA_CFLAGS ?=
LDFLAGS      ?=
SAN_FLAGS    := -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all

ROOT_BUILD   := build
BUILD_DIR    := $(if $(TARGET),$(ROOT_BUILD)/$(TARGET),$(ROOT_BUILD))
OBJ_DIR      := $(BUILD_DIR)/obj
BIN_DIR      := $(BUILD_DIR)/bin
SAN_DIR      := $(BUILD_DIR)/san
SAN_OBJ_DIR  := $(SAN_DIR)/obj
SAN_BIN_DIR  := $(SAN_DIR)/bin
UNIT_BIN_DIR := $(SAN_DIR)/tests/unit
E2E_BIN_DIR  := $(SAN_DIR)/tests/e2e
DIST_DIR     := $(ROOT_BUILD)/dist

WARD_BIN     := $(BIN_DIR)/ward$(EXE)
WARD_SAN_BIN := $(SAN_BIN_DIR)/ward$(EXE)

# Source discovery
ALL_SRCS     := $(sort $(wildcard src/*.c))
MAIN_SRC     := $(filter src/main.c,$(ALL_SRCS))
LIB_SRCS     := $(filter-out src/main.c,$(ALL_SRCS))

LIB_OBJS     := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(LIB_SRCS))
MAIN_OBJ     := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(MAIN_SRC))
LIB_SAN_OBJS := $(patsubst src/%.c,$(SAN_OBJ_DIR)/%.o,$(LIB_SRCS))
MAIN_SAN_OBJ := $(patsubst src/%.c,$(SAN_OBJ_DIR)/%.o,$(MAIN_SRC))

UNIT_SRCS    := $(sort $(wildcard tests/unit/test_*.c))
UNIT_BINS    := $(patsubst tests/unit/%.c,$(UNIT_BIN_DIR)/%$(EXE),$(UNIT_SRCS))

E2E_SRCS     := $(sort $(wildcard tests/e2e/test_*.c))
E2E_BINS     := $(patsubst tests/e2e/%.c,$(E2E_BIN_DIR)/%$(EXE),$(E2E_SRCS))

DEPS := $(LIB_OBJS:.o=.d) $(MAIN_OBJ:.o=.d) \
        $(LIB_SAN_OBJS:.o=.d) $(MAIN_SAN_OBJ:.o=.d) \
        $(UNIT_BINS:=.d) $(E2E_BINS:=.d)

BASE_CFLAGS  := $(STD_FLAGS) $(WARN_FLAGS) $(PLATFORM_FLAGS) $(INC_FLAGS) $(DEP_FLAGS) -DWARD_VERSION=\"$(VERSION)\" $(EXTRA_CFLAGS)
TEST_CFLAGS  := $(BASE_CFLAGS) $(SAN_FLAGS) -Itests

.PHONY: all build test test-unit test-e2e dist clean

all: build

build:
ifneq ($(MAIN_SRC),)
	@$(MAKE) --no-print-directory $(WARD_BIN)
else
	@echo "No src/main.c yet; nothing to link for ward."
endif

$(WARD_BIN): $(LIB_OBJS) $(MAIN_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(STD_FLAGS) $(WARN_FLAGS) $(CFLAGS) $(EXTRA_CFLAGS) $(LDFLAGS) -o $@ $^

$(WARD_SAN_BIN): $(LIB_SAN_OBJS) $(MAIN_SAN_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(STD_FLAGS) $(WARN_FLAGS) $(SAN_FLAGS) $(EXTRA_CFLAGS) $(LDFLAGS) -o $@ $^

$(OBJ_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CFLAGS) $(CFLAGS) -c -o $@ $<

$(SAN_OBJ_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CFLAGS) $(SAN_FLAGS) -c -o $@ $<

$(UNIT_BIN_DIR)/%$(EXE): tests/unit/%.c $(LIB_SAN_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(TEST_CFLAGS) $(LDFLAGS) -o $@ $< $(LIB_SAN_OBJS)

$(E2E_BIN_DIR)/%$(EXE): tests/e2e/%.c $(LIB_SAN_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(TEST_CFLAGS) $(LDFLAGS) -DWARD_BIN=\"$(WARD_SAN_BIN)\" -o $@ $< $(LIB_SAN_OBJS)

test: test-unit test-e2e

test-unit: $(UNIT_BINS)
ifeq ($(UNIT_BINS),)
	@echo "[unit] No unit tests found in tests/unit/."
else
	@set -e; \
	for bin in $(UNIT_BINS); do \
		echo "=== RUN $$bin ==="; \
		UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 ./$$bin; \
	done
endif

test-e2e: $(if $(MAIN_SRC),$(WARD_SAN_BIN)) $(E2E_BINS)
ifeq ($(E2E_BINS),)
	@echo "[e2e] No end-to-end tests found in tests/e2e/."
else
	@set -e; \
	for bin in $(E2E_BINS); do \
		echo "=== RUN $$bin ==="; \
		UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 WARD_BIN=$(WARD_SAN_BIN) ./$$bin; \
	done
endif

DIST_NAME := ward-$(VERSION)-$(TARGET_TRIPLE)
dist: $(WARD_BIN)
	@rm -rf $(DIST_DIR)/$(DIST_NAME)
	@mkdir -p $(DIST_DIR)/$(DIST_NAME)
	@cp $(WARD_BIN) $(DIST_DIR)/$(DIST_NAME)/
	@cp README.md LICENSE-MIT LICENSE-APACHE $(DIST_DIR)/$(DIST_NAME)/
	@cp -r docs $(DIST_DIR)/$(DIST_NAME)/
ifeq ($(EXE),.exe)
	@rm -f $(DIST_DIR)/$(DIST_NAME).zip
	@(cd $(DIST_DIR) && zip -rq $(DIST_NAME).zip $(DIST_NAME))
	@echo "Packaged $(DIST_DIR)/$(DIST_NAME).zip"
else
	@tar -czf $(DIST_DIR)/$(DIST_NAME).tar.gz -C $(DIST_DIR) $(DIST_NAME)
	@echo "Packaged $(DIST_DIR)/$(DIST_NAME).tar.gz"
endif

clean:
	rm -rf $(ROOT_BUILD)

-include $(DEPS)
