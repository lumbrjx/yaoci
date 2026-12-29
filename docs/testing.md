# Testing

yaoci runs code that changes the system: mounts, namespaces, cgroups,
credentials. Most of it only works with privilege. So the tests run in
several environments, each able to prove different things.

## The commands

| Command | Needs | What it runs |
|---|---|---|
| `make check` | nothing special | Lint (`-fsyntax-only -Werror`), the boundary check, the documentation check, the unit tests as a normal user, and the same tests inside a user namespace. **Run this after every change.** |
| `make unit-test` | nothing | The test binary as a normal user. |
| `make rootfs-test` | `unshare` and user namespaces | The same binary under `unshare --user --map-root-user`: you are root inside a user namespace. |
| `make real-root-test` | `sudo` | The same binary as real root. |
| `make docker-test` | `sudo`, Docker, network for the image | A real Docker container through yaoci: create, start, state, kill, delete, with cgroup limits checked. |
| `make docker-userns-test` | `sudo`, Docker | The same lifecycle under Docker's `userns-remap`. |
| `make test` | all of the above | Runs `check`, `real-root-test`, `docker-test` and `docker-userns-test` in turn, continues after a failure, and prints a summary. Colors when on a terminal; `NO_COLOR=1` turns them off. |
| `make asan` | gcc sanitizer runtimes | Address and UB sanitizer with gcc. |

Who runs what: the privileged and Docker commands edit the system (Docker's
`daemon.json`, cgroups, mounts) and need a password, so the **owner** runs
`make test`, `make real-root-test` and the Docker targets. An automated agent
runs `make check` only. If `make docker-test` is interrupted, run
`make docker-runtime-restore` to put Docker's configuration back.

### Sanitizers

gcc's sanitizer runtimes are often missing. Use clang:

```sh
make CC=clang BUILD_DIR=/tmp/san \
  CFLAGS='-std=c11 -Wall -Wextra -Wpedantic -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer' \
  LDFLAGS='-fsanitize=address,undefined' rootfs-test
```

Run it after any change that touches memory, buffers or descriptors.
`clang-format` is not required yet.

## The test binary

All tests are one program, `build/test_runtime`. `tests/test_main.c` calls each
suite in order. There is no per-test filter and no framework: tests use plain
`assert`, so a failure aborts with the failing line.

| Suite | File | Covers |
|---|---|---|
| basic | `tests/test_basic.c` | Parsing, config validation, state files, error output, the failure note, version |
| process | `tests/test_process.c` | Creating and controlling real processes: namespaces, mounts, devices, limits, capabilities, seccomp, hooks, user namespaces, joins |
| socket | `tests/test_socket.c` | Descriptor passing over Unix sockets |
| cgroup | `tests/test_cgroup.c` | cgroup creation, limits, the device policy, removal |
| commands | `tests/test_commands.c` | The five commands end to end against a fixture bundle |

Fixtures are in `tests/fixtures/` (sample `config.json` files and an empty
rootfs).

## Which environment proves what

A user namespace is not real root. Know what each can show:

| Needs real root (init user namespace) | Works in the user namespace |
|---|---|
| Joining a PID namespace and switching back | Creating most namespaces |
| Applying real-time and deadline scheduling | Mounts, devices (bind fallback), pivot_root |
| `ping_group_range` values outside one mapped GID | Hostname and sysctls in new namespaces |
| The 0 to 100000 ID mapping | The 0 to 0 mapping |
| cgroup enforcement tests | Config parsing, state, commands |
| Joining a cgroup namespace you do not own | |

Privileged tests begin with `if (geteuid() != 0) return;`, so they are skipped
as a normal user. A test that needs *real* root also checks
`running_in_initial_user_namespace()` and returns early inside a user
namespace.

Keep tests portable across both environments, or skip only the part that needs
real root. A skipped part is a gap: say so in your change description.

## Writing a test

1. Put it in the suite for the layer it tests, as `static void test_<what>(void)`,
   and call it from the suite function at the bottom of the file.
2. Build everything it needs in a temporary directory (`mkdtemp`); never use
   `"/"` as a rootfs when a mount namespace is created, because `pivot_root`
   cannot pivot into the current root.
