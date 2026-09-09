# Docker integration fixes

This document summarizes the fixes discovered while exercising yaoci through
Docker's real OCI runtime lifecycle.

## Runtime error logging

Docker invokes the runtime with `--log-format json`. Yaoci previously redirected
plain standard-error text into `log.json`, so containerd failed to parse the log
and hid the real CREATE error.

Yaoci now:

- supports text and runc-compatible JSON diagnostics;
- safely escapes JSON strings without heap allocation;
- routes command errors through the logging interface; and
- no longer uses the unnecessary standard-error redirection operation.

## PID-namespace CREATE handoff

The container child previously sent `SIGSTOP` to itself after setup. When a PID
namespace is requested, that child becomes PID 1 inside the namespace, where
self-stopping is not a reliable CREATE barrier.

Creation now uses this handoff:

```text
child completes setup
  -> reports ready
  -> blocks on the start-gate pipe

CREATE parent receives ready
  -> sends SIGSTOP from the outer PID namespace
  -> confirms that the child stopped
  -> closes the start gate

START sends SIGCONT
  -> child observes EOF on the gate
  -> child executes the configured program
```

This prevents the child from reaching `exec()` before CREATE has established
the required stopped state.

## Docker state-root creation

Docker supplies a nested runtime state root such as:

```text
/var/run/docker/runtime-runc/moby
```

The original state store attempted one `mkdir()` call for the complete path. It
failed when an intermediate directory was missing. A first component-walking
implementation also rejected `/var/run`, which is normally a symlink to `/run`.

The state store now:

- opens the longest existing path prefix, including standard existing symlinks;
- anchors further work to the opened directory descriptor;
- creates missing components with `mkdirat()`;
- opens new components with `openat()` and `O_NOFOLLOW`; and
- uses no heap allocation.

## Exact PID-file format

Yaoci previously wrote a newline-terminated PID:

```text
3263932\n
```

Containerd parses the complete file using `strconv.Atoi`, which requires decimal
digits without the trailing newline. Yaoci now writes:

```text
3263932
```

The PID-file test verifies the exact byte count and contents instead of using a
parser that silently accepts whitespace.

## Docker integration test behavior

The original integration test assumed Docker would invoke every implemented OCI
command. Docker's normal lifecycle invokes:

```text
create -> start -> kill -> delete
```

It does not normally invoke `state`. The test now calls `yaoci state` explicitly
while the container is running and validates that the response contains:

- the expected container ID;
- the `running` status; and
- a positive process ID.

The test still verifies that Docker observes a running container, that the
image-only root filesystem and output marker are correct, and that stop and
delete complete successfully.

## Verification

The local compiler, boundary, unit, process, state, socket, and available
namespace checks pass with:

```sh
make check
make build
```

The changes introduce no `malloc`, `calloc`, linked lists, or `goto` statements.
