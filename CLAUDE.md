# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

Read `docs/decisions.md` too: it records the agreed decisions, guardrails and the quality bar for this project, and says where the plan files are. The developer wiki is `docs/README.md` (architecture, command flows, interfaces, data plane, state, configuration, errors, testing); update the pages a change touches in the same change (table in `CONTRIBUTING.md`).

`AGENTS.md` holds the binding repository rules and applies here in full: **never commit or push** (the user does), keep raw OS/libc calls in `src/dp_*.c` behind the typed interfaces in `include/yaoci/dp.h`, reuse an existing `dp_*` helper (e.g. `dp_write`) before adding a new one, and run `make check` after any data-plane change.

Commit messages must not carry a `Co-Authored-By` trailer (or any other attribution line); the owner is the sole author. This applies only when the owner explicitly asks for a commit or push, which is the only time one may be made.

## What this is

yaoci is a C11 OCI runtime meant to be a drop-in `runc` for Docker's containerd shim. It implements `create`, `start`, `state`, `kill`, `delete` against an OCI bundle. Build deps: `libocispec` (pkg-config `ocispec`), `libsystemd`, `libseccomp`. Needs Linux >= 5.12 (`openat2`, `mount_setattr`, pidfds); an older kernel fails CREATE with `ERROR_KERNEL_UNSUPPORTED`.

## Commands

```sh
make build            # ./build/yaoci
make check            # lint (-fsyntax-only, -Werror) + boundary check + docs check + unit-test + rootfs-test; no sudo
make unit-test        # unit tests, runs unprivileged
make real-root-test   # the same binary under sudo (real root)
make test             # EVERYTHING: check + real-root-test + docker-test + docker-userns-test; needs sudo, owner-run
make rootfs-test      # same binary under `unshare --user --map-root-user`
make check-boundaries # only the dp_* boundary script
make check-docs       # every declared function is in docs/interfaces.md; doc links and anchors resolve
make docker-test      # real Docker lifecycle; needs sudo, edits and restores /etc/docker/daemon.json
make docker-userns-test # same with Docker userns-remap (scripts/docker-userns-test.sh)
```

- All tests are one binary (`build/test_runtime`); `tests/test_main.c` calls each suite in turn. There is no per-test filter. Tests use plain `assert`.
- Privileged tests start with `if (geteuid() != 0) return;`, so they only run under `rootfs-test` (mapped root in a user namespace) or as real root. A user namespace cannot do some things real root can: join a PID namespace and switch back, join a cgroup namespace it does not own, apply RT/deadline scheduling, and write `ping_group_range` values outside its single mapped GID. Keep tests portable across both, or skip the part that needs real root.
- `make asan` needs gcc sanitizer runtimes that are not installed here; use clang instead: `make CC=clang BUILD_DIR=/tmp/san CFLAGS='-std=c11 -Wall -Wextra -Wpedantic -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer' LDFLAGS='-fsanitize=address,undefined' rootfs-test`. `clang-format` is not installed.
- `*.local.md` files (`NEXT.local.md` roadmap, `FIX_PLAN.local.md`) are git-ignored planning notes; tick items there as work completes.

## Code conventions

- No heap allocation and no `goto` in `src/` (use bounded stack buffers, early returns, iterative walks with depth caps).
- Functions return `enum error_code` (`include/yaoci/errors.h`); every new code needs a message in `src/errors.c`. Exit status is 125 for runtime failure, 2 for usage.
- Boundary script `scripts/check-dp-boundary.sh` greps non-`dp_*` files for a fixed list of call names. When a new raw call is introduced, add it to that list.
- Security posture is fail closed: OCI settings yaoci cannot enforce are rejected in `src/oci_config.c` (`validate_config`) rather than ignored.

## Architecture

Command path: `main.c` -> `parse*.c` -> `router.c` -> `cmd_{create,start,state,kill,delete}.c`. Commands orchestrate; they call `process_*` (process lifecycle), `state*.c` (persisted container state), and `cgroup.c`.

- **`oci_config.c`** is the only place that touches libocispec types. It validates and translates a bundle's `config.json` into the plain `struct process_settings` / `cgroup_settings` (`include/yaoci/process.h`), which borrow pointers into the config. Everything downstream is schema-independent.
- **Data plane (`dp_*.c`)** holds every syscall: mounts, devices, cgroups (filesystem + native sd-bus systemd scopes), seccomp, capabilities, namespaces, sysctls, scheduling, sockets, state store I/O, logging. `dp.h` is the typed contract; `dp_policy.c` provides bounded retry.
- **CREATE flow** (`process_create.c` -> `process_spawn.c` -> `process_child.c`): `validate_request` -> prepare cgroup -> fork/clone the child (clone with `CLONE_NEWPID` when a PID namespace is created, `dp_fork_joined` otherwise) -> the child sets up and reports "ready" on an error pipe, then blocks on the start gate -> the parent `SIGSTOP`s it from the outer PID namespace and confirms it is stopped -> identity (PID + start time) and cgroup are persisted. The child's setup order in `run_process_child` matters: oomScoreAdj (before a user namespace changes our uid), join namespaces, create namespaces, hostname, then (mount namespace) isolate rootfs as its own mount, apply mounts, devices, sysctls, masked/read-only paths, root read-only remount, then `dp_enter_root` (pivot_root, or `--no-pivot` move+chroot, or plain chroot with no mount namespace), scheduler/ioprio/umask, rlimits, capabilities, user, then wait at the gate, then startContainer hooks, no-new-privs, seccomp, `exec`. When prestart/createRuntime/createContainer/startContainer hooks exist, the child pauses just before `dp_enter_root` (`hook_gate`) while the parent runs prestart and createRuntime; hook execution lives in `dp_hook.c` and `hooks.c`.
- **Tests can inspect a created container** because CREATE leaves the child stopped after all setup: read `/proc/<pid>/{root,ns,status}` or syscalls on the pid. Mount-namespace tests need a real temp rootfs directory, never `"/"`, because `pivot_root` cannot pivot into the current root.
- **Namespaces**: `settings.namespaces` is the set to *create*; `settings.joins` (OCI `path`) is the set to *join*. A kind is never both. Rules like "hostname needs a private UTS namespace" and "net.* sysctls need a private network namespace" depend on that split. Mount and time joins are still rejected; user namespaces can be created (clone + ID maps written by the parent while the child pauses) or joined, and `--rootless` requires one.
- **Process identity**: persisted state stores PID plus kernel start time. START/KILL/DELETE open a pidfd first (`dp_open_process`), verify the start time while holding it, and signal only through the handle, so a recycled PID is never signalled.
- **DELETE**: kills the owned cgroup (`cgroup.kill`), terminates the process via its handle, waits for `cgroup.events populated 0` (bounded), removes nested cgroups child-first, and only then deletes state. A cleanup that cannot be proven keeps the state so DELETE can be retried.
- **Mount destinations** resolve with `openat2(RESOLVE_IN_ROOT)` so in-image symlinks (e.g. `/var/run -> /run`) work but can never leave the rootfs; mounts target `/proc/self/fd/N` of the opened destination, and later remount/propagation steps re-open the destination so they act on the new mount.
- **Docker specifics** (see `DOCKER_INTEGRATION_FIXES.md`): runtime log must be runc-compatible JSON when `--log-format json`; the PID file is written without a trailing newline; the state root may be nested and under a symlinked `/var/run`; Docker never calls `state` itself.
