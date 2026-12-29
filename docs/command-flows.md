# Command flows

How each command travels from `argv` to the kernel. File names are in
`src/` unless a path is given. The functions named here are described in
[interfaces.md](interfaces.md).

## Command line

```
yaoci [global options] <command> [command options] <arguments>
```

| Command | Arguments |
|---|---|
| `create` | `[--bundle PATH] [--console-socket PATH] [--pidfd-socket PATH] [--pid-file PATH] [--no-pivot] [--preserve-fds N] <container-id>` |
| `start` | `<container-id>` |
| `state` | `<container-id>` |
| `kill` | `[--all] <container-id> <signal>` |
| `delete` | `[--force] <container-id>` |
| `version` | none |

Global options (before the command): `--root DIR` (state root, default
`/run/yaoci`), `--log PATH`, `--log-format text|json`,
`--systemd-cgroup`, `--rootless true|false|auto`, and `--yaoci-debug-log PATH`.
`--debug` and `--no-new-keyring` are parsed and refused with a message.

Every command starts the same way:

```
main()
  parse_command_line()           parse.c, parse_global.c, parse_options.c
  configure_runtime_log()        logging.c  (log file and format)
  configure_debug_capture()      logging.c  (optional argv capture)
  route_command()                router.c   -> cmd_<command>()
```

A parse error prints one line and exits with 2. A failure inside a command
exits with 125. Success is 0.

## CREATE

`create` builds a container that is fully set up and **stopped**. The program
has not run. START runs it.

```
cmd_create()                                   cmd_create.c
  dp_canonical_path(bundle)                    absolute path, saved in state
  create_bundle_process()
    load_config()                              oci_config.c -> dp_open_config
    capture_config()                           optional debug copy
    validate_config()                          fail closed on unsupported fields
    validate_cgroup_config()
    resolve_rootfs()                           dp_resolve_root: stays inside bundle
    config_process(), config_cgroup()          config -> plain settings
    create_process()                           process_create.c
      validate_request()                       range and consistency checks
      prepare_cgroup()                         cgroup.c -> dp_cgroup_prepare
      open_creation_files()                    rootfs fd, pipes, terminal
      spawn_process()                          process_spawn.c: fork or clone
        run_process_child()                    process_child.c, in the child
      confirm_process()                        wait for "ready", SIGSTOP the child
      finish_cgroup()                          join_cgroup: move child into cgroup
  deliver_terminal()                           send PTY master to --console-socket
  deliver_process_descriptor()                 send pidfd to --pidfd-socket
  dp_prepare_pid_file()                        written, not yet visible
  init_state(), add_state()                    state.json saved, status "created"
  dp_commit_pid_file()                         PID file becomes visible
```

On any failure after the process exists, `cancel_create` discards the PID
file, terminates the process and removes the cgroup, then reports the
**first** error. Cleanup failures are printed as extra lines.

```mermaid
sequenceDiagram
    participant Cmd as yaoci create (parent)
    participant Child as container process (child)
    participant K as kernel

    Cmd->>Cmd: validate config and request
    Cmd->>K: create cgroup, open rootfs, make pipes
    Cmd->>K: fork or clone (new PID or user namespace)
    K-->>Child: child starts in run_process_child
    opt user namespace created
        Child->>Cmd: pause: need ID maps
        Cmd->>K: write uid_map and gid_map
        Cmd->>Child: release (host PID)
        Child->>K: become root of the namespace
    end
    Child->>K: join and create namespaces, hostname
    Child->>K: mounts, devices, sysctls, masked paths
    opt runtime hooks configured
        Child->>Cmd: pause: run prestart and createRuntime
        Cmd->>Cmd: run hooks
        Cmd->>Child: release
        Child->>Child: run createContainer hooks
    end
    Child->>K: pivot_root, scheduler, limits, capabilities, user
    Child->>Cmd: "ready" on the error pipe
    Child->>Child: block on the start gate
    Cmd->>K: SIGSTOP the child, wait until stopped
    Cmd->>K: move the child into its cgroup
    Cmd->>Cmd: save state.json (created), commit PID file
```

Details of the child's steps and the descriptors are in
[process-creation.md](process-creation.md).

## START

