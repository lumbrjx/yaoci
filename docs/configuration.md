# Configuration

How yaoci reads a bundle's `config.json`, and what each supported field does.

## The pipeline

```
<bundle>/config.json
   |  load_config            dp_open_config + libocispec parse        ERROR_CONFIG_*
   |  validate_config        required fields, fail-closed rejections  ERROR_*_CONFIG, ERROR_UNSUPPORTED_*
   |  validate_cgroup_config resource values and the cgroup manager   ERROR_CGROUP_CONFIG
   |  resolve_rootfs         root.path, kept inside the bundle        ERROR_ROOTFS_*
   |  config_process         -> struct process_settings
   |  config_cgroup          -> struct cgroup_settings
   v
create_process(request)      validate_request re-checks the settings  ERROR_*
```

Only `oci_config.c` knows the OCI schema. Everything after `config_process`
works on plain settings structs that **borrow** from the parsed document (see
[architecture.md](architecture.md#ownership-and-borrowing)).

**Fail closed.** A setting that yaoci cannot enforce is rejected at CREATE with
an error. It is never silently ignored, because a container that runs without
the restriction the author asked for is worse than a container that does not
start.

The same validation functions (`dp_validate_*`) run twice: once in the parent
before any resource exists, and once in the child just before the setting is
applied.

Limits that apply everywhere: at most 64 mounts, 64 devices, 16 rlimits,
8 namespace joins, 8 ID-map lines per kind, 8 hooks per stage, 128 seccomp
rules, 64 device-policy rules, 64 block-I/O device entries. More than the limit
is an error, not a truncation.

## Top level

| Field | Behavior |
|---|---|
| `ociVersion` | Must start with `1.`; otherwise `ERROR_UNSUPPORTED_OCI_VERSION`. |
| `root.path` | Required. Resolved against the bundle and must stay inside it (`ERROR_ROOTFS_OUTSIDE_BUNDLE`). Must be a directory. |
| `root.readonly` | The rootfs mount is remounted read-only after all other setup. Needs a mount namespace. |
| `hostname` | Set in the container's UTS namespace. At most 64 characters. Needs a **created** UTS namespace. |
| `domainname` | Rejected. |
| `annotations` | Ignored. |
| `solaris`, `windows`, `vm`, `zos`, `freebsd` | Rejected (`ERROR_NON_LINUX_CONFIG`). |

## `process`

| Field | Behavior |
|---|---|
| `args` | Required, first element non-empty. Run with `execvp`. |
| `cwd` | Required, absolute. `chdir` after the root is entered. |
| `env` | The program's environment. If absent the program gets an empty one; the host environment is never inherited. |
| `terminal` | A PTY pair; the master goes to `--console-socket`. See [process-creation.md](process-creation.md#terminal). |
| `user.uid`, `user.gid`, `user.additionalGids` | `setgroups`, `setgid`, `setuid`, in that order, after capabilities are prepared. |
| `user.umask` | `umask`, 0 to 0777. |
| `user.username` | Rejected. |
| `rlimits` | Up to 16 `RLIMIT_*`; each name once; soft not above hard. |
| `noNewPrivileges` | `prctl(PR_SET_NO_NEW_PRIVS)` just before seccomp. |
| `oomScoreAdj` | -1000 to 1000, written before any user change (see [process-creation.md](process-creation.md#the-childs-setup-order)). Lowering below the inherited minimum needs a privilege a created user namespace does not have. |
| `capabilities` | Five sets: `bounding`, `permitted`, `effective`, `inheritable`, `ambient`. Names must be known, each at most once per set, `effective` within `permitted`, `ambient` within `permitted` and `inheritable`. If `capabilities` is absent the inherited sets are left alone. |
| `scheduler` | `sched_setattr`. Policy and flags are checked; priority 1 to 99 only for FIFO and RR; runtime, deadline, period only for DEADLINE. Real-time policies need real root. |
| `ioPriority` | `ioprio_set`; class RT, BE or IDLE; level 0 to 7. |
| `commandLine`, `consoleSize`, `apparmorProfile`, `selinuxLabel`, `execCPUAffinity` | Rejected. |

## `mounts`

Applied in order, in the new mount namespace. `destination` must be absolute
and `type` non-empty. `source` and `options` are passed on. Options are parsed
into mount flags, propagation (`private`, `shared`, `slave`, `unbindable` and
their recursive forms) and filesystem data. `bind` and `rbind` make bind
mounts. A per-mount `uidMappings` or `gidMappings` (ID-mapped mounts) is
rejected. Mounts need a mount namespace. See
[process-creation.md](process-creation.md#mounts).

## `hooks`

Stages: `prestart`, `createRuntime`, `createContainer`, `startContainer`,
`poststart`, `poststop`. Up to 8 per stage. Each needs an absolute `path`; a
`timeout`, if given, must be positive (seconds, default 30); `args`, if given,
must be a non-empty array; every `env` entry must be `NAME=value`. A malformed
hook fails CREATE. Where each stage runs is in
[process-creation.md](process-creation.md#hooks-inside-create). `poststart` and
`poststop` failures are printed, not fatal.

## `linux`

| Field | Behavior |
|---|---|
| `namespaces` | Types `mount`, `uts`, `ipc`, `network`, `cgroup`, `time`, `pid`, `user`. Without `path`: create. With `path`: join (network, IPC, UTS, cgroup, PID and user only). A type may appear once. Mount and time cannot be joined. |
| `uidMappings`, `gidMappings` | Required when, and only when, a user namespace is created. Container ID 0 must be mapped, `process.user` must be mapped, at most 8 lines, no overlaps, ranges must fit 32 bits. |
| `devices` | Character, block and FIFO nodes (`c`, `u`, `b`, `p`) created below the rootfs, default mode 0666, owner 0:0. Need a mount namespace. |
| `sysctl` | Only `net.*` (needs a created network namespace), `fs.mqueue.*` and the System V IPC keys (need a created IPC namespace). Written through the container's `/proc/sys`. Anything else, such as `vm.*`, is rejected because it is host-wide. |
| `maskedPaths`, `readonlyPaths` | See [process-creation.md](process-creation.md#mounts). Need a mount namespace. |
| `seccomp` | Compiled with libseccomp. Known actions, architectures and flags; syscall names are resolved; argument comparisons supported. `SCMP_ACT_NOTIFY` and listeners are rejected. |
| `cgroupsPath` | Where the cgroup goes. Required if any resource limit is set. With `--systemd-cgroup` it must be `slice:prefix:name`. |
| `resources` | See below. |
| `rootfsPropagation`, `mountLabel`, `intelRdt`, `memoryPolicy`, `personality`, `timeOffsets`, `netDevices` | Rejected. |

### `linux.resources`

All of these are written to cgroup v2 files, so a `cgroupsPath` is required.

| OCI field | cgroup v2 file | Notes |
|---|---|---|
| `pids.limit` | `pids.max` | -1 means unlimited. |
| `memory.limit` | `memory.max` | -1 means unlimited. |
| `memory.reservation` | `memory.low` | |
| `memory.swap` | `memory.swap.max` | OCI's value is memory plus swap, so yaoci subtracts the limit. Needs `limit` unless -1, and must not be below it. |
| `cpu.shares` | `cpu.weight` | Converted to the 1 to 10000 weight scale. |
| `cpu.quota`, `cpu.period` | `cpu.max` | Quota not 0; period 1000 to 1000000. |
| `cpu.burst`, `cpu.idle` | `cpu.max.burst`, `cpu.idle` | Burst not above quota; idle 0 or 1. |
| `cpu.cpus`, `cpu.mems` | `cpuset.cpus`, `cpuset.mems` | Kernel range syntax, such as `0-3,6`. |
| `blockIO.weight` and per-device `weight` | `io.weight` | OCI's 10 to 1000 is converted to 1 to 10000. |
| `blockIO` throttles | `io.max` | Read and write bytes and operations per second, one entry per device. |
| `devices` | an eBPF device program | Ordered rules; the later rule wins. A rule needs a type (`a`, `b`, `c`) and access (`r`, `w`, `m`). |

Rejected: `unified`, `hugepageLimits`, `network`, `rdma`, real-time CPU
(`realtimeRuntime`, `realtimePeriod`), and the legacy memory controls (`kernel`,
`kernelTCP`, `swappiness`, `disableOOMKiller`, `useHierarchy`,
`checkBeforeUpdate`).

## Command-line settings that are not in `config.json`

| Option | Effect |
|---|---|
| `--bundle` | The bundle directory (default `.`). |
| `--pid-file` | Write the container PID here, without a trailing newline. |
| `--console-socket`, `--pidfd-socket` | Receive the PTY master or a pidfd. |
| `--no-pivot` | Enter the root with move-and-chroot instead of `pivot_root`. |
| `--preserve-fds N` | Keep descriptors 3 to 2+N open in the container. They must be open when CREATE runs. |
| `--rootless true\|false\|auto` | Rootless needs a user namespace. `auto` means rootless when the caller is not root. |
| `--systemd-cgroup` | Use systemd transient scopes for cgroups. |
| `--root` | The state directory. |

## Adding support for a field

1. Remove the rejection in `validate_supported_settings` (or its helper) and
   add validation for the field's values.
2. Add the plain field to `process_settings` or `cgroup_settings` in
   `include/yaoci/process.h`, and fill it in `config_process` or
   `config_cgroup`.
3. Enforce it in a `dp_*` function and call it from `process_child.c` or
   `cgroup.c`, at the right place in the setup order.
4. Test it ([testing.md](testing.md)), then update this page.
