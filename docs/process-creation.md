# Process creation

Everything CREATE does to turn a bundle into a stopped container process. The
code is `process_create.c` (parent), `process_spawn.c` (fork or clone, and the
parent's wait), `process_child.c` (the child) and the `dp_*` functions they
call. The big picture is in [command-flows.md](command-flows.md).

## Two processes, one handshake

CREATE runs in two processes that talk through pipes:

- the **parent** is the `yaoci create` command;
- the **child** becomes the container process.

The child sets itself up, tells the parent it is ready, then waits. The parent
freezes it with `SIGSTOP` and records its identity. START later wakes it.

### Why a stopped child

CREATE must return once the container is fully set up but before the user's
program runs. Leaving the child stopped, after all setup, makes that state
inspectable: tests read `/proc/<pid>/{root,ns,status}` of a created container.

## The child's setup order

The order matters. Each step needs something the previous one provided.

| # | Step | Function | Why here |
|---|---|---|---|
| 1 | Write `oomScoreAdj` | `dp_set_oom_score_adj` | Before the uid changes. After a switch to a mapped uid the process is not dumpable and `/proc/self/oom_score_adj` refuses it. |
| 2 | Wait for ID maps, become namespace root | `pause_for_parent`, `dp_become_namespace_root` | Only with a created user namespace. Only the parent may write the maps. |
| 3 | Join namespaces by path | `dp_join_namespaces` | User namespace first: it grants the right to join the others. PID is joined earlier, by the fork. |
| 4 | Create namespaces | `dp_enter_namespaces` | `unshare` for mount, UTS, IPC, network, cgroup, time. PID and user were created by `clone`. |
| 5 | Hostname | `dp_set_hostname` | Needs the new UTS namespace, or it would rename the host. |
| 6 | Mount namespace only: reopen the rootfs, make it its own mount | `dp_reopen_root`, `dp_isolate_root` | The new namespace must not share mounts with the host. |
| 7 | Mounts | `dp_apply_mounts` | In configured order. |
| 8 | Standard devices and links | `dp_create_standard_devices`, `dp_create_standard_device_links` | Only when a configured mount replaced `/dev`. |
| 9 | Configured device nodes | `dp_create_devices` | After mounts, so `/dev` exists. |
| 10 | Sysctls | `dp_apply_sysctls` | Through the rootfs's own `/proc/sys`, so `/proc` must be mounted first. |
| 11 | Masked and read-only paths | `dp_apply_path_rules` | After every mount that could reveal them. |
| 12 | Read-only root | `dp_remount_root_readonly` | Last, or the steps above could not write. |
| 13 | Terminal | `dp_attach_terminal` | Needs `/dev/pts` mounted. |
| 14 | Runtime hooks pause | `pause_for_runtime_hooks` | Only if hooks exist. Before the root changes, so the parent can still see the bundle. |
| 15 | Enter the root | `dp_enter_root` | `pivot_root`, `--no-pivot`, or plain `chroot`. |
| 16 | Scheduler, I/O priority, umask, rlimits | `apply_process_settings` | While still privileged. |
| 17 | Capabilities (prepare), user, capabilities (set) | `apply_process_settings` | Privileges are dropped last. |
| 18 | Report ready, block at the start gate | `wait_for_start` | CREATE ends here. |
| 19 | After START: `startContainer` hooks, `no_new_privs`, seccomp | `run_hook_list`, `dp_set_no_new_privileges`, `dp_apply_seccomp` | Seccomp last, so it does not block the setup calls above. |
| 20 | `exec` | `dp_execute` | Replaces the child with the user's program. |

If any step fails, `dp_abort_child` writes the error to the pipe and the child
exits. The parent reads it and CREATE fails with that error. See
[errors-and-logging.md](errors-and-logging.md) for how the operation and
`errno` travel with it.

## Namespaces

`settings.namespaces` is the set to **create**. `settings.joins` is the set to
**join** (OCI `path`). A kind is never in both.

| Kind | Created by | Joined |
|---|---|---|
| user | `clone(CLONE_NEWUSER)` | `setns`, then become root |
| PID | `clone(CLONE_NEWPID)` | `setns` in the parent before the fork (`dp_fork_joined`), then restored |
| mount | `unshare` | rejected |
| UTS, IPC, network, cgroup | `unshare` | `setns` |
| time | `unshare` | rejected |

Rules enforced before the child exists (`validate_request`,
`dp_validate_namespace_joins`):

- at most 8 joins; a kind is not joined twice; each path must be a namespace
  file of exactly that kind;
- no joins at all when a user namespace is created (the joined namespaces would
  belong to a different user namespace);
- a hostname needs a created UTS namespace, mounts need a created mount
  namespace, `net.*` sysctls need a created network namespace.

### Fork or clone

`spawn_process` uses `clone` when a PID or user namespace is created, because
those namespaces apply to the child at birth. Otherwise it uses `fork`
(`dp_fork_joined`, which also handles a joined PID namespace: `setns` changes
where the *next child* is born, so the parent enters the namespace, forks, then
returns to its own).

### User namespaces

1. The child is created with `CLONE_NEWUSER`. Every ID inside reads as 65534
   until the maps exist.
2. The child tells the parent it needs maps (`DP_PAUSE_USER_MAPS`) and waits.
3. The parent writes `uid_map` and `gid_map` (`dp_write_id_maps`). An
   unprivileged parent first writes `deny` to `setgroups`.
4. The parent releases the child, which becomes uid and gid 0 of its namespace.

The maps come from `linux.uidMappings` and `linux.gidMappings`: at most 8
lines each, no overlaps, container ID 0 mapped, and `process.user` mapped.
`mknod` is refused in a user namespace, so standard and configured device nodes
fall back to a bind mount of the host's node (`bind_host_device`); the
permission bits and owner of the host node are left as they are.

`--rootless` requires a user namespace (created or joined) and lets CREATE skip
a cgroup it cannot make when no limit needs one.

Known limit: `unshare(CLONE_NEWTIME)` moves only the calling process's future
children, not the caller, so a created time namespace does not contain the
container process itself. Treat time namespaces as unsupported in practice;
no test covers one.

## Root filesystem entry

Without a mount namespace, the child can only `chroot` into the rootfs, which
leaves the host's mounts visible. With one, the child makes the rootfs its own
mount and enters it with `pivot_root`.

```
dp_open_root(path)            parent, before the fork: a directory descriptor
dp_reopen_root(fd, path)      child, in the new mount namespace: same inode check
dp_isolate_root(fd, path)     make / private, bind-mount the rootfs on itself
dp_apply_mounts(...)          each mount, in order
dp_enter_root(fd, cwd, how)   pivot_root(".", "."), detach the old root, chdir
```

- `DP_ROOT_PIVOT`: `pivot_root(".", ".")`, then the old root is made a slave
  and lazily unmounted, so none of the host tree stays reachable.
- `DP_ROOT_MOVE` (`--no-pivot`): move the root mount over `/` and `chroot`.
- `DP_ROOT_CHROOT`: no mount namespace; `fchdir`, `chroot`, `chdir("/")`.

`pivot_root` cannot pivot into the current root, so a mount-namespace test or
run needs a real directory, never `"/"`.

## Mounts

Each destination is resolved with `openat2(RESOLVE_IN_ROOT |
RESOLVE_NO_MAGICLINKS)`. An absolute symlink in the image (for example
`/var/run -> /run`) works but is resolved against the rootfs, so it can never
point outside it. The mount is then made on `/proc/self/fd/N` of the opened
destination, never on a path string, which closes the window between checking
and mounting. Later remount and propagation steps reopen the destination so
they act on the new mount.

Mount options are parsed into flags, propagation and data. A bind remount
replaces every flag, so `dp_merge_bind_flags` carries over the restrictions the
source already had (`nosuid`, `nodev`, `noexec`, read-only, access-time mode).

Masked paths: a file is covered with a bind mount of `/dev/null`; a directory
is covered with an empty, read-only, size-0 `tmpfs` (`nosuid nodev noexec`). A
masked or read-only path that does not exist is skipped. Read-only paths: a
private bind mount, then `mount_setattr` sets it read-only (recursively for a
directory).

## Devices

`/dev` is normally a configured `tmpfs` mount. After it, yaoci creates
`null zero full random urandom tty` (character devices, mode 0666, owner 0:0)
and the links `ptmx -> pts/ptmx`, `fd`, `stdin`, `stdout`, `stderr`. Devices
from `linux.devices` are created with their configured mode and owner. If a
node already exists with the same type and numbers it is accepted; any other
existing node is an error. When `mknod` is refused (a user namespace), the host
node at the same path is bind-mounted instead. A failure removes the nodes this
call created.

The device **policy** (which devices the container may open) is separate: it is
a cgroup v2 device program built from `linux.resources.devices` in order, with
the later rule winning. See [configuration.md](configuration.md).

## Terminal

When `process.terminal` is true:

1. the parent opens a pseudo-terminal pair before the fork (`dp_open_terminal`);
2. the child makes the slave its controlling terminal and its standard I/O
   (`dp_attach_terminal`: `setsid`, `TIOCSCTTY`, `dup2` onto 0, 1, 2);
3. after CREATE succeeds, the parent sends the **master** to the caller's
   `--console-socket` and closes its own copy (`deliver_terminal`).

If `terminal` is true and no `--console-socket` was given, CREATE fails with
`ERROR_INVALID_ARGUMENT` and closes the master.

## Socket descriptor transfer

Two descriptors can be handed to the caller, always over a Unix socket the
**caller** created:

| Option | Descriptor | Name sent |
|---|---|---|
| `--console-socket PATH` | the PTY master | `console` |
| `--pidfd-socket PATH` | a pidfd of the container process | `init` |

`dp_socket_connect` connects, `dp_socket_send_fd` sends the descriptor with
`SCM_RIGHTS` (and its name as the payload), and `dp_socket_close` closes the
connection. The receiving side (`dp_socket_receive_fd`, `dp_socket_accept`,
`dp_socket_listen`) exists for tests and for a future manager. A failed
delivery cancels CREATE.

## Descriptor lifetimes

`open_creation_files` opens everything before the fork.

| Descriptor | Opened by | Parent keeps | Child keeps | Closed |
|---|---|---|---|---|
| rootfs directory | `dp_open_root` | no, closed right after the fork | yes, reopened after `unshare` | by `dp_enter_root` |
| `errors` pipe, read end | `dp_make_pipe` | until the child reports "ready" | yes (START reopens it through `/proc/<pid>/fd/N`) | at `exec` (close-on-exec) |
| `errors` pipe, write end | `dp_make_pipe` | no | yes | at `exec` (close-on-exec) |
| `start_gate` read end | pipe | no | yes | by the child after the gate opens |
| `start_gate` write end | pipe | until the child is stopped | no (closed before "ready") | by the parent after `SIGSTOP` |
| `hook_gate` | pipe, only with a user namespace or hooks | write end, until the pauses end | read end | after each pause |
| terminal master | `dp_open_terminal` | until delivered | no | by the parent after delivery |
| terminal slave | `dp_open_terminal` | no, closed after the fork | yes, becomes 0, 1, 2 | stays open |

```mermaid
flowchart LR
    subgraph Parent["yaoci create (parent)"]
        PE["errors: read end"]
        PG["start_gate: write end"]
        PH["hook_gate: write end"]
        PM["terminal master"]
    end
    subgraph Child["container process (child)"]
        CE["errors: write end, close-on-exec"]
        CG["start_gate: read end"]
        CH["hook_gate: read end"]
        CS["terminal slave as fd 0, 1, 2"]
    end
    CE -->|"ready, pause or error record"| PE
    PH -->|"host PID: continue"| CH
    PG -.->|"closing the last write end opens the gate"| CG
    PM <-->|"terminal input and output"| CS
```

### The start gate

The child closes its own copy of the gate's write end, reports "ready", then
blocks in `read` on the gate. `read` returns end-of-file only when **every**
write end is closed. The parent holds the last one. It closes it right after it
has stopped the child. The child is therefore frozen by `SIGSTOP` with its
`read` about to finish; when START sends `SIGCONT`, the read returns and the
child continues. A byte arriving on the gate is an error.

### Execution confirmation

The `errors` pipe has close-on-exec set. A successful `exec` closes it, so a
reader sees end-of-file: the program really started. A failed `exec` (or any
failure after the gate) writes an error record first. START opens the pipe's
read end through `/proc/<container pid>/fd/<number>`, using the number saved in
`state.json` as `executionChannel`. Right after, it checks through its pidfd
that the process had not exited. That proves the descriptor it opened belongs
to the validated process and not to a process that reused the PID.

## Hooks inside CREATE

When prestart, createRuntime, createContainer or startContainer hooks exist
(`hooks_need_handoff`), the child pauses just before it changes root
(`DP_PAUSE_HOOKS`). The parent runs `prestart` then `createRuntime`, then
releases the child, which runs `createContainer` inside its own namespaces.
`startContainer` runs in the child after START. `poststart` runs in START and
`poststop` in DELETE, both from a fresh load of the bundle's `config.json`.

A hook receives the OCI state document on standard input and an empty
environment unless one is configured. Its output is discarded. The default
timeout is 30 seconds; on timeout only the hook process is killed.

## Failure and rollback

`create_process` undoes, in reverse, whatever it made:

| Failed at | Undone |
|---|---|
| `validate_request` | nothing was made |
| `prepare_cgroup` | nothing |
| `open_creation_files` | the prepared cgroup |
| `spawn_process` | the cgroup and the descriptors |
| the child's setup | the child is killed and collected; cgroup and terminal removed |
| `join_cgroup` | the child is terminated and the cgroup removed |

`cmd_create` adds the rest: PID file discard, terminate, cgroup removal and
state removal if the state was already written.
