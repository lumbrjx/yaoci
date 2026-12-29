# Decisions and guardrails

This file records what the project owner and the agents working with them have agreed. It exists so that a new agent can keep the same quality bar and does not re-open settled questions. Read it with `AGENTS.md` (binding rules, local only), `CLAUDE.md` (commands and architecture) and the plan files listed below.

Each entry says whether it is an **owner rule** (stated by the owner, binding), an **agreed decision** (proposed in a session and accepted by the owner), or an **open question** (not decided; ask before choosing).

## Where the plan lives

| File | Purpose |
|------|---------|
| `NEXT.local.md` (local only) | The roadmap, in phases. Work from the first incomplete item unless the owner redirects. |
| `FIX_PLAN.local.md` (local only) | The review findings from 2026-10-15, with a suggested order. All items are done. |
| `DOCKER_INTEGRATION_FIXES.md` | Why the Docker-facing behavior looks the way it does (log format, PID file, state root, create handoff). |
| `CLAUDE.md` | Build/test commands and the architecture. |
| `AGENTS.md` (local only) | Binding repository rules. |
| `docs/README.md` | The developer wiki (architecture, flows, interfaces, data plane, state, configuration, errors, testing, platform). |
| `CONTRIBUTING.md`, `CHANGELOG.md` | How to contribute, and what changed. |

**Local only means not in the repository.** `NEXT.local.md`, `FIX_PLAN.local.md` and `AGENTS.md` live on the maintainer's machine and are excluded from Git on purpose, so a fresh clone does not have them. The agents and the owner use them; a contributor does not need them: everything needed to build, change and test the code is in `CONTRIBUTING.md` and this folder, and the rules in `AGENTS.md` are summarized in `CLAUDE.md` and below.

`*.local.md` files are git-ignored on purpose. They are still the source of truth for progress: **tick an item when, and only when, the work is done and verified**, and add a short note when a part is deliberately left open (for example "needs a real-root run").

## Owner rules (binding)

1. **Never commit or push.** The owner does all Git commits and pushes. Leave changes in the working tree and say what changed. Do not offer to commit.
2. **Raw OS and libc calls live only in `src/dp_*.c`.** Everything else uses the typed interfaces in `include/yaoci/dp.h`.
3. **Reuse before adding.** Before a raw call in a data-plane file, look for an existing `dp_*` helper with the right semantics (for example `dp_write` for partial writes and `EINTR`). Add a new helper only when none fits, and keep resource-specific opening, validation and error mapping inside the owning operation instead of making a generic interface.
4. **Run `make check` after any data-plane change.** It includes the boundary check.
5. **The owner runs `make test`, `make docker-test`, `make docker-userns-test` and `make real-root-test`.** `make test` runs everything (check, real root, both Docker lifecycles); the others need sudo and the Docker ones edit Docker's daemon config. Agents run `make check` only and never `make test`. Ask the owner to run it and to paste the failure if there is one.
6. **Explain at the level asked.** When the owner says they do not understand something, rebuild the explanation from fundamentals and stay technical (real commands, real output, kernel semantics). Running a small demo in the scratchpad is welcome; do not put demos in the repo.

## Code guardrails (agreed)

- **No heap allocation and no `goto` in `src/`.** Use bounded stack buffers, early returns, and iterative walks with explicit depth caps (see `dp_cgroup_tree.c`, `dp_cgroup_signal.c`).
- **Fail closed.** An OCI setting that yaoci cannot enforce is rejected in `validate_config` (`src/oci_config.c`) with `ERROR_UNSUPPORTED_OCI_CONFIG`. It is never silently ignored. When a setting becomes supported, remove its rejection and change the test that asserted the rejection, in the same change.
- **Errors are values.** Functions return `enum error_code`; every new code gets a message in `src/errors.c`. Capture `errno` immediately, and report the primary failure before cleanup failures.
- **The boundary script is a list.** `scripts/check-dp-boundary.sh` only catches calls it names. Add every new raw call name to it.
- **Identity is a pidfd, not a number.** Never act on a stored PID with `kill(pid)` or `waitpid(pid)` for a process the runtime does not own. Open a handle with `dp_open_process` (pidfd first, then verify the start time while holding it) and signal through `dp_signal_handle`.
- **Path handling is confined.** Anything resolved inside a rootfs uses `openat2` with `RESOLVE_IN_ROOT` (or `O_NOFOLLOW` walks for rule targets). Mount onto the opened descriptor's `/proc/self/fd/N`, never onto a re-walked string, and re-open the destination after mounting so follow-up steps act on the new mount.
- **Apply privileged setup before privileges drop.** In the child, scheduler, I/O priority, umask and the root change happen before rlimits, capabilities and user; seccomp and `no_new_privs` come last, after the start gate. Keep that order when adding steps.
- **Do not widen restrictions silently.** A bind remount must carry the source mount's flags (`dp_merge_bind_flags`); `nosuid`, `nodev`, `noexec` and read-only are never dropped by omission.

