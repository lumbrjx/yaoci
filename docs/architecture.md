# Architecture

## What yaoci is

One short-lived executable. Each command (`create`, `start`, `state`, `kill`,
`delete`) is a separate process that reads the saved state, does its work and
exits. There is no daemon. The only thing that outlives a command is the
container process itself.

## Layers

The code is split into layers. A layer may call the layers below it and never
the layers above it.

```mermaid
flowchart TD
    CLI["Command line<br/>main.c, parse*.c, router.c"]
    CMD["Commands<br/>cmd_create, cmd_start, cmd_state,<br/>cmd_kill, cmd_delete"]
    SERV["Services<br/>process_*.c, state*.c, cgroup.c,<br/>hooks.c, oci_config.c"]
    OUT["Output<br/>output.c, logging.c, errors.c"]
    DP["Data plane contract<br/>include/yaoci/dp.h"]
    DPC["Data plane code<br/>dp_*.c"]
    K["Kernel and system libraries<br/>syscalls, libseccomp, libsystemd"]

    CLI --> CMD
    CMD --> SERV
    CMD --> OUT
    SERV --> DP
    OUT --> DP
    DP --> DPC
    DPC --> K
```

| Layer | Files | Job |
|---|---|---|
| Command line | `main.c`, `parse.c`, `parse_global.c`, `parse_options.c`, `router.c` | Turn `argv` into a `struct command_request` and call one `cmd_*` function. |
| Commands | `cmd_create.c`, `cmd_start.c`, `cmd_state.c`, `cmd_kill.c`, `cmd_delete.c`, `cmd_support.c` | One use case each. They order the steps, undo them on failure and choose the exit status. They hold no platform details. |
| Services | `process_create.c`, `process_spawn.c`, `process_child.c`, `process_control.c`, `process_kernel.c`, `process_resources.c`, `state.c`, `state_store.c`, `state_json.c`, `cgroup.c`, `hooks.c`, `oci_config.c` | The rules of the runtime: how a container is made, how state is stored, how cgroups are chosen, how config becomes settings. |
| Output | `output.c`, `logging.c`, `errors.c` | Messages, the public `state` JSON, the runtime log. |
| Data plane | `dp_*.c`, declared in `include/yaoci/dp.h` | Every system call and every library call that touches the OS. |

## The data-plane boundary

Raw OS and libc calls (`open`, `mount`, `clone`, `setns`, `kill`, `flock` and
so on) live only in `src/dp_*.c`. Everything else asks the data plane through
a typed function in `dp.h`. `scripts/check-dp-boundary.sh` enforces this with a
fixed list of call names. See [data-plane.md](data-plane.md).

Why: a command that reads like "prepare the cgroup, spawn the child, save the
state" is easy to review. If `mount()` calls were mixed in, the order of the
steps would be lost in platform detail. The boundary also gives one place to
decide how each kind of call is retried.

## Module map

| Prefix | Meaning | Examples |
|---|---|---|
| `cmd_` | Command use cases | `cmd_create`, `fail_command` |
| `parse_` | Command-line parsing | `parse_global_options` |
| `process_` | Container process life | `create_process`, `start_process`, `signal_process` |
| `state` | Persisted container state | `open_state`, `mark_state_running` |
| `cgroup` | Choosing and driving the cgroup backend | `prepare_cgroup`, `remove_cgroup` |
| `oci_config` | The only user of libocispec types | `load_config`, `config_process` |
| `hooks` | Lifecycle hook sequencing | `run_hook_list` |
| `dp_` | Data plane | `dp_clone`, `dp_apply_mounts` |

Headers: public-style headers are in `include/yaoci/` (`dp.h`, `process.h`,
`errors.h`, `oci_config.h`, `runtime.h`). Headers private to one layer are next
to their code in `src/`. Each is described in [interfaces.md](interfaces.md).

## Dependency direction

- `dp_*.c` includes only `yaoci/dp.h` (which brings `yaoci/errors.h`) and the
  plain settings structs in `yaoci/process.h`. It never includes a `cmd_`,
  `process_`, `state` or `cgroup` header.
