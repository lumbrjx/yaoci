PROJECT      := yaoci
BUILD_DIR    := build
OBJ_DIR      := $(BUILD_DIR)/obj
BIN          := $(BUILD_DIR)/$(PROJECT)
TEST_BIN     := $(BUILD_DIR)/test_runtime
DOCKER       ?= docker
DOCKER_RUNTIME ?= yaoci
DOCKER_IMAGE ?= alpine:3.20
DOCKER_DAEMON_CONFIG ?= /etc/docker/daemon.json
DOCKER_RUNTIME_PATH := $(abspath $(BIN))
DOCKER_CONFIG_BACKUP := $(BUILD_DIR)/docker-daemon.json.before-yaoci
DOCKER_CONFIG_ABSENT := $(BUILD_DIR)/docker-daemon.json.was-absent
DOCKER_CAPTURE_LOG := $(abspath $(BUILD_DIR)/docker-oci-input.log)

CC           ?= cc
PKG_CONFIG   ?= pkg-config
OCISPEC_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags ocispec 2>/dev/null)
OCISPEC_LIBS   ?= $(shell $(PKG_CONFIG) --libs ocispec 2>/dev/null)
CPPFLAGS     := -Iinclude -Isrc -MMD -MP $(OCISPEC_CFLAGS)
CFLAGS       ?= -std=c11 -Wall -Wextra -Wpedantic -Werror -g -O0
LDFLAGS      ?=
LDLIBS       ?= $(OCISPEC_LIBS)

