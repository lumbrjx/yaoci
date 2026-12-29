# Interface reference

Every function declared in a header. If you add one, add it here:
`make check-docs` fails until every declared name appears in this file.

How to read the tables: **Takes / returns** gives the inputs and the result.
**Ownership and cleanup** says what the caller must close, free or keep alive.
Error codes are named when a caller is expected to react to them.

## Conventions used by every interface

- **Results.** A function returns `enum error_code` (`ERROR_NONE` is 0), or a
  small struct that carries an `error` field beside its value. Check `error`
  before using the value. No function reports failure through `errno` alone.
- **Borrowed pointers.** A `const char *` or struct pointer passed in is
  borrowed for the duration of the call, unless this page says it is kept.
  Pointers inside `struct process_settings` and `struct cgroup_settings` borrow
  from the parsed `oci_config`; keep the config alive until the call returns.
- **Descriptors.** A result that holds a descriptor transfers ownership to the
  caller, who must close it (`dp_close`, or the specific close function named).
  Every descriptor yaoci opens is close-on-exec unless a note says otherwise.
- **No allocation.** No yaoci function allocates memory. Library calls
  (json-c, libocispec) do, inside the library; the matching `free_*` is named.
- **Concurrency.** yaoci is single-threaded. "Locked" means the caller holds
  the container's state lock (`open_state`). Process-wide variables (log
  destination, debug capture path, failure note) are not thread safe.
- **Errors in the child.** Functions the child calls are used after `fork` or
  `clone`: they must not allocate and must be safe to call before `exec`.

---

## Command line