- `oci_config.c` is the only file that includes libocispec headers. It turns
  the parsed document into `struct process_settings` and
  `struct cgroup_settings`. Nothing below it knows the OCI schema. This keeps
  the schema library replaceable.
- json-c is used by `state_json.c` and `state_store.c` (the state file),
  `hooks.c` (the hook state document) and `output.c` (the `state` command
  output). `make_config_json` uses libocispec's own generator.
- libseccomp is used only by `dp_seccomp.c`. libsystemd only by
  `dp_systemd.c`.
- Commands never call each other. Shared command code is in `cmd_support.c`.

## Ownership and borrowing

The rules, in the order they matter:

1. **No heap allocation and no `goto` in `src/`.** Buffers are bounded and on
   the stack. Walks over paths and trees are iterative with depth caps. The
   child's stack for `clone()` is a 1 MiB array in `create_process`. Libraries
   (json-c, libocispec) allocate inside themselves; yaoci code never calls
   `malloc`.
2. **Settings borrow from the parsed config.** `struct process_settings` and
   `struct cgroup_settings` hold pointers into the `oci_config` document. The
   document must stay alive until `create_process` returns. Settings are
   plain data: copy the struct, never free its members.
3. **Descriptors have one owner at a time.** `open_creation_files` opens the
   rootfs, the pipes and the optional terminal. `create_process` owns them
   until `spawn_process` returns, then the parent keeps the parent ends and
   closes the child ends, and the child closes the parent ends. See the
   descriptor table in [process-creation.md](process-creation.md).
4. **A state session owns a lock.** `open_state` returns a session that holds
   an exclusive lock on the container's state directory. Every path out of a
   command must call `close_state`, which releases the lock.
5. **Results are returned by value.** A function that can fail returns
   `enum error_code`, or a small struct with an `error` field next to its
   value. Check the error before using the value.
6. **Handles are identity-checked.** A process is never addressed by PID alone.
   See below.

## Process identity

A process is identified by its PID **and** its start time (`struct
process_identity`). START, KILL and DELETE open a pidfd first
(`dp_open_process`), then compare the kernel's start time with the saved one
while holding the pidfd. A different start time means the PID was reused and
the process is reported as gone. Signals go through the pidfd
(`pidfd_send_signal`), so a recycled PID is never signalled.

## Concurrency model

yaoci is single-threaded. Concurrency happens between processes:

- **Same container:** commands are serialized by an exclusive `flock` on the
  container's state directory, held from `open_state` to `close_state`.
  A command that cannot take the lock within 5 seconds fails with
  `ERROR_STATE_LOCK`.
- **Different containers:** independent. They share only the state root
  directory and the host.
- **CREATE:** does not hold a lock while it builds the container. It takes the
  lock only when it publishes the state at the end. Two CREATEs of the same ID
  both build a process; the second fails at publication
  (`ERROR_STATE_EXISTS`) and is cleaned up.
- **Process-wide variables:** the runtime log destination, the debug capture
  path and the saved failure note are plain static variables. They are not
  thread safe, and yaoci has no threads.

## Process relationships

```mermaid
flowchart TD
    D["dockerd / containerd"] --> S["containerd shim"]
    S -->|"runs and waits"| C["yaoci create (short-lived)"]
    C -->|"fork or clone"| P["container process<br/>stopped at the start gate"]
    C -->|"writes"| ST["state.json"]
    S -->|"later runs"| C2["yaoci start / kill / delete / state"]
    C2 -->|"reads, locks"| ST
    C2 -->|"pidfd: SIGCONT, signals"| P
    P -->|"exec after START"| PR["your program, e.g. sleep 30"]
```

After `create` exits, the container process is re-parented (to the nearest
subreaper, such as the shim when it sets one, otherwise to init). Later commands do not need to be its parent:
they reach it through its saved identity and a pidfd. A container with its own
PID namespace sees itself as PID 1; the host sees its real PID, which is the
PID saved in the state file.
