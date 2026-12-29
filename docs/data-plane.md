# The data plane

The data plane is every `src/dp_*.c` file. It is the only code allowed to
touch the operating system. Its contract is [include/yaoci/dp.h](../include/yaoci/dp.h);
the function list is in [interfaces.md](interfaces.md).

## The rule

Raw OS and libc calls (`open`, `mount`, `clone`, `setns`, `kill`, `flock`,
`prctl`, `fopen`, `printf`, and about a hundred more) appear **only** in
`src/dp_*.c`. `scripts/check-dp-boundary.sh` searches every other `src/*.c`
file for the names in its list and fails `make check` on a hit. Calls inside
comments are ignored.

When you add a raw call to a `dp_*.c` file, add its name to the list in the
script, so nobody can use it outside the data plane later.

## Why a boundary

- **Readable commands.** `cmd_create` reads as the list of steps it is, not a
  tangle of `mount` flags.
- **One home for retry rules.** Whether an `EINTR` is retried is a property of
  the *kind* of call. Putting every call in one place makes the policy
  reviewable (below).
- **Testable.** Higher layers can be reasoned about without knowing the
  platform.

## Shape of a data-plane function

A data-plane function:

- takes plain values and borrowed pointers, never a type from libocispec;
- returns `enum error_code`, or a small result struct whose last field is
  `error` (for example `struct dp_fd_result {int descriptor; enum error_code error;}`);
