# State and lifecycle

yaoci keeps no daemon, so everything it needs to know between commands is in
one small file per container. This document covers that file, how it is
locked and replaced, how it is kept true, which lifecycle transitions exist
today and what happens after a crash.

Code: `state.c` (sessions and transitions), `state_store.c` (paths and
validation), `state_json.c` (the file format), `dp_store.c` (locking and
durable writes). Process identity is in `process_control.c` and
`dp_process.c`.

## Where state lives

```
<root>/                     default /run/yaoci, set with --root
  <container-id>/           one directory per container, mode 0700
    state.json              the record
```

`/run` is a `tmpfs`, so state does not survive a reboot. That matches reality:
the containers do not survive one either.

The container ID becomes a directory name, so it is restricted to
`[A-Za-z0-9._-]`, not `.` or `..`, at most 255 bytes (`ERROR_STATE_ID`).

The root directory is created on demand, one component at a time, with
`mkdirat` and `O_NOFOLLOW`. The **existing** ancestor part of the path may go
through symlinks (Docker's root is under `/var/run`, a symlink to `/run`); the
components yaoci creates are never symlinks.

## The record

```json
{
  "id": "web1",
  "status": "created",
  "pid": 41234,
  "pidStartTime": 9182736,
  "executionChannel": 7,
  "bundle": "/home/me/bundle",
  "cgroupPath": "yaoci/web1",
  "cgroupManager": "filesystem",
  "cgroupOwned": true
}
```

| Field | Meaning |
|---|---|
| `id` | Must equal the directory name. |
| `status` | `created`, `running` or `stopped`. |
| `pid`, `pidStartTime` | The container process's identity: PID plus the kernel start time (field 22 of `/proc/<pid>/stat`). Never use the PID alone. |
| `executionChannel` | The descriptor **number inside the container process** of the exec-confirmation pipe. START opens it as `/proc/<pid>/fd/<number>`. |
| `bundle` | Absolute, canonical bundle path, so `start` and `delete` can reload `config.json` for hooks. |
| `cgroupPath` | Present only when yaoci made a cgroup. |
| `cgroupManager` | `filesystem` or `systemd`. |
| `cgroupOwned` | `true` when yaoci created the cgroup and must remove it. |
| `cgroupUnit` | The systemd scope name, when the manager is `systemd`. |

`decode_state` rejects a record whose fields are missing, mistyped, too long,
or whose `id` differs from the directory (`ERROR_STATE_INVALID`).

The public `yaoci state` output is a different, smaller document built by
`print_state`: `ociVersion`, `id`, `status`, `pid`, `bundle`.

## Locking

`dp_store_open` opens the container directory and takes `flock(LOCK_EX)` on
that directory's descriptor, retrying without blocking for up to 5 seconds
(see [data-plane.md](data-plane.md#delivery-policy)). The lock is held until
`close_state` closes the descriptors.

- The lock is **per container**. Commands on different containers do not wait
  for each other.
- A command holds the lock for its whole run. That includes START's wait for
  `exec` and DELETE's wait for the cgroup to empty.
- The descriptors are close-on-exec, so no container process inherits the lock.
- `flock` locks belong to the open file description, so the lock is released
  when the process dies. A crashed command never leaves a stuck lock.

CREATE is the exception: it takes no lock while building the container, and
creates the directory (`mkdirat`, fails with `EEXIST` as `ERROR_STATE_EXISTS`)
only when it publishes the state. This is how a duplicate ID is detected.

## Replacing the file safely

`write_state_store` encodes the record and calls `dp_store_replace`:
temporary file in the same directory, `fsync`, `renameat` over `state.json`,
`fsync` of the directory. A reader or a crash sees the old complete file or the
new complete file. See [data-plane.md](data-plane.md#durable-writes).

Deleting (`dp_store_remove`) removes `state.json`, syncs, removes the
directory and syncs the root. A missing file is reported as
`ERROR_STATE_NOT_FOUND` after the directory is still cleaned.

## Reconciliation

Every command that opens a state (`open_state`) reconciles it before using it:

1. If the record says `stopped`, nothing to check.
2. Otherwise `check_process` opens a pidfd, verifies the start time while
   holding it, and reports `alive` or `gone`. A zombie child is collected and
   counts as gone.
3. If gone, the status becomes `stopped` and the file is rewritten.

So `state` always reports what the kernel says, even when nobody called
`kill` or `delete`. Reconciliation runs only when some command runs; there is
no background process.

## Lifecycle transitions

```mermaid
stateDiagram-v2
    [*] --> created: create
    created --> running: start
    created --> stopped: process gone (reconcile), or start failed
    running --> stopped: process gone (reconcile)
    created --> [*]: delete
    stopped --> [*]: delete
    running --> [*]: delete --force
```

What each command does in each state, as the code behaves **today**:

| Command | created | running | stopped |
|---|---|---|---|
| `start` | runs the program | `ERROR_CONTAINER_NOT_CREATED` | `ERROR_CONTAINER_NOT_CREATED` |
| `kill` | signals the (stopped) process | signals | `ERROR_PROCESS_NOT_FOUND` |
| `delete` | removes it | `ERROR_CONTAINER_RUNNING`, or removes it with `--force` | removes it |
| `state` | reports | reports | reports |

Notes and gaps (the plan item "define and enforce every lifecycle transition"
is still open):

- The rules are spread across the commands. `mark_state_running` is the only
  transition guard in the state module; there is no table that every command
  consults.
- `kill` on a `created` container is allowed. The process is stopped by
  `SIGSTOP`, so only `SIGKILL` takes effect; other signals stay pending until
  START resumes it.
- A failed START moves the container to `stopped` (it terminates the process
  first).
- `stopped` is final. There is no restart.

## Crash recovery

What a crash leaves behind, by where it happened. "Not tested" means this is
read from the code, not shown by a test.

| Crash during | State left | Result |
|---|---|---|
| CREATE, before the state is saved | a stopped process and maybe a cgroup, with **no state** | Nothing finds them. The shim's own cleanup, or an operator, must kill the process and remove the cgroup. yaoci has no sweep. |
| CREATE, between state save and PID-file commit | state exists | Consistent: the container is `created`. The caller may delete it. |
| Writing `state.json` | the old or the new file | A leftover `.state.<pid>.<n>.tmp` file may remain. DELETE would then fail to remove the directory (not tested). |
| START, after `SIGCONT` and before `mark_state_running` | state says `created`, the process is running or has exec'd | A second `start` would try to reopen the exec channel, which is gone after `exec`, so it would most likely fail (not tested). Delete with `--force` clears it. |
| DELETE | state still exists | Safe to run `delete` again: every step tolerates "already gone" (missing cgroup, exited process). The state is removed last. |
| Host reboot | none: `/run` is empty | Consistent. |

If the process was killed by the OS (OOM kill, someone's `kill -9`) the state
file stays and the next command reconciles it to `stopped`.
