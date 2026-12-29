# Errors, exit statuses and logging

## Exit statuses

| Status | Meaning |
|---|---|
| 0 | The command succeeded. |
| 2 | Usage error: unknown command, unknown option, missing argument. Printed by `main` before any command runs. |
| 125 | Runtime failure: the command ran and could not finish. This is the status `runc` uses, and the one Docker's shim expects. |

There are no other statuses. The reason is in the message, not the number.

## Error codes

Every failing function returns an `enum error_code` (`include/yaoci/errors.h`),
or a result struct holding one. `ERROR_NONE` is zero, so `if (error)` means
"failed". Every code has a fixed, human-readable message in `src/errors.c`
(`error_message`). Codes are stable names for *what was being done*; they do
not carry an `errno`.

| Prefix | Area |
|---|---|
| `ERROR_INVALID_ARGUMENT` | A caller passed a value the function does not accept. A programming error, not an input error. |
| `ERROR_BUNDLE_*`, `ERROR_CONFIG_*`, `ERROR_UNSUPPORTED_OCI_*`, `ERROR_ROOT_*`, `ERROR_NON_LINUX_CONFIG` | Finding and parsing the bundle and `config.json`. |
| `ERROR_ROOTFS_*`, `ERROR_MOUNT_*`, `ERROR_DEVICE_*` | The root filesystem, mounts and devices. |
| `ERROR_PROCESS_*` | Building and running the process: user, limits, scheduler, capabilities, descriptors, start, signal, identity. The `_CONFIG` variants mean a setting is invalid; the others mean applying it failed. |
| `ERROR_SECCOMP_*` | The syscall filter. |
| `ERROR_NAMESPACE_*`, `ERROR_HOSTNAME_*`, `ERROR_SYSCTL_*` | Namespaces and namespaced sysctls. |
| `ERROR_CGROUP_*` | cgroups, filesystem and systemd. |
| `ERROR_SOCKET_*`, `ERROR_TERMINAL_*` | Descriptor-passing sockets and PTYs. |
| `ERROR_PID_FILE_*` | The `--pid-file`. |
| `ERROR_STATE_*`, `ERROR_CONTAINER_*` | The state store and lifecycle rules. |
| `ERROR_HOOK_*` | Lifecycle hooks (`CONFIG`, `FAILED`, `TIMEOUT`). |
| `ERROR_LOG_*`, `ERROR_DEBUG_CAPTURE`, `ERROR_OUTPUT`, `ERROR_MEMORY` | The runtime's own output. |
| `ERROR_KERNEL_UNSUPPORTED` | The kernel is older than 5.12. See [supported-platform.md](supported-platform.md). |
| `ERROR_CLEANUP_UNPROVABLE` | A forced DELETE cannot prove it would kill every process. |

Conventions:

- A function that detects bad **configuration** returns a `*_CONFIG` code; one
  that fails while **applying** returns the plain code.
- Return the code for the step that failed, not a generic one. A mount failure
  is `ERROR_MOUNT_APPLY`, not `ERROR_PROCESS_CREATE`.
- Keep the **first** failure. Cleanup runs after it and may fail too; report
  cleanup failures as extra lines and still return the first error.

## Error detail: why it failed

A code names the step. `struct error_detail` adds the reason:

```c
struct error_detail {
  int  system_errno;               // e.g. EACCES
  char operation[32];              // e.g. "open", "setrlimit", "execvp"
  char subject[256];               // e.g. a path or a limit name
};
```

With it, the message goes from

```
yaoci: create: cannot apply process OOM score adjustment
```

to

```
yaoci: create: cannot apply process OOM score adjustment: open /proc/self/oom_score_adj: Permission denied
```

How a detail travels:

```
failing call (in dp_*.c)
  dp_record_failure(code, "open", path)      saves errno, operation, subject
  returns code
step returns the code up to run_process_child
  child_error(code)  ->  dp_take_failure(code)    gets the note, clears it
  dp_abort_child()   writes struct dp_child_report on the error pipe
parent: dp_wait_child_ready() reads it
  process_result.detail
cmd_create: fail_command_detail("create", error, detail)
  print_command_error_detail()               builds the message
  log_runtime_error()                        text or JSON record
```

START has a second route. A program that fails to `exec` reports through the
exec-confirmation pipe; `wait_for_execution` re-records the child's detail in
the START process, and `cancel_start` takes it with `dp_take_failure`.

The mount code (`dp_apply_mounts`, `dp_apply_path_rules`, `dp_enter_root`)
returns a `struct dp_mount_result` that carries its own `system_errno`,
`operation` and `destination`; `process_child.c` converts it with
`mount_report`.

Rules for recording a detail (also in [data-plane.md](data-plane.md#error-mapping-in-the-data-plane)):

- Record right after the failed call. A later `close` can replace `errno`.
- If the call does not set `errno`, set it yourself first.
- One note per process; a note is handed only to a caller asking for the same
  code.

Not every step records a detail yet. The failure plan lists what is still
bare: devices, the terminal pair creation, root reopening, the joined PID
fork, and hooks. A step without a note prints just its message.

## Where messages go

Everything yaoci says about a failure is a **diagnostic** and goes to the
runtime log. Only `state` and `version` and `--help` write to standard output.

| Option | Effect |
|---|---|
| (none) | Diagnostics go to standard error. |
| `--log PATH` | Diagnostics are appended to `PATH` (created mode 0644, never through a symlink). A path that cannot be opened is an error at startup (`ERROR_LOG_CONFIGURE`). |
| `--log-format text` | `yaoci: <command>: <message>` followed by a newline. |
| `--log-format json` | `{"level":"error","msg":"yaoci: <command>: <message>"}` followed by a newline, with JSON escaping. This is the format `runc` writes and containerd parses. |

Why JSON matters: containerd reads the runtime log to explain a failed
`create`. If yaoci wrote plain text into a JSON log, containerd would fail to
parse it and hide the real error. See
[DOCKER_INTEGRATION_FIXES.md](../DOCKER_INTEGRATION_FIXES.md).

Each record is built in a 1024-byte stack buffer and written once. A message
that does not fit is not delivered (`ERROR_OUTPUT`); the exit status is still
125.

Only errors are logged. There are no info or debug levels, and `--debug` is
refused.

## Debug capture

`--yaoci-debug-log PATH` appends two things to `PATH`:

1. the full `argv` of the invocation (`argv[0]: ...`);
2. on CREATE, the parsed OCI configuration as JSON.

This is how a Docker run is inspected: Docker never shows the arguments it
gives the runtime. The test target `make docker-test` registers the runtime
with this option and prints the log. A failure to write the capture is
reported but does not fail CREATE (`print_command_error("debug capture", ...)`).

## Output conventions

- Messages start with `yaoci: `, then the command name and `: `.
- Messages are lowercase, have no trailing period, and say what failed in the
  user's terms. Function and enum names never appear; the only technical names
  are the system call and path in a failure detail.
- Anything that comes from the data plane or from a child is never printed raw
  to the caller's streams; it travels as an error code and a bounded detail.
  That keeps diagnostics from corrupting the JSON on standard output.

## Adding an error code

1. Add `ERROR_<AREA>_<WHAT>` to `enum error_code` in
   `include/yaoci/errors.h`, grouped with its area. Add it at the end of its
   group; the numeric values are not part of any interface.
2. Add its message to `error_message` in `src/errors.c`.
3. Return it from the failing function, with a failure note if a syscall
   failed.
4. Add a test that triggers it ([testing.md](testing.md)).
5. Mention it here if it opens a new area.