## Behavior decisions (agreed)

### Root filesystem
- **`pivot_root` is the default** when the container has a mount namespace: the rootfs is first made its own private mount, then `pivot_root(".", ".")` and a lazy unmount of the old root.
- **`--no-pivot` is the explicit alternative** (move the mount over `/`, then `chroot`). It keeps the old tree attached, so it is weaker, and exists for setups that cannot pivot.
- **Without a mount namespace, plain `chroot` is used.** Pivoting there would change the host's root.
- **`root.readonly` is enforced** by remounting only the rootfs mount read-only after configured mounts and path rules, so configured mounts stay writable.
- **Tests must use a real temporary directory as rootfs, never `"/"`.** `pivot_root` cannot pivot into the mount it is already on.

### Mounts
- Destinations may pass through symlinks **only inside the rootfs** (`RESOLVE_IN_ROOT`). A dangling link, or a path of the wrong type, is rejected. Do not go back to refusing all symlinks.

### Namespaces
- `settings.namespaces` means **created**; `settings.joins` means **joined**. A kind is never both, duplicates are refused, and at most 8 are accepted.
- **Joinable today:** network, IPC, UTS, cgroup, PID, user. **Still rejected:** mount, time.
- **User namespaces** are created together with the PID namespace in one `clone()` (so `proc` mounts work), the child pauses until the parent writes `uid_map`/`gid_map`, then becomes uid/gid 0 of the new namespace (`dp_become_namespace_root`). Maps are required exactly when a user namespace is created, must map container ID 0 and the process's identities, must not overlap, and are capped at 8 lines. An unprivileged parent writes `deny` to `setgroups` first.
- **A created user namespace refuses joined namespaces** (they would belong to another user namespace). A joined user namespace is entered first, and the child then acts as its root.
- **Devices in a user namespace** cannot be `mknod`ed, so the host node is bind-mounted over a placeholder; its mode and owner are the host's, never changed.
- **`--rootless=true|false|auto`**: auto means rootless when not root. Rootless requires a user namespace. A cgroup that cannot be created is skipped only when no resource limit or device rule needs it; otherwise CREATE fails. Multi-ID mappings for an unprivileged user (`newuidmap`/`newgidmap`) are not implemented: the kernel only allows one line mapping the caller's own ID.
- A joined namespace is verified by its **descriptor** (nsfs magic and `NS_GET_NSTYPE`), not by its path.
- PID is joined in the **parent just before the fork**, then the parent's PID namespace for children is restored. **If the restore fails, the child is killed and CREATE fails.** Do not weaken this to a warning.
- Rules that depend on owning a namespace (hostname needs a created UTS namespace; `net.*` sysctls need a created network namespace; IPC keys need a created IPC namespace) are deliberate: they stop a container from changing a namespace it shares with something else.

### Sysctls
- Only `net.*`, `fs.mqueue.*` and the System V IPC keys are accepted, each requiring its created namespace and a mount namespace. Host-wide keys such as `vm.*` are refused. Names must be well-formed dotted keys; writes go through the container's own `/proc/sys`, which must be procfs.

### Process settings
- `umask` must be 0..0777. Scheduler uses `sched_setattr` and accepts the OCI flags except utilization clamps (the schema cannot carry their values). I/O priority classes are RT, BE and IDLE with levels 0..7.

### Lifecycle
- **DELETE of a `created` container works without `--force`** (matches runc). Only `running` requires it.
- **Forced DELETE proves cleanup before removing state**: kill the owned cgroup, terminate the process through its handle, wait (bounded) for `populated 0`, remove nested cgroups child-first. If cleanup cannot be proven, return the error and keep the state so DELETE can be retried.
- **Forced DELETE refuses when cleanup cannot be proven at all** (owner decision, 2026-11-21): a running container with no owned cgroup and an init that is not the init of its own PID namespace fails with `ERROR_CLEANUP_UNPROVABLE` and keeps its state, because descendants could survive init. Checked through the pidfd's `NSpid` (`dp_process_owns_pid_namespace`). A created (never started) or already stopped container is not refused.
- A cgroup that is already gone counts as empty; this is why `dp_cgroup_open` reports `ERROR_CGROUP_OPEN` for `ENOENT`.

