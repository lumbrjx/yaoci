PROJECT      := yaoci
BUILD_DIR    := build
OBJ_DIR      := $(BUILD_DIR)/obj
BIN          := $(BUILD_DIR)/$(PROJECT)
TEST_BIN     := $(BUILD_DIR)/test_runtime
DOCKER       ?= docker
DOCKER_RUNTIME ?= yaoci
DOCKER_IMAGE ?= alpine:3.20
DOCKER_TEST_NAME ?= yaoci-integration-test
DOCKER_TEST_PROGRAM ?= /bin/busybox
DOCKER_TEST_MARKER ?= yaoci-docker-ok
DOCKER_TEST_PIDS ?= 16
DOCKER_TEST_MEMORY ?= 67108864
DOCKER_TEST_MEMORY_RESERVATION ?= 33554432
DOCKER_TEST_MEMORY_SWAP_TOTAL ?= 100663296
DOCKER_TEST_SWAP ?= 33554432
DOCKER_TEST_CPU_SHARES ?= 512
DOCKER_TEST_CPU_WEIGHT ?= 59
DOCKER_TEST_CPUS ?= 0.5
DOCKER_TEST_CPU_MAX ?= 50000 100000
DOCKER_TEST_IO_SHARES ?= 500
DOCKER_TEST_IO_WEIGHT ?= 4950
DOCKER_TEST_TIMEOUT ?= 30
DOCKER_CLEANUP_TIMEOUT ?= 10
TIMEOUT      ?= timeout
DOCKER_DAEMON_CONFIG ?= /etc/docker/daemon.json
DOCKER_RUNTIME_PATH := $(abspath $(BIN))
DOCKER_CONFIG_BACKUP := $(BUILD_DIR)/docker-daemon.json.before-yaoci
DOCKER_CONFIG_ABSENT := $(BUILD_DIR)/docker-daemon.json.was-absent
DOCKER_CAPTURE_LOG := $(abspath $(BUILD_DIR)/docker-oci-input.log)
DOCKER_STATE_ROOT ?= /var/run/docker/runtime-runc/moby

CC           ?= cc
PKG_CONFIG   ?= pkg-config
OCISPEC_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags ocispec 2>/dev/null)
OCISPEC_LIBS   ?= $(shell $(PKG_CONFIG) --libs ocispec 2>/dev/null)
SYSTEMD_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags libsystemd 2>/dev/null)
SYSTEMD_LIBS   ?= $(shell $(PKG_CONFIG) --libs libsystemd 2>/dev/null)
SECCOMP_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags libseccomp 2>/dev/null)
SECCOMP_LIBS   ?= $(shell $(PKG_CONFIG) --libs libseccomp 2>/dev/null)
CPPFLAGS     := -D_GNU_SOURCE -Iinclude -Isrc -MMD -MP $(OCISPEC_CFLAGS) $(SYSTEMD_CFLAGS) $(SECCOMP_CFLAGS)
LINT_CPPFLAGS := $(filter-out -MMD -MP,$(CPPFLAGS))
CFLAGS       ?= -std=c11 -Wall -Wextra -Wpedantic -Werror -g -O0
LDFLAGS      ?=
LDLIBS       ?= $(OCISPEC_LIBS) $(SYSTEMD_LIBS) $(SECCOMP_LIBS) -lm