- validates its arguments and returns `ERROR_INVALID_ARGUMENT` for bad ones;
- keeps resource-specific opening, checking and error mapping inside itself;
- does not allocate (see [architecture.md](architecture.md#ownership-and-borrowing)).

Before adding a function, look for an existing one. For example, use `dp_write`
(complete writes, `EINTR` handled) before writing your own loop. Add a new
helper only when none fits. Prefer a specific operation (`dp_cgroup_set_memory`)
to a generic one (`dp_write_file`): a generic interface lets platform detail
leak back into callers.

## Delivery policy

"Delivery policy" means: when an operation is interrupted or fails, what does
the data plane do? The answer depends on the category of the call.

`dp_run(action, context, policy)` is the shared tool for the first two
categories. It runs an action up to `policy.attempts` times, never past
`policy.timeout_ms`, and retries only when the action's `struct dp_attempt`
says `retry`. Each action decides, so only the failures that are safe to repeat
are repeated.

| Category | Examples | Policy |
|---|---|---|
| Reading metadata or opening something that exists | open the bundle, `config.json` and rootfs; open or inspect a directory; open the log file | `dp_run`, 3 attempts, 100 ms. Retried **only** on `EINTR`. |
| Creating a private pipe | `dp_make_pipe` | `dp_run`, 3 attempts, 100 ms, on `EINTR`. |
| Descriptor I/O | `dp_read`, `dp_write` | Loops until the whole buffer moves. Partial transfers resume. At most 3 `EINTR` in a row are retried. Any other error ends the call. A read that returns zero ends it early with the short size. |
| Signals | `dp_signal` (by PID), `dp_signal_handle` (by pidfd) | By PID: `dp_run`, 3 attempts, 100 ms, retry on `EINTR`; `ESRCH` is `ERROR_PROCESS_NOT_FOUND` at once. By handle: up to 3 attempts on `EINTR`; `ESRCH` is `ERROR_PROCESS_NOT_FOUND`. |
| Waiting | `poll` on a pidfd, `cgroup.events`, the exec channel | `EINTR` retried a few times. Every wait has a timeout; a timeout is `ERROR_PROCESS_TIMEOUT`, never an endless block. |
| Locks | the state directory `flock` | `LOCK_NB`, 10 ms pause, up to 501 attempts and 5000 ms. Busy (`EWOULDBLOCK`) and `EINTR` are retried. Result `ERROR_STATE_LOCK`. |
| Polling for a condition | a process appearing in a cgroup (500 ms), a cgroup becoming empty (5000 ms) | Fixed pauses (10 ms or a poll slice) until the deadline. |
| Durable writes | `state.json` replacement, PID file | Not retried as a whole. See below. |
| Socket I/O | `dp_socket_*` | **Not retried.** One `accept4`, `send`, `recv`, `sendmsg` or `recvmsg` per call. An interruption is reported as an error. (Bounded retry here is an open item in the plan.) |
| Closing | `dp_close` and `close` calls in cleanup | **Never retried.** On Linux the descriptor is gone even when `close` fails with `EINTR`, and a retry could close a descriptor someone else just opened. A failure is reported as `ERROR_PROCESS_CLEANUP` (or the caller's code) and the first error is kept. |
| Changing the system | everything in the next list | **Never retried.** |

### Operations that must not be retried

These change kernel state, and the first attempt may already have taken
effect. Repeating one could undo, double or hide the first result. Each is
tried **once** and a failure is reported with its `errno`:

- creating processes and namespaces: `fork`, `clone`, `unshare`, `setns`;
- replacing the process: `execvp`;
- filesystem structure: `mount`, `umount2`, `pivot_root`, `chroot`, `mknod`,
  `mkdir`, `rename`, `link`, `unlink`, `symlink`, and `mount_setattr`;
- identity and privilege: `setuid`, `setgid`, `setgroups`, `setresuid`,
  `setresgid`, `prctl`, `capset`, seccomp load, `setrlimit`, `sched_setattr`,
  `ioprio_set`, `umask`;
- writes to control files: cgroup files, sysctls, `oom_score_adj`, `uid_map`,
  `gid_map`, `setgroups`.

Signals are the one near-exception: `dp_signal` repeats a `kill` only when the
call was interrupted (`EINTR`) before it could act. A signal that was
delivered is never sent again.

A safe retry changes nothing the first time failed to change. If you are not
sure an operation is like that, do not retry it.

### Durable writes

`dp_store_replace` writes `state.json` so that a crash leaves either the old
file or the new one, never half of one:

1. create a unique temporary file in the same directory (`O_EXCL`,
   `O_NOFOLLOW`, mode 0600);
2. write all bytes and `fsync` the file;
3. `close`, then `renameat` over `state.json`;
4. `fsync` the directory.

A failure removes the temporary file and reports `ERROR_STATE_WRITE`. The PID
file uses the same discipline but publishes with `linkat`, which refuses to
replace an existing file (`ERROR_PID_FILE_EXISTS`), then removes the temporary
name and syncs the directory. See [state.md](state.md).

## Error mapping in the data plane

A data-plane function returns the error code that names *what it was doing*
(`ERROR_MOUNT_APPLY`, `ERROR_SYSCTL_APPLY`), not the raw `errno`. The `errno`
travels separately, as a **failure note**:

```c
fd = open(path, O_WRONLY);
if (fd == -1)
  return dp_record_failure(ERROR_PROCESS_OOM_SCORE, "open", path);
```

`dp_record_failure` saves the current `errno`, an operation name and a subject
(usually a path), and returns the code. The child's report and the START
command read it back with `dp_take_failure`. Rules:

- Record **immediately** after the failed call, before any `close` or cleanup
  can replace `errno`. Save `errno` in a local variable if cleanup must run
  first.
- A call that fails without setting `errno` (a short write, or a library such
  as libseccomp that returns `-errno`) must set `errno` itself first, so the
  note does not blame an old error.
- There is one note per process, and a note is returned only to a caller that
  asks for the **same** code. A stale note can never attach to another error.

[errors-and-logging.md](errors-and-logging.md) shows how the note reaches the
screen.

## Adding a data-plane operation

1. Add the declaration to `include/yaoci/dp.h` with a comment that states what
   it does, what it borrows, and what it returns.
2. Implement it in the `dp_*.c` file that owns that kind of operation, or add a
   new `dp_<area>.c` (the Makefile finds every `src/**/*.c` by itself).
3. Add any new raw call names to `scripts/check-dp-boundary.sh`.
4. Add an `enum error_code` for the failure, with a message in `src/errors.c`.
5. Record `errno`, the operation and the subject at the failing call.
6. Decide the delivery category above, and say it in the function's comment if
   it is not the plain "once".
7. Write a test, and prove it can fail (see [testing.md](testing.md)).
8. Add the function to [interfaces.md](interfaces.md); `make check-docs`
   fails until you do.
