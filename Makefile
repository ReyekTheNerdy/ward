CC ?= cc

# Strict C11 flags
STD_FLAGS   := -std=c11
WARN_FLAGS  := -Wall -Wextra -Werror -Wpedantic
INC_FLAGS   := -Iinclude
DEP_FLAGS   := -MMD -MP

UNAME_S     := $(shell uname -s)
PLATFORM_FLAGS :=
ifeq ($(UNAME_S),Darwin)
PLATFORM_FLAGS += -D_DARWIN_C_SOURCE
endif

CFLAGS      ?= -O2
SAN_FLAGS   := -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all

BUILD_DIR    := build
OBJ_DIR      := $(BUILD_DIR)/obj
BIN_DIR      := $(BUILD_DIR)/bin
SAN_DIR      := $(BUILD_DIR)/san
SAN_OBJ_DIR  := $(SAN_DIR)/obj
SAN_BIN_DIR  := $(SAN_DIR)/bin
UNIT_BIN_DIR := $(SAN_DIR)/tests/unit
E2E_BIN_DIR  := $(SAN_DIR)/tests/e2e

WARD_BIN     := $(BIN_DIR)/ward
WARD_SAN_BIN := $(SAN_BIN_DIR)/ward

# Source discovery
ALL_SRCS     := $(sort $(wildcard src/*.c))
MAIN_SRC     := $(filter src/main.c,$(ALL_SRCS))
LIB_SRCS     := $(filter-out src/main.c,$(ALL_SRCS))

LIB_OBJS     := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(LIB_SRCS))
MAIN_OBJ     := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(MAIN_SRC))
LIB_SAN_OBJS := $(patsubst src/%.c,$(SAN_OBJ_DIR)/%.o,$(LIB_SRCS))
MAIN_SAN_OBJ := $(patsubst src/%.c,$(SAN_OBJ_DIR)/%.o,$(MAIN_SRC))

UNIT_SRCS    := $(sort $(wildcard tests/unit/test_*.c))
UNIT_BINS    := $(patsubst tests/unit/%.c,$(UNIT_BIN_DIR)/%,$(UNIT_SRCS))

E2E_SRCS     := $(sort $(wildcard tests/e2e/test_*.c))
E2E_BINS     := $(patsubst tests/e2e/%.c,$(E2E_BIN_DIR)/%,$(E2E_SRCS))

DEPS := $(LIB_OBJS:.o=.d) $(MAIN_OBJ:.o=.d) \
        $(LIB_SAN_OBJS:.o=.d) $(MAIN_SAN_OBJ:.o=.d) \
        $(UNIT_BINS:=.d) $(E2E_BINS:=.d)

BASE_CFLAGS  := $(STD_FLAGS) $(WARN_FLAGS) $(PLATFORM_FLAGS) $(INC_FLAGS) $(DEP_FLAGS)
TEST_CFLAGS  := $(BASE_CFLAGS) $(SAN_FLAGS) -Itests

.PHONY: all build test test-unit test-e2e clean

all: build

build:
ifneq ($(MAIN_SRC),)
	@$(MAKE) --no-print-directory $(WARD_BIN)
else
	@echo "No src/main.c yet; nothing to link for ward."
endif

$(WARD_BIN): $(LIB_OBJS) $(MAIN_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(STD_FLAGS) $(WARN_FLAGS) $(CFLAGS) -o $@ $^

$(WARD_SAN_BIN): $(LIB_SAN_OBJS) $(MAIN_SAN_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(STD_FLAGS) $(WARN_FLAGS) $(SAN_FLAGS) -o $@ $^

$(OBJ_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CFLAGS) $(CFLAGS) -c -o $@ $<

$(SAN_OBJ_DIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CFLAGS) $(SAN_FLAGS) -c -o $@ $<

$(UNIT_BIN_DIR)/%: tests/unit/%.c $(LIB_SAN_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(TEST_CFLAGS) -o $@ $< $(LIB_SAN_OBJS)

$(E2E_BIN_DIR)/%: tests/e2e/%.c $(LIB_SAN_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(TEST_CFLAGS) -DWARD_BIN=\"$(WARD_SAN_BIN)\" -o $@ $< $(LIB_SAN_OBJS)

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

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)
