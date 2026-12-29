# Contributing to yaoci

Thank you for looking at the code. This page tells you how to build it, what
the code must look like, what a change needs before it is merged, and how to
keep the documentation true. For how the code works, start with
[docs/README.md](docs/README.md).

yaoci is a container runtime that runs as root and changes mounts, namespaces
and credentials. Mistakes here are security bugs. The rules below are strict on
purpose.

## Prerequisites

- Linux 5.12 or later, cgroup v2, on x86_64 (see
  [docs/supported-platform.md](docs/supported-platform.md)).
- A C11 compiler (`gcc` or `clang`), `make` and `pkg-config`.
- Development packages for `libseccomp` and `libsystemd`, and
  [libocispec](https://github.com/containers/libocispec) built and installed
  so that `pkg-config --libs ocispec` works (see the [README](README.md)).
- `clang` if you want to run the sanitizers. `clang-format` is optional.
- For the privileged and Docker tests: `sudo`, `unshare`, and Docker. You do
  not need these to submit a change; say which tests you could not run.

## Set up

```sh
git clone git@github.com:lumbrjx/yaoci.git
cd yaoci
make build        # ./build/yaoci
make check        # must pass before you submit
```

`make help` lists every target. The test commands are explained in
[docs/testing.md](docs/testing.md).

## Code conventions

### Language and layout

- C11. Warnings are errors (`-Wall -Wextra -Wpedantic -Werror`).
- **No heap allocation and no `goto` in `src/`.** Use bounded buffers on the
  stack, early returns, and iterative walks with an explicit depth limit. The
  parsing libraries allocate inside themselves; yaoci code never calls
  `malloc`.
- Source files use 2-space indentation and about 80 columns; the tests use
  4 spaces. Match the file you are editing. Do not reformat code you are not
  changing: formatting changes make a review harder.
- One header guard per header, `YAOCI_<NAME>_H`.

### Naming

- Functions and variables: `snake_case`. Types: `struct snake_case`.
  Constants and enum members: `UPPER_SNAKE_CASE`.
- Data-plane functions and files start with `dp_`. Commands are `cmd_<name>`.
  Process code is `process_*`. Error codes are `ERROR_<AREA>_<WHAT>`.
- Name the function after the *result*, in the domain of its layer:
  `prepare_cgroup`, not `do_cgroup_stuff`.

### Errors

- A function that can fail returns `enum error_code`, or a struct with an
  `error` field.
- Every new code needs a message in `src/errors.c`. See
  [docs/errors-and-logging.md](docs/errors-and-logging.md#adding-an-error-code).
- Return the code of the step that failed. Keep the first failure; report
  cleanup failures separately.
- Fail closed. A setting that yaoci cannot enforce is rejected in
  `validate_config`, never ignored.
- Capture `errno` immediately after the failing call, and record it with
  `dp_record_failure` where the failure reaches the user.

### The data-plane boundary

Raw OS and libc calls live only in `src/dp_*.c`, behind a typed function in
`include/yaoci/dp.h`. Commands and process code never call `open`, `mount`,
`kill` and the like. `make check-boundaries` enforces it with a list of call
names in `scripts/check-dp-boundary.sh`.

To add a data-plane operation:

1. Look for an existing `dp_*` function that already does it. Reuse it.
   Examples: `dp_write` for a complete write, `dp_close` for closing.
2. Declare it in `include/yaoci/dp.h` with a comment: what it does, what it
   borrows, what it returns, what the caller must close.
3. Implement it in the `dp_*.c` file that owns that kind of operation.
4. Add every new raw call name to `scripts/check-dp-boundary.sh`.
5. Add the error code and its message; record `errno` at the failing call.
6. Decide how it behaves when interrupted (retried or not); the categories are
   in [docs/data-plane.md](docs/data-plane.md#delivery-policy). Never retry an
   operation that changes the system.
7. Add the function to [docs/interfaces.md](docs/interfaces.md).
8. Test it.

Keep resource-specific opening, checking and error mapping *inside* the
operation. Prefer `dp_cgroup_set_memory` to a generic "write a file"
function: generic functions let platform detail leak into commands.

### Safety rules that are easy to break

- A process is identified by PID **and** start time, through a pidfd. Never
  `kill(pid)` a stored PID.
- Resolve anything inside a rootfs with `openat2(RESOLVE_IN_ROOT)` and mount
  on the opened descriptor's `/proc/self/fd/N`, not on a path string.
- Do privileged setup before dropping privileges. In the child, seccomp and
  `no_new_privs` come last. Keep that order when you add a step.
- A bind remount must keep the source mount's flags (`dp_merge_bind_flags`).
- Cleanup must be provable. DELETE keeps the state when it cannot show that
  the container is gone.

More agreed decisions and their reasons are in
[docs/decisions.md](docs/decisions.md). Read it before changing behavior it
describes.

## Tests

Every behavior change comes with a test, and you must **show that the test can
fail**: break the code in the smallest way that should matter, run the test,
see it fail on the assertion you expect, restore the code and see it pass. A
test you have never seen fail has not shown anything. The steps are in
[docs/testing.md](docs/testing.md#prove-that-the-test-can-fail).

Run, before you submit:

| Command | When |
|---|---|
| `make check` | Always. Includes lint, the data-plane boundary check, the documentation check, the unit tests and the user-namespace run. |
| The clang sanitizer command in [docs/testing.md](docs/testing.md#sanitizers) | After any change to memory, buffers or descriptors. |
| `make real-root-test`, `make docker-test`, `make docker-userns-test` (or `make test` for all) | After a change to the data plane, process creation or cgroups, if you have the setup. If you cannot run them, say so in the pull request; the maintainer will. |

Tests must clean up everything they make (processes, mounts, cgroups,
directories) and must not use `"/"` as a rootfs when a mount namespace is
created. Keep privileged tests portable between a user namespace and real
root, or skip only the part that needs real root.

## Commit messages

One line, `type: message`:

- types: `feat` (new behavior), `fix` (a bug), `update` (a change to existing
  behavior) and `chore` (tooling, tests, documentation, housekeeping), the
  same ones the history uses;
- lowercase, starting with a verb, roughly 3 to 8 words, no trailing period;
- say what changed in domain terms (`feat: add user namespaces and rootless mode`),
  not how (`feat: add clone call`);
- no `Co-Authored-By` or tool-attribution trailers.

One logical change per commit.

## Review checks and pull requests

A change is ready for review when:

- `make check` passes, and the sanitizer run is clean if it applies;
- every new or changed behavior has a test you have seen fail;
- the documentation is updated (below), and `make check-docs` passes;
- a user-visible change has a line under **Unreleased** in
  [CHANGELOG.md](CHANGELOG.md);
- new raw calls are in `scripts/check-dp-boundary.sh`;
- the change is focused: no unrelated renames, reformatting or cleanup.

The pull request description says:

1. **What** changed and **why**.
2. **How it was tested**: which commands, in which environments (unprivileged,
   user namespace, real root, Docker).
3. **What was not verified**: skipped tests, environments you do not have,
   failure paths with no way to trigger them. Be specific. "Not run: Docker
   test" is useful; silence is not.
4. Any new limit, or any behavior that now differs from `runc`.

Reviewers check: the order of privileged steps, error paths and cleanup, that
no raw call escaped the data plane, borrowed versus owned data, whether a
failure leaves a half-made resource, and whether the tests would fail without
the change.

## Documentation

Documentation is part of the change. Update it in the same commit or pull
request:

| If you change | Update |
|---|---|
| A function declared in a header | [docs/interfaces.md](docs/interfaces.md). `make check-docs` fails until every declared function is listed. |
| A command's steps or order | [docs/command-flows.md](docs/command-flows.md) |
| The child's setup order, a namespace, mount, device or descriptor rule | [docs/process-creation.md](docs/process-creation.md) |
| The delivery (retry) rule of a call, or the boundary | [docs/data-plane.md](docs/data-plane.md) |
| The state file, locking, or lifecycle rules | [docs/state.md](docs/state.md) |
| A supported or rejected `config.json` field, or a command-line option | [docs/configuration.md](docs/configuration.md) |
| An error code, an exit status, or the log format | [docs/errors-and-logging.md](docs/errors-and-logging.md) |
| How a test or a target works | [docs/testing.md](docs/testing.md) |
| A requirement or a platform limit | [docs/supported-platform.md](docs/supported-platform.md) and the README |
| A layer, a module or an ownership rule | [docs/architecture.md](docs/architecture.md) |
| Anything a user would notice | [CHANGELOG.md](CHANGELOG.md) |

Also:

- Every function and struct in a header has a `/** ... */` comment that says
  what it does, what it borrows, and what it returns. Keep comments about *why*,
  not *what the next line does*.
- If code and a document disagree, the code is right and the document is a bug.
- Diagrams are Mermaid, in the document that explains them.
- `make check-docs` also checks that relative links and `#anchors` resolve.
  Links to other pages use relative paths.

## Working with an AI assistant

The repository has a `CLAUDE.md` for assistants. The same rules apply to code
an assistant writes: you are responsible for it. Do not submit code you have
not read, and do not claim a test passed that you did not run.

## Reporting a security problem

yaoci has not had a security audit and is not recommended for production use.
Please do not report a vulnerability in a public issue. Contact the maintainer
privately through their GitHub profile. A `SECURITY.md` with a dedicated
contact is planned.