Headers: `src/cmd.h`, `src/parse.h`, `src/parse_global.h`, `src/parse_options.h`,
`src/router.h`, `src/cmd_support.h`.

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `parse_command_line` | `argc`, `argv`, `request`, `error` out; 0 or -1 | `request` is filled with pointers **into `argv`** and static strings; `argv` must outlive it. On -1, `*error` points to a static message. | Defaults the state root to `/run/yaoci`. Handles `--help` and `--version` itself. |
| `parse_global_options` | `argc`, `argv`, `options`, `command_index` out, `error` out; 0 or -1 | Pointers into `argv`. | Reads options until the first argument that does not start with `-`. |
| `parse_create_options` | args after `create`; fills `create_options`; 0 or -1 | Pointers into `argv`. | Uses `getopt_long`; resets `optind`. Refuses `--no-new-keyring`. |
| `parse_container_id` | args; one ID out; 0 or -1 | Pointer into `argv`. | Used by `start` and `state`. Exactly one non-empty argument. |
| `parse_kill_options` | args; fills `kill_options`; 0 or -1 | Pointers into `argv`. | `--all` or `-a`, then ID and signal. |
| `parse_delete_options` | args; fills `delete_options`; 0 or -1 | Pointers into `argv`. | `--force` or `-f`, then ID. |
| `route_command` | `command_request`; exit status | None. | Calls exactly one `cmd_*`. |
| `cmd_create` | globals, create options; exit status | Owns every resource it makes until it returns; cleans up on failure. | See [command-flows.md](command-flows.md#create). Holds no lock while building. |
| `cmd_start` | globals, start options; exit status | Holds the state lock for the whole call and releases it. | Needs status `created`. |
| `cmd_state` | globals, state options; exit status | Holds and releases the lock. | Writes JSON to standard output. |
| `cmd_kill` | globals, kill options; exit status | Holds and releases the lock. | |
| `cmd_delete` | globals, delete options; exit status | Holds and releases the lock. | State is removed last. |
| `fail_command` | command name, error; returns 125 | None. | Prints through `print_command_error`. |
| `fail_command_detail` | command name, error, `error_detail`; returns 125 | None. | Includes operation, subject and `errno`. |
| `rootless_enabled` | global options; bool | None. | `auto` (or unset) means rootless when `dp_unprivileged()`. |

## Output, logging and errors

Headers: `src/output.h`, `src/logging.h`, `include/yaoci/errors.h`,
`include/yaoci/runtime.h`. See [errors-and-logging.md](errors-and-logging.md).

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `print_usage` | program name; error | None. | Standard output. |
| `print_version` | none; error | None. | Standard output. |
| `print_error` | message; error | None. | A diagnostic with no command name, to the runtime log. |
| `print_command_error` | command, error; error | None. | `yaoci: <command>: <message>` to the runtime log. |
| `print_command_error_detail` | command, error, detail; error | None. | Appends `operation subject: strerror`. Needs the result to fit 768 bytes. |
| `print_state` | `container_state`; error | None. | The public OCI state JSON on standard output. |
| `configure_runtime_log` | path or NULL, format or NULL; error | Keeps the **pointer** to `path`; it must outlive the process's use of the log. | Opens `path` once to prove it is writable. Fails with `ERROR_LOG_CONFIGURE` or `ERROR_LOG_FORMAT`. |
| `log_runtime_error` | command or NULL, message; error | None. | One bounded record (1024 bytes), text or JSON. |
| `configure_debug_capture` | path or NULL, `argc`, `argv`; error | Keeps the pointer to `path`. NULL or empty clears it. | Appends the invocation's `argv`. |
| `capture_config` | `oci_config`; error | Allocates and frees the JSON itself. | No-op when no capture path is set. |
| `error_message` | error code; static string | Never freed. | Total: every code has a message. |
| `yaoci_version` | none; static string | Never freed. | |

## Configuration

Header: `include/yaoci/oci_config.h`. The only code that sees libocispec types.
See [configuration.md](configuration.md).

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `load_config` | bundle path; `oci_config **`; error | The document is owned by the caller: release with `free_config`. | `ERROR_BUNDLE_*`, `ERROR_CONFIG_*`. |
| `free_config` | `oci_config *` | Releases the document and everything borrowed from it. | Safe on NULL. |
| `validate_config` | `oci_config *`; error | None. | Fail-closed: unsupported fields return `ERROR_UNSUPPORTED_OCI_CONFIG`. |
| `config_version` | `oci_config *`; borrowed string | Valid until `free_config`. | |
| `config_rootfs` | `oci_config *`; borrowed string | Valid until `free_config`. | |
| `resolve_rootfs` | bundle, config, `char path[PATH_MAX]`; error | Caller's buffer is filled. | Result stays inside the bundle. |
| `config_hooks` | config; `hooks_settings` by value | Pointers borrow from config. | Meaningful after `validate_config`. |
| `config_process` | config; `process_settings` by value | Pointers borrow from config; arrays are fixed size. | |
| `validate_cgroup_config` | config, manager; error | None. | `ERROR_CGROUP_CONFIG`. |
| `config_cgroup` | config, manager; `cgroup_settings` by value | Borrows the path from config. | |
| `make_config_json` | config; allocated JSON text via out parameter; error | Release with `free_config_json`. | Used by debug capture. |
| `free_config_json` | the text | Releases it. | |

## Process life

Headers: `include/yaoci/process.h`, `src/process_spawn.h`, `src/process_child.h`,
`src/process_resources.h`, `src/process_kernel.h`. See
[process-creation.md](process-creation.md).

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `create_process` | `process_request` by value; `process_result` | On success the caller owns `terminal_master` (if any) and `execution_channel` is a number inside the child, not a descriptor of the caller. On failure everything is already undone. | Needs a 1 MiB stack frame. May fail with `ERROR_KERNEL_UNSUPPORTED`. |
| `start_process` | identity, execution channel; error | None. | `start_process_within` with 5000 ms. |
| `start_process_within` | identity, channel, timeout ms; error | Opens and closes its own pidfd. | `ERROR_PROCESS_NOT_FOUND` when the process is gone; `ERROR_PROCESS_START` or the child's reported error when `exec` fails. |
| `signal_process` | identity, signal name or number; error | None. | Through a pidfd only. `ERROR_SIGNAL_INVALID`, `ERROR_PROCESS_NOT_FOUND`. |
| `signal_processes` | identity, cgroup identity, signal; error | None. | Every process in an owned cgroup (`--all`). `ERROR_CGROUP_NOT_OWNED` when not owned. |
| `terminate_process` | identity; error | None. | Kills through a handle and waits for exit; collects a zombie child. |
| `verify_cleanup_provable` | identity; error | None. | `ERROR_NONE` if the process is gone or is init of its own PID namespace; otherwise `ERROR_CLEANUP_UNPROVABLE`. |
| `check_process` | identity; `process_check` | None. | Reports alive or gone; collects a zombie child. |
| `spawn_process` | request, `creation_files`, stack, stack size; `child_handoff` | Takes the descriptors in `files`; the parent ends move into the handoff, the child ends are closed. | `fork` or `clone`; in the child it never returns. |
| `confirm_process` | request, handoff; `process_result` | Consumes the handoff and closes its descriptors except the terminal master and execution channel number. | Runs the parent side of every pause (ID maps, hooks). 5 s plus hook budgets. |
| `run_process_child` | request, files; never returns | Takes the child's descriptors. | Ends in `exec` or `dp_abort_child`. |
| `open_creation_files` | rootfs path, terminal flag, hook gate flag; `creation_files` | Caller closes with `close_creation_files` unless ownership moved to `spawn_process`. | Check `.error` first. |
| `close_creation_files` | `creation_files` | Closes every descriptor in it. | Safe on a partly filled bundle. |
| `observe_process` | pid; `process_observation` | None. | Reads `/proc/<pid>/stat`: start time and zombie state. |
| `wait_process_stopped` | pid; error | None. | Waits up to 5 s for the child to stop after `SIGSTOP`. `ERROR_PROCESS_TIMEOUT` otherwise. |
| `terminate_child_process` | pid; error | Reaps the child. | `SIGKILL`, then waits up to 5 s. For a child of this process only. |
| `terminate_verified_process` | handle, pid; error | The handle stays the caller's. | `SIGKILL` through the handle, then waits up to 5 s; works for non-children. |
| `collect_child_process` | pid; error | Reaps a child that already exited. | |

## State

Headers: `src/state.h`, `src/state_store.h`, `src/state_json.h`. See
[state.md](state.md).

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `init_state` | state, id, bundle, identity, cgroup, channel; error | Copies the strings into the struct. | `ERROR_STATE_INVALID` if text does not fit 4096 bytes. |
| `add_state` | root, state; error | Takes and releases the lock itself. | Creates the container directory. `ERROR_STATE_EXISTS` if the ID is taken. On failure removes what it made. |
| `open_state` | root, container ID; `state_session` | The session holds an exclusive lock. **Always** call `close_state`, also when `.error` is set (it is then a no-op). | Loads and reconciles. |
| `mark_state_running` | session; error | Rewrites the file. | Only from `created`; otherwise `ERROR_CONTAINER_NOT_CREATED`. On failure the in-memory status is restored. |
| `mark_state_stopped` | session; error | Rewrites the file. | Idempotent. |
| `delete_state` | session; error | Removes the file and the directory; the lock is still held until `close_state`. | |
| `close_state` | session | Releases the lock and descriptors. | Safe to call twice. |
| `open_state_store` | session, root, ID, create flag; error | Fills the session's descriptors. | `ERROR_STATE_ID` for an unsafe name. |
| `read_state_store` | session, ID; error | None. | Decodes and validates. |
| `write_state_store` | session; error | None. | Durable atomic replace. |
| `delete_state_store` | session; error | None. | |
| `close_state_store` | session | Closes the descriptors, sets them to -1. | |
| `encode_state` | state; `state_encoding` | The JSON object belongs to the caller: `json_object_put`. | |
| `decode_state` | JSON, container ID, state out; error | Does not keep the JSON. | `ERROR_STATE_INVALID` on any problem. |

## cgroups

Header: `src/cgroup.h`. Picks the backend (filesystem or systemd) and hides it
from the process code.

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `prepare_cgroup` | `cgroup_settings`; `cgroup_handle` | The handle owns a directory descriptor. Release with `close_cgroup`; remove the cgroup with `remove_cgroup`. | Applies memory, CPU, I/O, device and PID limits before any process joins (filesystem backend). Check `.error`. |
| `join_cgroup` | handle, pid; error | None. | Filesystem: write `cgroup.procs` and verify. Systemd: start a scope with the process, then apply the CPU, I/O and device controls and wait for membership. |
| `close_cgroup` | handle | Closes the descriptor; does not remove the cgroup. | |
| `remove_cgroup` | identity; error | None. | Only if `owned`. Filesystem: waits up to 5 s for the cgroup to empty, then removes nested cgroups first. Systemd: stops the scope. |
| `signal_cgroup` | identity, signal; error | None. | `ERROR_CGROUP_NOT_OWNED` unless owned. |

## Hooks

Header: `src/hooks.h`.

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `run_hook_list` | list, container ID, bundle, status, pid; error | None. | Builds the OCI state document once and runs each hook in order, stopping at the first failure (`ERROR_HOOK_FAILED`, `ERROR_HOOK_TIMEOUT`). |
| `hook_list_budget_ms` | list; milliseconds | None. | The sum of every hook's timeout or the 30 s default. |
| `hooks_need_handoff` | hooks; bool | None. | True when prestart, createRuntime, createContainer or startContainer hooks exist. |

## Data plane

Header: `include/yaoci/dp.h`. Every function here may call the operating
system. See [data-plane.md](data-plane.md) for the delivery rules.

### Policy and plumbing

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `dp_run` | action, context, `dp_policy`; error | Context is the caller's. | Bounded retry loop. `attempts` of 0 is `ERROR_INVALID_ARGUMENT`. |
| `dp_close` | descriptor; error | Closes it. A negative value is a no-op. | Never retried. |
| `dp_read` | descriptor, buffer, size; `dp_fd_io` | None. | Fills the buffer unless EOF; `.size` may be short. |
| `dp_write` | descriptor, data, size; `dp_fd_io` | None. | Writes everything or reports an error. |
| `dp_make_pipe` | none; `dp_pipe_result` | Caller closes both ends. | Close-on-exec. |
| `dp_append_text` | path, fragments, count; error | None. | Opens the file append-only, writes, closes. `NULL, 0` only checks the file can be opened. |
| `dp_write_text` | stream choice, fragments, count; error | None. | Standard output or standard error. |

### Files and configuration

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `dp_open_root` | path; `dp_fd_result` | Caller closes. | Directory descriptor for the rootfs. |
| `dp_reopen_root` | current descriptor, path; `dp_fd_result` | Closes `current` on success. | Verifies same device and inode as before; used after `unshare`. |
| `dp_open_config` | bundle path; `dp_stream_result` | Release with `dp_close_config`. | Opens `config.json` below the bundle; it must be a regular file. |
| `dp_close_config` | stream; error | Closes it. | |
| `dp_canonical_path` | path; `dp_path_result` | Result is by value in a `PATH_MAX` buffer. | Absolute, symlinks resolved. |
| `dp_resolve_root` | bundle, configured path; `dp_path_result` | By value. | Rejects a rootfs outside the bundle. |
| `dp_prepare_pid_file` | path, pid; `dp_pid_file` | Must end in `dp_commit_pid_file` or `dp_discard_pid_file`. | Writes and syncs a temporary file; nothing is visible yet. |
| `dp_commit_pid_file` | `dp_pid_file *`; error | Consumes the prepared file. | Publishes with `linkat`; `ERROR_PID_FILE_EXISTS` if the target exists. No trailing newline in the file. |
| `dp_discard_pid_file` | `dp_pid_file *`; error | Releases it. | No-op if nothing is prepared. |

### State storage

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `dp_store_open` | root, name, create flag; `dp_store` | Caller releases with `dp_store_close`. | Takes the exclusive lock. With `create`, makes the directory (and the root chain) and fails with `ERROR_STATE_EXISTS` if it is there. |
| `dp_store_read` | store, file name; `dp_fd_result` | Caller closes the descriptor. | Regular files only, no symlinks. |
| `dp_store_replace` | store, file name, data, size; error | None. | Temporary file, sync, rename, sync directory. |
| `dp_store_remove` | store, file name; error | The lock stays held. | Removes the file, then the directory, with syncs. |
| `dp_store_close` | store | Closes both descriptors, releasing the lock. | |

### cgroups

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `dp_cgroup_prepare` | root, path; `dp_cgroup` | Release with `dp_cgroup_close`. `.created` says whether this call made it. | Makes each missing component. |
| `dp_cgroup_open` | root, path; `dp_cgroup` | Release with `dp_cgroup_close`. | Must exist. |
| `dp_cgroup_close` | `dp_cgroup` | Closes the directory. | Does not remove it. |
| `dp_cgroup_set_task_limit` | cgroup, limit; error | None. | `pids.max`; -1 is `max`. |
| `dp_cgroup_set_memory` | cgroup, resources; error | None. | `memory.max`, `memory.low`, `memory.swap.max`, for the fields that are set. |
| `dp_cgroup_set_cpu` | cgroup, resources; error | None. | `cpu.weight`, `cpu.max`, `cpu.max.burst`, `cpu.idle`, `cpuset.*`. |
| `dp_cgroup_set_io` | cgroup, resources; error | None. | `io.weight`, `io.max`. |
| `dp_cgroup_set_devices` | cgroup, resources; error | None. | Builds and attaches the ordered device program. |
| `dp_cgroup_join` | cgroup, pid; error | None. | Writes `cgroup.procs`, then verifies membership. |
| `dp_cgroup_has_process` | cgroup, pid; error | None. | `ERROR_CGROUP_MEMBERSHIP` when absent. |
| `dp_cgroup_wait_process` | cgroup, pid, timeout ms; error | None. | Polls every 10 ms. |
| `dp_cgroup_remove` | root, path; error | None. | One empty cgroup. |
| `dp_cgroup_wait_empty` | root, path, timeout ms; error | None. | Waits on `cgroup.events`; a missing cgroup counts as empty; `ERROR_PROCESS_TIMEOUT` on timeout. |
| `dp_cgroup_remove_tree` | root, path; error | None. | Removes nested cgroups first; missing is success. |
| `dp_cgroup_signal_tree` | root, path, signal; error | None. | `cgroup.kill` for `SIGKILL` when present, otherwise each process through a handle. |
| `dp_systemd_scope_start` | unit, slice, pid, resources; `dp_systemd_scope` | None; `.created` says whether yaoci made the scope. | Native D-Bus call, no `systemctl`. |
| `dp_systemd_scope_stop` | unit; error | None. | Stops and collects a scope yaoci created. |

### Process identity and control

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `dp_prepare_standard_io` | none; error | None. | Makes descriptors 0, 1, 2 exist and survive `exec`. |
| `dp_validate_inherited_fds` | count; error | None. | Descriptors 3 to 2+count must be open. |
| `dp_fork` | none; `dp_pid_result` | Parent owns the child. | |
| `dp_clone` | entry, argument, stack top, flags; `dp_pid_result` | Stack must stay valid while the child runs; `stack_top` is its end. | The child runs `entry(argument)`. |
| `dp_fork_joined` | joins, count; `dp_pid_result` | Parent owns the child. | Joins the PID namespace in the parent first, forks, restores. If the restore fails the child is killed and the call fails. |
| `dp_open_pidfd` | pid; `dp_fd_result` | Caller closes. | `ERROR_PROCESS_NOT_FOUND` if no such process. |
| `dp_open_process` | pid, saved start time; `dp_process_handle` | Release with `dp_close_process`. | Opens a pidfd first, then checks the start time while holding it. A different start time is `DP_PROCESS_GONE`. |
| `dp_close_process` | handle | Closes the descriptor and marks it unusable. | Safe if already closed. |
| `dp_process_owns_pid_namespace` | handle, bool out; error | None. | True when the process is init of its own PID namespace. |
| `dp_signal` | pid, signal; error | None. | By number; for processes yaoci just made. |
| `dp_signal_handle` | handle, signal; error | None. | Through `pidfd_send_signal`. `ERROR_PROCESS_NOT_FOUND` if it exited. |
| `dp_wait_process_exit` | pid, timeout ms; error | None. | Works for non-children; a missing process counts as exited. |
| `dp_wait_handle_exit` | handle, timeout ms; error | None. | |
| `dp_wait` | pid, include-stopped flag, timeout ms; `dp_wait_result` | None. | One observation of a child; reports event, pending, timeout, no child or failure. |
| `dp_wait_child_ready` | descriptor, timeout ms; `dp_child_report` | None. | Reads one report from the child's pipe. A pause report has `.pause` set. |
| `dp_resume_process` | handle, pid, channel, timeout ms; error | None. | `SIGCONT`, then waits for the exec result on the channel. |
| `dp_inspect_process` | pid; `dp_process_info` | None. | Start time and zombie flag from `/proc`. |

### Child setup (called in the child, before `exec`)

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `dp_abort_child` | error descriptor, report; never returns | None. | Writes the report and `_exit`s without running cleanup handlers. |
| `dp_record_failure` | code, operation, subject; the same code | Copies the strings. | Saves `errno` first. One note per process. |
| `dp_take_failure` | code; `error_detail` | None. | Returns and clears the note only if it was saved for that code. |
| `dp_unprivileged` | none; bool | None. | True when the effective uid is not 0. |
| `dp_write_id_maps` | child pid, uid maps, count, gid maps, count; error | None. | Parent side. Writes `setgroups` `deny` first when unprivileged. |
| `dp_become_namespace_root` | none; error | None. | `setresgid`, `setgroups`, `setresuid` to 0. |
| `dp_namespace_clone_flags` | namespace set; `clone` flags | None. | `CLONE_NEWPID` and `CLONE_NEWUSER` only. |
| `dp_validate_namespace_joins` | joins, count, created set; error | None. | Opens each path and verifies the type, then closes it. |
| `dp_join_namespaces` | joins, count; error | None. | User namespace first. PID is skipped (joined by the fork). |
| `dp_enter_namespaces` | created set; error | None. | `unshare` of the non-PID, non-user kinds. |
| `dp_set_hostname` | name or NULL; error | None. | No-op for NULL or empty. |
| `dp_set_oom_score_adj` | value; error | None. | Writes `/proc/self/oom_score_adj`. |
| `dp_validate_oom_score_adj` | value; error | None. | -1000 to 1000. |
| `dp_set_no_new_privileges` | bool; error | None. | |
| `dp_validate_limits` | limits, count; error | None. | |
| `dp_set_limits` | limits, count; error | None. | `setrlimit`; the failure note names the limit. |
| `dp_validate_scheduler` | settings; error | None. | |
| `dp_apply_scheduler` | settings; error | None. | `sched_setattr`. |
| `dp_validate_io_priority` | settings; error | None. | |
| `dp_apply_io_priority` | settings; error | None. | `ioprio_set`. |
| `dp_validate_umask` | mask; error | None. | |
| `dp_set_umask` | mask; error | None. | |
| `dp_validate_capabilities` | settings; error | None. | Checks names and relationships. |
| `dp_prepare_capabilities` | settings; error | None. | Narrows the bounding set and keeps capabilities across the uid change. |
| `dp_set_capabilities` | settings; error | None. | Installs the sets after the uid change. |
| `dp_set_user` | uid, gid, groups, count; error | None. | `setgroups`, `setgid`, `setuid`. |
| `dp_validate_seccomp` | settings; error | None. | |
| `dp_apply_seccomp` | settings; error | The libseccomp context is released inside. | Loads the filter for this process. |
| `dp_attach_terminal` | slave descriptor; error | Closes `slave` if above 2. | `setsid`, controlling terminal, `dup2` to 0, 1, 2. |
| `dp_execute` | argv, environment, preserve count; error only on failure | Does not return on success. | Marks all other descriptors close-on-exec, then `execvp`. NULL environment means empty. |
| `dp_run_hook` | hook, input, size; error | None. | Runs one hook with input on stdin; output discarded; `ERROR_HOOK_FAILED` or `ERROR_HOOK_TIMEOUT`. |
| `dp_check_kernel_support` | none; error | None. | `ERROR_KERNEL_UNSUPPORTED` when `openat2` or `mount_setattr` is missing. |

### Filesystem setup (called in the child)

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `dp_isolate_root` | root descriptor, path; `dp_fd_result` | Closes the old descriptor, returns a new one. | Makes `/` recursively private, bind-mounts the rootfs on itself, then reopens it with `dp_reopen_root`. |
| `dp_apply_mounts` | root, mounts, count; `dp_mount_result` | None. | On failure the result names the operation, destination and `errno`. |
| `dp_merge_bind_flags` | requested flags, source flags; flags | None. | Pure. Carries the source's restrictions into a bind remount. |
| `dp_create_standard_devices` | root; error | None. | Removes what it created on failure. |
| `dp_create_standard_device_links` | root; error | None. | |
| `dp_create_devices` | root, devices, count; error | None. | |
| `dp_apply_path_rules` | root, masked, count, read-only, count; `dp_mount_result` | None. | |
| `dp_remount_root_readonly` | root; `dp_mount_result` | None. | |
| `dp_validate_sysctls` | names, values, count, created set; error | None. | |
| `dp_apply_sysctls` | root, names, values, count; error | None. | Through the container's `/proc/sys`; no symlinks. |
| `dp_enter_root` | root, working directory, entry; `dp_mount_result` | Closes `root`. | `pivot_root`, move-and-chroot, or `chroot`. |

### Sockets and terminals

| Function | Takes / returns | Ownership and cleanup | Notes |
|---|---|---|---|
| `dp_socket_listen` | options; `dp_socket_result` | Release with `dp_socket_close`, which also unlinks the path it created. | Binds, applies the requested permissions with `chmod`, then listens. A failure at any step closes and unlinks. |
| `dp_socket_connect` | options; `dp_socket_result` | Release with `dp_socket_close`. | Does not own the path. |
| `dp_socket_accept` | listener; `dp_socket_result` | Release the new socket with `dp_socket_close`. | One `accept4`; not retried. |
| `dp_socket_set_nonblocking` | socket, flag; `dp_socket_result` | None. | |
| `dp_socket_read` | socket, buffer, capacity; `dp_socket_io` | None. | One read. |
| `dp_socket_write` | socket, data, size; `dp_socket_io` | None. | One send, `MSG_NOSIGNAL`. |
| `dp_socket_send_fd` | socket, descriptor, name; error | The caller keeps its descriptor. | `SCM_RIGHTS`; the name is the payload. |
| `dp_socket_receive_fd` | socket; `dp_descriptor_result` | The caller owns the received descriptor. | Received close-on-exec; truncation is an error. |
| `dp_socket_close` | socket; error | Closes and unlinks an owned path. | |
| `dp_open_terminal` | none; `dp_terminal_pair` | Caller closes both with `dp_close_terminal`. | Close-on-exec. |
| `dp_close_terminal` | descriptor; error | Closes it; negative is a no-op. | |