APP_SRC      := $(shell find src -type f -name '*.c')
CORE_SRC     := $(filter-out src/main.c,$(APP_SRC))
TEST_SRC     := $(wildcard tests/*.c)
APP_OBJ      := $(APP_SRC:%.c=$(OBJ_DIR)/%.o)
CORE_OBJ     := $(CORE_SRC:%.c=$(OBJ_DIR)/%.o)
TEST_OBJ     := $(TEST_SRC:%.c=$(OBJ_DIR)/%.o)
DEPS         := $(APP_OBJ:.o=.d) $(TEST_OBJ:.o=.d)

.DEFAULT_GOAL := build
.PHONY: all build run test unit-test rootfs-test real-root-test docker-runtime-setup docker-runtime-restore docker-test docker-userns-test check check-boundaries check-docs clean debug release asan format lint compdb help

ifeq ($(strip $(OCISPEC_LIBS)),)
$(error libocispec is required. Install it so that 'pkg-config --libs ocispec' succeeds, or set OCISPEC_CFLAGS and LDLIBS explicitly.)
endif

ifeq ($(strip $(SYSTEMD_LIBS)),)
$(error libsystemd is required. Install its development package so that 'pkg-config --libs libsystemd' succeeds.)
endif

ifeq ($(strip $(SECCOMP_LIBS)),)
$(error libseccomp is required. Install its development package so that 'pkg-config --libs libseccomp' succeeds.)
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

unit-test: $(TEST_BIN)
	$(TEST_BIN)

# The whole suite as real root: PID/cgroup joins, RT scheduling and the
# 0->100000 ID mapping, which a user namespace cannot exercise. Needs sudo.
real-root-test: $(TEST_BIN)
	sudo $(TEST_BIN)

# Everything, in order: syntax + boundary + unit + user-namespace tests (the
# same as `make check`), the suite as real root, then both Docker lifecycles.
# It needs sudo and edits and restores /etc/docker/daemon.json, so the owner
# runs it. Every stage runs even if an earlier one fails, and Docker is
# restored after each. The final summary and exit status cover all stages.
# Colors appear only on a terminal; set NO_COLOR=1 to turn them off.
test:
	@failed=; \
	if test -t 1 && test -z "$${NO_COLOR:-}"; then \
	  green=$$(printf '\033[1;32m'); red=$$(printf '\033[1;31m'); \
	  blue=$$(printf '\033[1;34m'); reset=$$(printf '\033[0m'); \
	else \
	  green=; red=; blue=; reset=; \
	fi; \
	for stage in check real-root-test docker-test docker-userns-test; do \
	  echo "$${blue}=== make $$stage ===$${reset}"; \
	  if $(MAKE) --no-print-directory $$stage; then \
	    echo "$${green}=== $$stage: PASS ===$${reset}"; \
	  else \
	    echo "$${red}=== $$stage: FAIL ===$${reset}"; \
	    failed="$$failed $$stage"; \
	  fi; \
	done; \
	if test -n "$$failed"; then \
	  echo "$${red}yaoci: failed stages:$$failed$${reset}" >&2; \
	  exit 1; \
	fi; \
	echo "$${green}yaoci: all test stages passed$${reset}"

# Exercise privileged rootfs assertions in an isolated user namespace when
# supported by the host kernel. The ordinary test suite remains rootless.
rootfs-test: $(TEST_BIN)
	@if command -v unshare >/dev/null 2>&1 && \
	  unshare --user --map-root-user true >/dev/null 2>&1; then \
	  unshare --user --map-root-user $(TEST_BIN); \
	else \
	  echo 'yaoci: rootfs test skipped; user namespaces are unavailable'; \
	fi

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
	sudo systemctl reset-failed docker.service docker.socket; \
	if ! sudo systemctl restart docker; then \
	  if test -e "$$absent"; then \
	    sudo rm -f "$$config"; \
	    rm -f "$$absent"; \
	  else \
	    sudo cp --preserve=mode,ownership,timestamps "$$backup" "$$config"; \
	    sudo rm -f "$$backup"; \
	  fi; \
	  sudo systemctl reset-failed docker.service docker.socket || true; \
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
	sudo systemctl reset-failed docker.service docker.socket; \
	sudo systemctl restart docker; \
	rm -f "$$absent"; \
	sudo rm -f "$$backup"

# A Docker lifecycle under `userns-remap`: Docker hands yaoci a user namespace with ID
# mappings, and the script checks them from inside and outside the container.
docker-userns-test: $(BIN)
	DOCKER='$(DOCKER)' DOCKER_IMAGE='$(DOCKER_IMAGE)' \
	  DOCKER_DAEMON_CONFIG='$(DOCKER_DAEMON_CONFIG)' \
	  sh scripts/docker-userns-test.sh

# Require a complete Docker lifecycle through yaoci. The image-only BusyBox
# path proves that the command ran inside the bundle rootfs rather than on the
# host. The trap removes test artifacts and restores Docker on every exit path.
docker-test: docker-runtime-setup
	@set -eu; \
	config='$(DOCKER_DAEMON_CONFIG)'; \
	backup='$(DOCKER_CONFIG_BACKUP)'; \
	absent='$(DOCKER_CONFIG_ABSENT)'; \
	capture='$(DOCKER_CAPTURE_LOG)'; \
	name='$(DOCKER_TEST_NAME)'; \
	test_timeout='$(DOCKER_TEST_TIMEOUT)'; \
	cleanup_timeout='$(DOCKER_CLEANUP_TIMEOUT)'; \
	output=$$(mktemp); \
	state_output=$$(mktemp); \
	owns_container=0; \
	cleanup() { \
	  result=$$?; \
	  trap - EXIT HUP INT TERM; \
	  if test "$$owns_container" -eq 1 && \
	     $(TIMEOUT) "$$cleanup_timeout" $(DOCKER) container inspect "$$name" \
	       >/dev/null 2>&1; then \
	    if ! $(TIMEOUT) "$$cleanup_timeout" $(DOCKER) rm --force "$$name" \
	      >/dev/null 2>&1; then \
	      echo "yaoci: could not remove test container $$name" >&2; \
	      result=1; \
	    fi; \
	  fi; \
	  rm -f "$$output" "$$state_output"; \
	  if test -e "$$absent"; then \
	    sudo rm -f "$$config" && rm -f "$$absent" || result=1; \
	  elif test -e "$$backup"; then \
	    sudo cp --preserve=mode,ownership,timestamps "$$backup" "$$config" && sudo rm -f "$$backup" || result=1; \
	  else \
	    echo 'yaoci: no saved Docker configuration to restore' >&2; \
	    result=1; \
	  fi; \
	  sudo systemctl reset-failed docker.service docker.socket || result=1; \
	  sudo systemctl restart docker || result=1; \
	  exit $$result; \
	}; \
	trap cleanup EXIT; \
	trap 'exit 130' HUP INT TERM; \
	if ! $(TIMEOUT) "$$test_timeout" $(DOCKER) info >/dev/null; then \
	  echo 'yaoci: Docker daemon is unavailable' >&2; \
	  exit 1; \
	fi; \
	if $(TIMEOUT) "$$test_timeout" $(DOCKER) container inspect "$$name" \
	  >/dev/null 2>&1; then \
	  echo "yaoci: test container $$name already exists" >&2; \
	  exit 1; \
	fi; \
	owns_container=1; \
	if ! $(TIMEOUT) "$$test_timeout" $(DOCKER) run --detach --name "$$name" \
	  --runtime='$(DOCKER_RUNTIME)' --pids-limit='$(DOCKER_TEST_PIDS)' \
	  --memory='$(DOCKER_TEST_MEMORY)' \
	  --memory-reservation='$(DOCKER_TEST_MEMORY_RESERVATION)' \
	  --memory-swap='$(DOCKER_TEST_MEMORY_SWAP_TOTAL)' \
	  --cpu-shares='$(DOCKER_TEST_CPU_SHARES)' \
	  --cpus='$(DOCKER_TEST_CPUS)' \
	  --blkio-weight='$(DOCKER_TEST_IO_SHARES)' \
	  '$(DOCKER_IMAGE)' \
	  '$(DOCKER_TEST_PROGRAM)' sh -c \
	  'echo yaoci-probe-rootfs && \
	   test -f /etc/alpine-release && test -c /dev/null && \
	   echo yaoci-probe-allowed-mknod && \
	   /bin/busybox mknod /tmp/yaoci-allowed-device c 1 3 && \
	   echo yaoci-probe-allowed-write && \
	   echo yaoci-device-ok >/tmp/yaoci-allowed-device && \
	   echo yaoci-probe-forbidden-mknod && \
	   ! /bin/busybox mknod /tmp/yaoci-forbidden-device c 10 229 2>/dev/null && \
	   echo $(DOCKER_TEST_MARKER) && exec /bin/busybox sleep 30' \
	  >/dev/null; then \
	  echo 'yaoci: Docker create/start failed' >&2; \
	  sudo cat "$$capture" || true; \
	  exit 1; \
	fi; \
	if test "$$($(TIMEOUT) "$$test_timeout" $(DOCKER) inspect \
	  --format '{{.State.Running}}' "$$name")" != true; then \
	  echo 'yaoci: Docker did not observe a running container' >&2; \
	  $(TIMEOUT) "$$test_timeout" $(DOCKER) inspect \
	    --format 'state={{json .State}}' "$$name" >&2 || true; \
	  echo 'yaoci: container output:' >&2; \
	  $(TIMEOUT) "$$test_timeout" $(DOCKER) logs "$$name" >&2 || true; \
	  exit 1; \
	fi; \
	runtime_id=$$($(TIMEOUT) "$$test_timeout" $(DOCKER) inspect \
	  --format '{{.Id}}' "$$name"); \
	if ! sudo '$(DOCKER_RUNTIME_PATH)' --yaoci-debug-log "$$capture" \
	  --root '$(DOCKER_STATE_ROOT)' state "$$runtime_id" \
	  >"$$state_output"; then \
	  echo 'yaoci: explicit state command failed' >&2; \
	  exit 1; \
	fi; \
	if ! jq -e --arg id "$$runtime_id" \
	  '.id == $$id and .status == "running" and .pid > 0' \
	  "$$state_output" >/dev/null; then \
	  echo 'yaoci: state command returned invalid container state' >&2; \
	  cat "$$state_output" >&2; \
	  exit 1; \
	fi; \
	runtime_pid=$$(jq -r '.pid' "$$state_output"); \
	cgroup_path=$$(awk -F: '$$1 == "0" {print $$3}' "/proc/$$runtime_pid/cgroup"); \
	if test -z "$$cgroup_path" || \
	   test "$$(sudo cat "/sys/fs/cgroup$$cgroup_path/pids.max")" != \
	     '$(DOCKER_TEST_PIDS)'; then \
	  echo 'yaoci: configured PID limit was not enforced' >&2; \
	  exit 1; \
	fi; \
	if test "$$(sudo cat "/sys/fs/cgroup$$cgroup_path/memory.max")" != \
	     '$(DOCKER_TEST_MEMORY)' || \
	   test "$$(sudo cat "/sys/fs/cgroup$$cgroup_path/memory.low")" != \
	     '$(DOCKER_TEST_MEMORY_RESERVATION)' || \
	   test "$$(sudo cat "/sys/fs/cgroup$$cgroup_path/memory.swap.max")" != \
	     '$(DOCKER_TEST_SWAP)'; then \
	  echo 'yaoci: configured memory limits were not enforced' >&2; \
	  exit 1; \
	fi; \
	if test "$$(sudo cat "/sys/fs/cgroup$$cgroup_path/cpu.weight")" != \
	     '$(DOCKER_TEST_CPU_WEIGHT)' || \
	   test "$$(sudo cat "/sys/fs/cgroup$$cgroup_path/cpu.max")" != \
	     '$(DOCKER_TEST_CPU_MAX)'; then \
	  echo 'yaoci: configured CPU limits were not enforced' >&2; \
	  exit 1; \
	fi; \
	if test "$$(sudo awk '$$1 == "default" {print $$2}' \
	     "/sys/fs/cgroup$$cgroup_path/io.weight")" != \
	     '$(DOCKER_TEST_IO_WEIGHT)'; then \
	  echo 'yaoci: configured block-I/O weight was not enforced' >&2; \
	  exit 1; \
	fi; \
	attempt=0; \
	while ! $(TIMEOUT) "$$test_timeout" $(DOCKER) logs "$$name" \
	      >"$$output" 2>/dev/null || \
	      ! grep -Fxq '$(DOCKER_TEST_MARKER)' "$$output"; do \
	  attempt=$$((attempt + 1)); \
	  if test "$$attempt" -ge 20; then \
	    echo 'yaoci: container rootfs/output check failed' >&2; \
	    cat "$$output" >&2; \
	    exit 1; \
	  fi; \
	  sleep 0.1; \
	done; \
	if ! $(TIMEOUT) "$$test_timeout" $(DOCKER) stop --time 1 "$$name" \
	  >/dev/null; then \
	  echo 'yaoci: Docker stop/kill failed' >&2; \
	  exit 1; \
	fi; \
	if ! $(TIMEOUT) "$$test_timeout" $(DOCKER) rm "$$name" >/dev/null; then \
	  echo 'yaoci: Docker delete failed' >&2; \
	  exit 1; \
	fi; \
	owns_container=0; \
	if $(TIMEOUT) "$$test_timeout" $(DOCKER) container inspect "$$name" \
	  >/dev/null 2>&1; then \
	  echo 'yaoci: Docker still reports the removed test container' >&2; \
	  exit 1; \
	fi; \
	for command in create start kill delete; do \
	  if ! sudo grep -Eq "argv\\[[0-9]+\\]: $$command$$" "$$capture"; then \
	    echo "yaoci: Docker never invoked $$command" >&2; \
	    sudo cat "$$capture" || true; \
	    exit 1; \
	  fi; \
	done; \
	if ! sudo grep -Eq 'argv\[[0-9]+\]: state$$' "$$capture"; then \
	  echo 'yaoci: integration test never exercised state' >&2; \
	  sudo cat "$$capture" || true; \
	  exit 1; \
	fi; \
	echo '--- Docker input captured by yaoci ---'; \
	sudo cat "$$capture"; \
	echo 'yaoci: Docker integration test passed'

check: lint check-boundaries check-docs unit-test rootfs-test

check-boundaries:
	sh scripts/check-dp-boundary.sh

# Every declared function is in docs/interfaces.md, and doc links resolve.
check-docs:
	sh scripts/check-docs.sh

lint:
	$(CC) $(LINT_CPPFLAGS) $(CFLAGS) -fsyntax-only $(APP_SRC) $(TEST_SRC)

debug:
	$(MAKE) clean
	$(MAKE) build CFLAGS='-std=c11 -Wall -Wextra -Wpedantic -Werror -g -O0'

release:
	$(MAKE) clean
	$(MAKE) build CFLAGS='-std=c11 -Wall -Wextra -Wpedantic -Werror -O2 -DNDEBUG'

asan:
	$(MAKE) clean
	$(MAKE) unit-test CFLAGS='-std=c11 -Wall -Wextra -Wpedantic -Werror -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer' LDFLAGS='-fsanitize=address,undefined'

format:
	clang-format -i $(APP_SRC) $(TEST_SRC) $(wildcard include/$(PROJECT)/*.h)

clean:
	rm -rf $(BUILD_DIR)
	rm -f a-*.d

# clangd reads this file to find every .c file. Without it, go to definition stops at the header.
compdb:
	@{ printf '[\n'; sep=''; for f in $(APP_SRC) $(TEST_SRC); do \
	  printf '%s{"directory":"%s","file":"%s","command":"%s %s %s -c %s"}' "$$sep" "$(CURDIR)" "$$f" "$(CC)" "$(LINT_CPPFLAGS)" "$(CFLAGS)" "$$f"; \
	  sep=$$',\n'; done; printf '\n]\n'; } > compile_commands.json
	@echo 'wrote compile_commands.json'

help:
	@printf '%s\n' \
	  'Targets:' \
	  '  build       Build the yaoci executable (default).' \
	  '  run         Build and run the executable.' \
	  '  test        Run everything: check, real-root-test, docker-test, docker-userns-test (needs sudo).' \
	  '  unit-test   Build and run the unit tests unprivileged.' \
	  '  real-root-test Run the unit tests as real root (sudo).' \
	  '  docker-userns-test Docker lifecycle with userns-remap (needs sudo).' \
	  '  rootfs-test Verify chroot isolation in a disposable user namespace.' \
	  '  docker-test Require a complete Docker lifecycle through yaoci.' \
	  '  docker-runtime-setup Register built yaoci with Docker for manual testing.' \
	  '  docker-runtime-restore Restore Docker configuration saved by setup.' \
	  '  docker-test always restores Docker and prints its captured runtime calls.' \
	  '  check       Run syntax, boundary, docs, unit and user-namespace tests (no sudo).' \
	  '  check-boundaries Reject raw platform calls outside dp modules.' \
	  '  check-docs  Require every declared function in docs and every doc link to resolve.' \
	  '  debug       Clean and build with debug flags.' \
	  '  release     Clean and build an optimized release.' \
	  '  asan        Clean and run tests with Address/UB sanitizers.' \
	  '  format      Format C sources and headers with clang-format.' \
	  '  compdb      Write compile_commands.json so clangd can jump to .c files.' \
	  '  clean       Remove generated build artifacts.'

-include $(DEPS)