3. Clean up on every path: remove mounts, kill and collect processes, remove
   cgroups and directories. A leaked process or directory fails the *next* run.
4. Assert the **specific** result: the exact error code and, for a failure with
   a detail, the operation, subject and `errno`.
5. A created container is left stopped after CREATE, so a test can read
   `/proc/<pid>/root`, `/proc/<pid>/ns/*` and `/proc/<pid>/status` before
   START. Use that instead of running a program and parsing its output.

### Prove that the test can fail

A passing test proves little until you have seen it fail. This is a
requirement for every new test (see [CONTRIBUTING.md](../CONTRIBUTING.md)):

1. Make the code under test wrong in the smallest way that should matter:
   skip the call, drop a flag, return success early, change a constant.
2. Run the test. It must fail, on the assertion you expected.
3. Restore the code. Keep a copy first (`cp file /tmp/file.bak`); do not use
   `git checkout` on a file that holds uncommitted work.
4. Run the test again. It must pass.

If it does not fail in step 2, the test is not testing that code: fix the
test.

## Failure injection

There is no fault-injection framework yet. The plan item for one is open. What
exists is **natural** failure injection: arranging the real world so a call
fails for real, which is how most failure paths are covered now.

| Failure | How the test causes it |
|---|---|
| `exec` of a missing program | an `args[0]` that does not exist; START must report `execvp`, the path and `ENOENT` |
| A refused resource-limit raise | ask for a hard `RLIMIT_NOFILE` above the current one, as a user without the privilege; CREATE must report `setrlimit`, the name and `EPERM` |
| A malformed bundle | fixtures under `tests/fixtures/` (for example `missing-process`) |

Failure paths that have no natural trigger are **not covered**: a failing
`close` or `fsync`, an `EINTR` at an exact point, a state lock held by another
process, or a refused `oom_score_adj` write. The
planned approach is a link-time test hook in the data plane that makes the
n-th call to a named wrapper fail with a chosen `errno`. Until that exists,
treat such branches as unverified and say so in a change description.

## The Docker tests

`make docker-test`:

1. saves `/etc/docker/daemon.json` and registers `build/yaoci` as the runtime
   `yaoci`, with `--yaoci-debug-log` so every invocation is captured;
2. restarts Docker;
3. runs an Alpine container through yaoci, with PID, memory, CPU and block-I/O
   limits, a device probe, and a `/bin/busybox` program;
4. checks the container is running, runs `yaoci state` explicitly, reads the
   cgroup files to confirm each limit was enforced, checks the program's
   output marker, then stops and removes the container;
5. confirms Docker invoked `create`, `start`, `state`, `kill` and `delete`;
6. **always** restores `daemon.json` and restarts Docker, even on failure.

`make docker-userns-test` (`scripts/docker-userns-test.sh`) does the same under
`"userns-remap": "default"`. It checks the user inside is 0, that
`/proc/self/uid_map` maps 0 to the `dockremap` range, that devices work, that
the host sees the container owned by the remapped user, that limits are
enforced, and that delete removes the process and cgroup. Docker's image store
is separate under `userns-remap`, so the image is pulled again.

Both share one backup file, so a failed run is undone by
`make docker-runtime-restore`.

Not tested: rootless Docker (needs `newuidmap` multi-ID mappings), Docker
with a time namespace, AppArmor and SELinux.

## Continuous integration

There is none yet. It is planned (see the roadmap). CI can run `make check`;
the privileged and Docker targets need a machine with root, Docker and
cgroup v2.

## Troubleshooting

- **Leftover directories** after a crash: `/tmp/yaoci-*` may be owned by root.
  Remove them with `sudo rm -rf` (one pattern per command in zsh).
- **Leftover cgroups**: tests create cgroups under `/sys/fs/cgroup` (for
  example `yaoci-orphan-test`). Remove empty ones with `rmdir`.
- **A hang** in a test that creates a container: the child is waiting on a
  pipe. Check for a forgotten close of a write end in the test.
- **A test passes alone but fails after another**: a previous test leaked state;
  fix the leak, not the order.