```
cmd_start()                                    cmd_start.c
  open_state()                                 lock + read + reconcile
  status must be "created"                     else ERROR_CONTAINER_NOT_CREATED
  load_config(state.bundle)                    hooks are read again from the bundle
  start_process_within()                       process_control.c
    open_identity() -> dp_open_process()       pidfd + start-time check
    dp_resume_process()                        dp_start.c
      open /proc/<pid>/fd/<channel>            the exec-confirmation pipe
      dp_signal_handle(SIGCONT)                through the pidfd
      wait_for_execution()                     EOF = exec worked, report = failed
  mark_state_running()                         state.json: "running"
  run_hook_list(poststart)                     failure is printed, not fatal
  close_state()
```

```mermaid
sequenceDiagram
    participant S as yaoci start
    participant P as container process (stopped)
    participant K as kernel

    S->>S: lock the state, check the status is created
    S->>K: open a pidfd, check the start time
    S->>K: open the exec channel through /proc/PID/fd/N
    S->>P: SIGCONT through the pidfd
    P->>P: the start gate opens
    P->>P: startContainer hooks, no_new_privs, seccomp
    P->>K: exec the program, which closes the channel
    S->>S: end of file on the channel means success
    S->>S: save status running, run poststart hooks
```

In the child, after the SIGCONT, the start gate opens and the child runs the
`startContainer` hooks, sets `no_new_privs`, loads the seccomp filter and calls
`exec`. The pipe has close-on-exec set, so a successful `exec` closes it and
START sees end-of-file. A failure before or at `exec` arrives as an error
record, and START prints it with its operation, path and errno, for example
`execvp /missing: No such file or directory`.

If START fails after the process was resumed, `cancel_start` terminates the
process and marks the state stopped. The default wait for the program to
`exec` is 5 seconds, plus the time budget of the `startContainer` hooks.

## STATE

```
cmd_state()                                    cmd_state.c
  open_state()                                 lock + read + reconcile
  print_state()                                output.c: JSON on stdout
  close_state()
```

Output fields: `ociVersion` ("1.0.2"), `id`, `status`, `pid`, `bundle`.
Because `open_state` reconciles, a container whose process has exited is
reported as `stopped` and the file is updated.

## KILL

```
cmd_kill()                                     cmd_kill.c
  open_state()
  stopped            -> ERROR_PROCESS_NOT_FOUND
  --all              -> signal_processes()     check identity, then signal_cgroup()
  otherwise          -> signal_process()       open_identity(), dp_signal_handle()
  close_state()
```

Signals: `HUP INT QUIT KILL TERM USR1 USR2 STOP CONT` (with or without a `SIG`
prefix) or a number from 1 to 64. `--all` needs a cgroup that yaoci owns; it
signals every process in the container's cgroup tree. For `SIGKILL` it writes
to `cgroup.kill` when the file exists (Linux 5.14 and later). Any other signal,
and `SIGKILL` on a kernel without that file, is sent to each process through a
stable handle.

## DELETE

```
cmd_delete()                                   cmd_delete.c
  open_state()
  running and no --force   -> ERROR_CONTAINER_RUNNING
  running and no owned cgroup -> verify_cleanup_provable()
                                 (the init must be the init of its own PID
                                  namespace, else ERROR_CLEANUP_UNPROVABLE)
  owned cgroup             -> signal_cgroup(SIGKILL)
  not stopped              -> terminate_process()    kill through the pidfd, wait
  remove_cgroup()          -> wait until empty, remove nested cgroups first
  delete_state()           -> remove state.json and the directory, durably
  run poststop hooks       -> failure is printed, not fatal
  close_state()
```

Order matters: the state is deleted **last**, and only after cleanup is proven.
If any earlier step fails, the state stays and `delete` can be run again. A
created container that was never started can be deleted without `--force`.

## What each command locks

| Command | Lock held | Writes state |
|---|---|---|
| `create` | taken only at publication (`add_state`) | yes, new file |
| `start` | whole command | `created` to `running` |
| `state` | whole command | only if reconcile finds the process gone |
| `kill` | whole command | only if reconcile finds the process gone |
| `delete` | whole command | removes it |

See [state.md](state.md) for the lock and the file format.