APP_SRC      := $(shell find src -type f -name '*.c')
CORE_SRC     := $(filter-out src/main.c,$(APP_SRC))
TEST_SRC     := $(wildcard tests/*.c)
APP_OBJ      := $(APP_SRC:%.c=$(OBJ_DIR)/%.o)
CORE_OBJ     := $(CORE_SRC:%.c=$(OBJ_DIR)/%.o)
TEST_OBJ     := $(TEST_SRC:%.c=$(OBJ_DIR)/%.o)
DEPS         := $(APP_OBJ:.o=.d) $(TEST_OBJ:.o=.d)

.DEFAULT_GOAL := build
.PHONY: all build run test unit-test docker-runtime-setup docker-runtime-restore docker-test check clean debug release asan format lint help

ifeq ($(strip $(OCISPEC_LIBS)$(LDLIBS)),)
$(error libocispec is required. Install it so that 'pkg-config --libs ocispec' succeeds, or set OCISPEC_CFLAGS and LDLIBS explicitly.)
endif

all: build

build: $(BIN)

$(BIN): $(APP_OBJ)

	@mkdir -p $(@D)
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(TEST_BIN): $(CORE_OBJ) $(TEST_OBJ)
	@mkdir -p $(@D)
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(OBJ_DIR)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

run: $(BIN)
	$(BIN)

test unit-test: $(TEST_BIN)
	$(TEST_BIN)

# Save the current Docker configuration, register the freshly built runtime,
# and restart Docker. Use `make docker-runtime-restore` to undo this manually.
docker-runtime-setup: $(BIN)
	@set -eu; \
	config='$(DOCKER_DAEMON_CONFIG)'; \
	backup='$(DOCKER_CONFIG_BACKUP)'; \
	absent='$(DOCKER_CONFIG_ABSENT)'; \
	capture='$(DOCKER_CAPTURE_LOG)'; \
	updated=$$(mktemp); \
	trap 'rm -f "$$updated"' EXIT; \
	if test -e "$$backup" || test -e "$$absent"; then \
	  echo 'yaoci: Docker configuration backup already exists; run make docker-runtime-restore first' >&2; \
	  exit 1; \
	fi; \
	sudo rm -f "$$capture"; \
	touch "$$capture"; \
	if sudo test -e "$$config"; then \
	  sudo cp --preserve=mode,ownership,timestamps "$$config" "$$backup"; \
	  sudo jq --arg name '$(DOCKER_RUNTIME)' --arg path '$(DOCKER_RUNTIME_PATH)' --arg capture "$$capture" \
	    '.runtimes = (.runtimes // {}) | .runtimes[$$name] = {"path": $$path, "runtimeArgs": ["--yaoci-debug-log", $$capture]}' \
	    "$$config" > "$$updated"; \
	else \
	  : > "$$absent"; \
	  jq -n --arg name '$(DOCKER_RUNTIME)' --arg path '$(DOCKER_RUNTIME_PATH)' --arg capture "$$capture" \
	    '{runtimes: {($$name): {path: $$path, runtimeArgs: ["--yaoci-debug-log", $$capture]}}}' > "$$updated"; \
	fi; \
	sudo install -o root -g root -m 0644 "$$updated" "$$config"; \
	if ! sudo systemctl restart docker; then \
	  if test -e "$$absent"; then \
	    sudo rm -f "$$config"; \
	    rm -f "$$absent"; \
	  else \
	    sudo cp --preserve=mode,ownership,timestamps "$$backup" "$$config"; \
	    sudo rm -f "$$backup"; \
	  fi; \
	  sudo systemctl restart docker || true; \
	  exit 1; \
	fi

# Restore the exact daemon.json state saved by docker-runtime-setup, then
# restart Docker. This is also safe to run manually after an interrupted test.
docker-runtime-restore:
	@set -eu; \
	config='$(DOCKER_DAEMON_CONFIG)'; \
	backup='$(DOCKER_CONFIG_BACKUP)'; \
	absent='$(DOCKER_CONFIG_ABSENT)'; \
	capture='$(DOCKER_CAPTURE_LOG)'; \
	if test -e "$$absent"; then \
	  sudo rm -f "$$config"; \
	elif test -e "$$backup"; then \
	  sudo cp --preserve=mode,ownership,timestamps "$$backup" "$$config"; \
	else \
	  echo 'yaoci: no saved Docker configuration to restore' >&2; \
	  exit 1; \
	fi; \
	sudo systemctl restart docker; \
	rm -f "$$absent"; \
	sudo rm -f "$$backup"

# The trap restores Docker whether the container command succeeds, fails, or
# is interrupted. yaoci only observes the bundle, so Docker failing at create
# is the expected result and means no container process was created.
docker-test: docker-runtime-setup
	@set -eu; \
	config='$(DOCKER_DAEMON_CONFIG)'; \
	backup='$(DOCKER_CONFIG_BACKUP)'; \
	absent='$(DOCKER_CONFIG_ABSENT)'; \
	cleanup() { \
	  result=$$?; \
	  if test -e "$$absent"; then \
	    sudo rm -f "$$config" && rm -f "$$absent" || result=1; \
	  elif test -e "$$backup"; then \
	    sudo cp --preserve=mode,ownership,timestamps "$$backup" "$$config" && sudo rm -f "$$backup" || result=1; \
	  else \
	    echo 'yaoci: no saved Docker configuration to restore' >&2; \
	    result=1; \
	  fi; \
	  sudo systemctl restart docker || result=1; \
	  exit $$result; \
	}; \
	trap cleanup EXIT HUP INT TERM; \
	if $(DOCKER) run --rm --runtime=$(DOCKER_RUNTIME) $(DOCKER_IMAGE) true; then \
	  echo 'yaoci: Docker unexpectedly created a container' >&2; \
	  exit 1; \
	else \
	  echo 'yaoci: Docker stopped at the expected observer-only create command'; \
	fi
	@echo '--- Docker input captured by yaoci ---'
	@sudo cat '$(DOCKER_CAPTURE_LOG)'

check: lint test

lint:
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsyntax-only $(APP_SRC) $(TEST_SRC)

debug:
	$(MAKE) clean
	$(MAKE) build CFLAGS='-std=c11 -Wall -Wextra -Wpedantic -Werror -g -O0'

release:
	$(MAKE) clean
	$(MAKE) build CFLAGS='-std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -DNDEBUG'

asan:
	$(MAKE) clean
	$(MAKE) test CFLAGS='-std=c11 -Wall -Wextra -Wpedantic -Werror -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer' LDFLAGS='-fsanitize=address,undefined'

format:
	clang-format -i $(APP_SRC) $(TEST_SRC) $(wildcard include/$(PROJECT)/*.h)

clean:
	rm -rf $(BUILD_DIR)

help:
	@printf '%s\n' \
	  'Targets:' \
	  '  build       Build the yaoci executable (default).' \
	  '  run         Build and run the executable.' \
	  '  test        Build and run unit tests.' \
	  '  docker-test Run Docker with yaoci, then restore Docker configuration.' \
	  '  docker-runtime-setup Register built yaoci with Docker for manual testing.' \
	  '  docker-runtime-restore Restore Docker configuration saved by setup.' \
	  '  docker-test prints build/docker-oci-input.log after Docker exits.' \
	  '  check       Run syntax checks and unit tests.' \
	  '  debug       Clean and build with debug flags.' \
	  '  release     Clean and build an optimized release.' \
	  '  asan        Clean and run tests with Address/UB sanitizers.' \
	  '  format      Format C sources and headers with clang-format.' \
	  '  clean       Remove generated build artifacts.'

-include $(DEPS)