### Lifecycle hooks
- All six OCI hooks are supported (owner decision, 2026-11-21). Paths must be absolute; a malformed hook fails CREATE with `ERROR_HOOK_CONFIG`.
- `prestart` then `createRuntime` run in the runtime while the child waits just before its root change (`hook_gate` pipe, `paused` child report); `createContainer` runs in the child's namespaces at that same point; `startContainer` runs in the child after the START gate and before `no_new_privs`/seccomp; `poststart` and `poststop` run from START and DELETE after reloading `config.json` from the persisted (canonical, absolute) bundle path.
- A failing hook before the program starts fails CREATE or START and tears the container down. A failing `poststart` or `poststop` hook is logged and does not undo anything (spec rule).
- Hooks get the OCI state JSON on stdin, an empty environment unless configured, and no stdout/stderr; the default timeout is 30 seconds. START reloads the bundle, so a bundle removed after CREATE fails START (DELETE still works).

### Docker compatibility
- Runtime logs are runc-compatible JSON when `--log-format json`; the PID file has no trailing newline; the state root can be nested and under a symlinked `/var/run`; Docker's normal lifecycle never calls `state`. Details in `DOCKER_INTEGRATION_FIXES.md`.
- The Docker test must restore the daemon config on success, failure and interruption. Do not weaken that.

## Quality bar for every change (how this session worked)

1. **Read the plan, then the code.** Find the owning `dp_*` helper before writing anything.
2. **Write the test with the change, and prove the test can fail.** After a test passes, temporarily break the fix (for example turn off `RESOLVE_IN_ROOT` symlink following, or force `chroot`), confirm the new test fails, then restore the code. Check the working tree afterwards.
3. **Run `make check`** (lint with `-Werror`, boundary check, unit tests, user-namespace tests). Also run the clang sanitizer command from `CLAUDE.md` after memory- or fd-heavy changes.
4. **Clean up after yourself.** Remove temp directories your failed runs left in `/tmp`, and kill stray `test_runtime` processes. Use `pkill -x name`, never `pkill -f`, which can match your own shell. Redirect long test output to a file and use `timeout -s KILL` so an aborted test cannot hang the shell.
5. **Report honestly.** Say what passed, what was only tested in a user namespace, and what was not run at all (Docker, real root, RT scheduling, PID-join restore). Do not tick a plan item as fully verified when part of it is not.
6. **Update the plan files** in the same session as the work.
7. **Do not expand scope.** If a change reveals a related gap, record it in the plan instead of fixing it in the same change, unless the owner asks.
8. **Update the documentation in the same change.** A new or changed function goes in `docs/interfaces.md` (`make check-docs` enforces it); changed behavior goes in the page that describes it; a user-visible change gets a line under Unreleased in `CHANGELOG.md`. The table of which change touches which page is in `CONTRIBUTING.md`. If code and a document disagree, the code is right and the document is a bug.

## Known limits and open questions

- **Minimum kernel is Linux 5.12** (owner decision, 2026-11-21), set by `mount_setattr`; `openat2` (5.6) and pidfds (5.3) are older. No fallbacks: an older kernel fails CREATE with `ERROR_KERNEL_UNSUPPORTED` (`dp_check_kernel_support`). The failing branch is untested until failure injection exists. It is stated in `README.md` and `docs/supported-platform.md`.
- **User namespaces and rootless mode:** the real-root mapping `0 -> 100000` and Docker `--userns-remap` passed in the owner's `make test` run (2026-12-19). Docker **rootless** and multi-ID (`newuidmap`) mappings have not been run.
- **Not yet verified under real root or Docker:** the PID-namespace join (the user-namespace test environment cannot switch back, so that part of the test is skipped there), RT and deadline scheduling, `docker run --network container:x`, and `--no-pivot` end to end. Ask the owner to run these when relevant.
- **`terminate_verified_process` still reaps by PID** after signalling through the handle. Safe for the runtime's own children; waiting with `waitid(P_PIDFD)` would remove the remaining window for non-children.
- **`clang-format` and gcc's sanitizer runtimes are not installed.** Use clang for ASan/UBSan.
- **Not started:** AppArmor, SELinux, a failure-injection mechanism and the rest of structured error propagation (devices, terminal creation, root reopening, joined PID fork), lifecycle transition rules, packaging and CI. The developer wiki, `CONTRIBUTING.md` and `CHANGELOG.md` exist (plan Phase 6).
