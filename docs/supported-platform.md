# Supported platform

yaoci is a Linux-only runtime. It uses recent kernel features on purpose and
has no fallback for older ones.

## Requirements

| Need | Minimum | Why |
|---|---|---|
| Linux kernel | **5.12** | `openat2` (5.6) and `mount_setattr` (5.12) make mount and path handling safe. Pidfds (5.3 and 5.1) identify processes without PID reuse races. `close_range` with `CLOSE_RANGE_CLOEXEC` (5.11) protects inherited descriptors. |
| cgroups | **cgroup v2** (unified hierarchy) at `/sys/fs/cgroup` | Resource limits and the device policy use cgroup v2 files and an eBPF device program. There is no cgroup v1 support. |
| Architecture | x86_64 is the tested one | Nothing is written for one architecture, but nothing else has been run. |
| C compiler | C11 (`gcc` or `clang`), `make`, `pkg-config` | Build. |
| Libraries | `libocispec`, `libsystemd`, `libseccomp`, and `json-c` (a dependency of libocispec) | Config parsing, systemd scopes, the syscall filter, state files. |
| Docker | a version whose containerd shim runs a `runc`-compatible runtime | Tested with Docker 29. |

Optional, used when present:

- `cgroup.kill` (kernel 5.14) makes killing a whole container one write. Without
  it, yaoci signals each process.
- systemd, for `--systemd-cgroup`. The systemd cgroup driver talks to systemd
  over the system bus, so it needs a running systemd and enough privilege.
- Unprivileged user namespaces, for `--rootless`.

## What an old kernel gives

CREATE checks for the two syscalls that have no fallback before it makes
anything. On a kernel where either is missing, CREATE fails with exit status
125 and this message, and creates nothing:

```
yaoci: create: kernel too old: yaoci needs Linux 5.12 or later
```

The check calls each syscall with invalid arguments and reads the answer:
a kernel that has the call replies with `EBADF` or `EFAULT`; one without it
replies `ENOSYS`. yaoci does not compare version numbers. A sandbox that
blocks these syscalls and answers `ENOSYS` will be reported as too old; one
that answers `EPERM` will pass the check and fail later, at the mount, with the
operation and `errno` in the message.

The check is in `dp_check_kernel_support` and runs in `validate_request`. The
failing branch is not covered by a test, because it needs a kernel without the
calls (see [testing.md](testing.md#failure-injection)).

There is no cgroup v1 detection. On a host without cgroup v2, a CREATE whose
config has a `cgroupsPath` (Docker always sets one) is expected to fail with an
`ERROR_CGROUP_*` message; this is read from the code and has not been run. A
config with no `cgroupsPath` does not use a cgroup at all.

## Features that need more than the minimum

| Feature | Also needs |
|---|---|
| Resource limits, device policy | cgroup v2 mounted, `cgroupsPath` in the config, and write access to it (root, or a delegated subtree) |
| Real-time or deadline scheduling | real root (not a user namespace) |
| User namespaces | the kernel option enabled and, for an unprivileged user, a system policy that allows them (for example `user.max_user_namespaces` above 0, or `kernel.unprivileged_userns_clone` on distributions that have it) |
| Rootless | a user namespace; a single-ID mapping only (no `newuidmap`) |
| Time namespaces | kernel 5.6 or later (and see the known limit in [process-creation.md](process-creation.md#user-namespaces)) |

## Not supported

AppArmor profiles, SELinux labels, mount and time namespace joins, ID-mapped
mounts, cgroup v1, non-Linux bundles, and the `unified`, `hugepageLimits`,
`network` and `rdma` resource sections. A bundle that asks for one fails at
CREATE with `ERROR_UNSUPPORTED_OCI_CONFIG` or `ERROR_CGROUP_CONFIG`; yaoci
never runs it without the setting. See [configuration.md](configuration.md).
