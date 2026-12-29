# Changelog

All notable changes to yaoci are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/). yaoci aims to follow
[Semantic Versioning](https://semver.org/) once it has a first release.

No version has been released or tagged yet (the build reports `0.1.0-dev`).
Everything below is the content of the first release, so it is all listed under
**Unreleased**. Until 1.0, a minor version may change the command-line or the
state-file format; such a change is marked **Breaking**.

How to use this file:

- Add a line under **Unreleased** in the same change that makes it.
- Put it under one heading: **Added** (new features), **Changed** (behavior
  changes), **Fixed** (bugs), **Security** (anything that affects safety, in
  any direction), **Removed**.
- Mark an incompatible change to a command-line option, the state file, or an
  interface in a header with **Breaking:** at the start of the line.
- Write for a user: what they can do or what now behaves differently, not
  which function changed.

## [Unreleased]

### Added

- OCI runtime commands `create`, `start`, `state`, `kill` (with `--all`) and
  `delete` (with `--force`) for a Docker `runc`-compatible shim.
  Global options `--root`, `--log`, `--log-format text|json`,
  `--systemd-cgroup`, `--rootless true|false|auto` and `--yaoci-debug-log`.
  `create` options `--bundle`, `--pid-file`, `--console-socket`,
  `--pidfd-socket`, `--no-pivot` and `--preserve-fds`.
- Per-container state under a state root (default `/run/yaoci`), locked per
  container and replaced atomically. A container's process is identified by PID
  and start time through a pidfd, so a reused PID is never signalled.
- Root filesystem entry with `pivot_root` (default), `--no-pivot`
  (move-and-chroot), or `chroot` without a mount namespace. Configured mounts
  including bind mounts, mount propagation and symlinked destinations that stay
  inside the rootfs. Masked paths, read-only paths and a read-only root.
- Standard devices and links, configured device nodes, and an ordered cgroup v2
  device policy built as an eBPF program.
- Namespaces: create mount, UTS, IPC, network, cgroup, time, PID and user
  namespaces; join network, IPC, UTS, cgroup, PID and user namespaces by path.
- User namespaces with `uidMappings` and `gidMappings`, and rootless operation
  with `--rootless` (single-ID mappings; device nodes fall back to bind mounts
  of the host's).
- Process setup: user, groups and umask, rlimits, capabilities, seccomp,
  `noNewPrivileges`, `oomScoreAdj`, scheduler, I/O priority, hostname, namespaced
  sysctls, a terminal with PTY descriptor passing, pidfd descriptor passing, and
  preserved descriptors.
- cgroup v2 management through the filesystem or native systemd transient
  scopes, with PID, memory, CPU and block-I/O limits, `kill --all`, and cleanup
  that waits for the cgroup to empty.
- All six OCI lifecycle hooks (`prestart`, `createRuntime`, `createContainer`,
  `startContainer`, `poststart`, `poststop`) with timeouts.
- Failure messages that name the failed operation, its path and `errno`, for
  mounts, root entry and most child setup steps, and for a failed `exec` at
  `start`.
- Linux 5.12 is the minimum. An older kernel gets a clear error at `create`.
- Test targets: `make check`, `make rootfs-test`, `make real-root-test`,
  `make docker-test`, `make docker-userns-test`, and `make test` for all of
  them; `make check-docs`; `make compdb` for clangd.
- Developer documentation under `docs/`, `CONTRIBUTING.md` and `SECURITY.md`.

### Changed

- Rejects, at `create`, every OCI setting it cannot enforce, instead of
  ignoring it: unsupported process, Linux and resource fields, per-mount ID
  mappings, and non-Linux bundles. See `docs/configuration.md`.

### Fixed

- Docker integration: the runtime log is runc-compatible JSON with
  `--log-format json`, the PID file has no trailing newline, and a nested state
  root under a symlinked `/var/run` works. Details are in
  `DOCKER_INTEGRATION_FIXES.md`.
- `oomScoreAdj` under a user namespace: it is written before the process
  changes user, because afterwards the kernel refuses it.
- Bind mounts keep the restrictions (`nosuid`, `nodev`, `noexec`, read-only) of
  the mount they are made from.
- A process killed during `delete` no longer leaves other cgroup members
  behind.

### Security

- Paths inside the rootfs are resolved with `openat2(RESOLVE_IN_ROOT)` and
  mounted through the opened descriptor, so an image symlink cannot point
  outside the rootfs.
- `delete --force` refuses, and keeps the state, when it cannot prove every
  process of the container would be killed (no owned cgroup and the container's
  init is not the init of its own PID namespace).
- Hooks run with an empty environment unless one is configured, and their
  output is discarded.
- Container programs start with an empty environment unless `process.env` is
  set; the host environment is never inherited.
- Not audited. yaoci has had no external security review.

### Known limits

- No AppArmor or SELinux. No mount or time namespace joins. A created time
  namespace does not contain the container process itself.
- No rootless multi-ID mappings (`newuidmap`). Rootless Docker is untested.
- Lifecycle transitions are enforced by each command, not by one table.
- A crash during `create` can leave a stopped process and a cgroup with no
  state. See [docs/state.md](docs/state.md#crash-recovery).
- Failure messages still have no `errno` for device creation, terminal pair
  creation, root reopening and a joined PID namespace fork.
- No continuous integration and no packaging yet.

[Unreleased]: https://github.com/lumbrjx/yaoci/commits/main

<!--
When the first version is tagged (for example v0.1.0), do this:

1. Rename "Unreleased" to "[0.1.0] - YYYY-MM-DD" and start a new empty
   "Unreleased" section above it.
2. Replace the link line at the bottom with:

   [Unreleased]: https://github.com/lumbrjx/yaoci/compare/v0.1.0...HEAD
   [0.1.0]: https://github.com/lumbrjx/yaoci/releases/tag/v0.1.0

3. For each later release, link it to the range from the previous tag:

   [0.2.0]: https://github.com/lumbrjx/yaoci/compare/v0.1.0...v0.2.0
-->
