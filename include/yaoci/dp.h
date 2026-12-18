#ifndef YAOCI_DP_H
#define YAOCI_DP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#include <linux/limits.h>

#include "yaoci/errors.h"

struct mount_settings;
struct scheduler_settings;
struct io_priority_settings;
struct namespace_join;
struct device_settings;
struct hook_settings;
struct id_mapping;
struct process_limit;
struct process_capabilities;
struct seccomp_settings;
struct cgroup_resources;

/** Bounded delivery policy for one platform operation. */
struct dp_policy {
  unsigned attempts;
  unsigned timeout_ms;
};

/** Outcome of one platform operation attempt. */
struct dp_attempt {
  enum error_code error;
  bool retry;
};

/** Uniform callback shape used by the delivery policy. */
typedef struct dp_attempt (*dp_action)(void *context);

/** Execute an operation with bounded retries and a deadline. */
enum error_code dp_run(dp_action action, void *context,
                       struct dp_policy policy);

/** Result of opening a platform file descriptor. */
struct dp_fd_result {
  int descriptor;
  enum error_code error;
};

/** Result of creating an anonymous read/write pipe. */
struct dp_pipe_result {
  int read_end;
  int write_end;
  enum error_code error;
};

/** Result of transferring bytes through a file descriptor. */
struct dp_fd_io {
  size_t size;
  enum error_code error;
};

/** Why a child stops and waits for the parent during CREATE. */
enum dp_pause {
  DP_PAUSE_NONE,
  /** The new user namespace exists; the parent must write its ID maps. */
  DP_PAUSE_USER_MAPS,
  /** The parent must run the prestart and createRuntime hooks. */
  DP_PAUSE_HOOKS,
};

/** Error or readiness record transferred from a process child. */
struct dp_child_report {
  enum error_code error;
  struct error_detail detail;
  /** Non-zero: the child waits for the parent (see enum dp_pause). */
  unsigned pause;
};

/** Parser-ready stream opened from a validated bundle configuration. */
struct dp_stream_result {
  FILE *stream;
  enum error_code error;
};

/** Canonical path produced by a validated filesystem lookup. */
struct dp_path_result {
  char path[PATH_MAX];
  enum error_code error;
};

/** One borrowed fragment of a text record. */
struct dp_text {
  const char *data;
  size_t size;
};

/** Public process output destination independent from descriptor numbers. */
enum dp_output {
  DP_OUTPUT_STANDARD,
  DP_OUTPUT_ERROR,
};

#define DP_STORE_NAME_MAX 255

#define DP_PID_FILE_NAME_MAX 255

/** Prepared PID publication owned by the data plane until commit or discard. */
struct dp_pid_file {
  int directory;
  bool prepared;
  char temporary[DP_PID_FILE_NAME_MAX + 1];
  char target[DP_PID_FILE_NAME_MAX + 1];
  enum error_code error;
};

/** Locked directory pair used for durable private storage. */
struct dp_store {
  int root;
  int directory;
  char name[DP_STORE_NAME_MAX + 1];
  enum error_code error;
};

/** Open cgroup directory and whether this operation created it. */
struct dp_cgroup {
  int directory;
  bool created;
  enum error_code error;
};

/** Result of creating a transient systemd scope for one process. */
struct dp_systemd_scope {
  char path[PATH_MAX];
  bool created;
  enum error_code error;
};

#define DP_SOCKET_PATH_MAX 108
#define DP_DESCRIPTOR_NAME_MAX 255

/** Unix socket creation policy. */
struct dp_socket_options {
  const char *path;
  mode_t permissions;
  bool nonblocking;
};

/** Unix socket descriptor and owned path state. */
struct dp_socket {
  int descriptor;
  char path[DP_SOCKET_PATH_MAX];
  bool owns_path;
  bool nonblocking;
};

/** Result of a Unix socket operation. */
struct dp_socket_result {
  struct dp_socket socket;
  enum error_code error;
};

/** Result of one socket I/O operation. */
struct dp_socket_io {
  size_t size;
  enum error_code error;
};

/** Result of receiving a descriptor over a Unix socket. */
struct dp_descriptor_result {
  int descriptor;
  char name[DP_DESCRIPTOR_NAME_MAX + 1];
  enum error_code error;
};

/** Entry point used when the data plane creates a clone child. */
typedef int (*dp_child_entry)(void *argument);

/** Result of creating a child process. */
struct dp_pid_result {
  pid_t pid;
  enum error_code error;
};

enum dp_wait_state {
  DP_WAIT_EVENT,
  DP_WAIT_PENDING,
  DP_WAIT_TIMEOUT,
  DP_WAIT_NO_CHILD,
  DP_WAIT_FAILED,
};

/** One non-blocking observation of a child process. */
struct dp_wait_result {
  enum dp_wait_state state;
  bool stopped;
  enum error_code error;
};

/** Kernel-owned identity and execution state for one process. */
struct dp_process_info {
  uint64_t started_at;
  bool zombie;
  enum error_code error;
};

/** Result of applying an ordered mount configuration. */
struct dp_mount_result {
  enum error_code error;
  int system_errno;
  const char *operation;
  const char *destination;
};

/** Namespace policy bits independent from Linux clone flag values. */
enum dp_namespace {
  DP_NAMESPACE_MOUNT = 1u << 0,
  DP_NAMESPACE_UTS = 1u << 1,
  DP_NAMESPACE_IPC = 1u << 2,
  DP_NAMESPACE_NETWORK = 1u << 3,
  DP_NAMESPACE_CGROUP = 1u << 4,
  DP_NAMESPACE_TIME = 1u << 5,
  DP_NAMESPACE_PID = 1u << 6,
  DP_NAMESPACE_USER = 1u << 7,
};

/** Open a directory for safe rootfs entry. */
struct dp_fd_result dp_open_root(const char *path);

/** Reopen the same root directory after changing mount namespaces. */
struct dp_fd_result dp_reopen_root(int current, const char *path);

/** Open and validate config.json below a bundle directory. */
struct dp_stream_result dp_open_config(const char *bundle);

/** Close a configuration stream after parsing. */
enum error_code dp_close_config(FILE *stream);

/** Canonical absolute form of a bundle path, so later commands can reload it.
 */
struct dp_path_result dp_canonical_path(const char *path);

/** Resolve a configured root path and enforce relative bundle containment. */
struct dp_path_result dp_resolve_root(const char *bundle,
                                      const char *configured_path);

/** Append all fragments as one logical text record. */
enum error_code dp_append_text(const char *path,
                               const struct dp_text *fragments,
                               size_t fragment_count);

/** Deliver all text fragments to one public process output. */
enum error_code dp_write_text(enum dp_output output,
                              const struct dp_text *fragments,
                              size_t fragment_count);

/** Create a close-on-exec child-error pipe. */
struct dp_pipe_result dp_make_pipe(void);

/** Close one descriptor and translate failures into runtime errors. */
enum error_code dp_close(int descriptor);

/** Read up to the requested size, retrying interrupted transfers. */
struct dp_fd_io dp_read(int descriptor, void *data, size_t size);

/** Write the complete buffer, retrying interrupted transfers. */
struct dp_fd_io dp_write(int descriptor, const void *data, size_t size);

/** Prepare a durable PID file without making its target path visible. */
struct dp_pid_file dp_prepare_pid_file(const char *path, pid_t process);

/** Atomically publish a prepared PID file without replacing another file. */
enum error_code dp_commit_pid_file(struct dp_pid_file *file);

/** Discard an unpublished PID file and release its resources. */
enum error_code dp_discard_pid_file(struct dp_pid_file *file);

/** Open and exclusively lock one directory below a trusted state root. */
struct dp_store dp_store_open(const char *root, const char *name, bool create);

/** Open and verify one regular file relative to a locked store. */
struct dp_fd_result dp_store_read(struct dp_store store, const char *name);

/** Durably replace one regular file relative to a locked store. */
enum error_code dp_store_replace(struct dp_store store, const char *name,
                                 const void *data, size_t size);

/** Remove a store's file and directory durably while retaining its lock. */
enum error_code dp_store_remove(struct dp_store store, const char *name);

/** Release a locked store and its directory descriptors. */
void dp_store_close(struct dp_store store);

/** Create or open a cgroup-v2 path below a trusted hierarchy root. */
struct dp_cgroup dp_cgroup_prepare(const char *root, const char *path);

/** Open an existing cgroup-v2 path below a trusted hierarchy root. */
struct dp_cgroup dp_cgroup_open(const char *root, const char *path);

/** Set the maximum tasks accepted by a prepared cgroup. */
enum error_code dp_cgroup_set_task_limit(struct dp_cgroup cgroup,
                                         int64_t limit);

/** Apply hard, reservation, and swap memory limits to a cgroup. */
enum error_code dp_cgroup_set_memory(struct dp_cgroup cgroup,
                                     const struct cgroup_resources *resources);

/** Apply cgroup-v2 CPU bandwidth, weight, idle, and placement controls. */
enum error_code dp_cgroup_set_cpu(struct dp_cgroup cgroup,
                                  const struct cgroup_resources *resources);

/** Apply cgroup-v2 block-device weights and throughput limits. */
enum error_code dp_cgroup_set_io(struct dp_cgroup cgroup,
                                 const struct cgroup_resources *resources);

/** Attach the ordered cgroup-v2 device-access policy. */
enum error_code dp_cgroup_set_devices(struct dp_cgroup cgroup,
                                      const struct cgroup_resources *resources);

/** Move a process into a prepared cgroup and verify its membership. */
enum error_code dp_cgroup_join(struct dp_cgroup cgroup, pid_t process);

/** Verify that a process belongs to an open cgroup. */
enum error_code dp_cgroup_has_process(struct dp_cgroup cgroup, pid_t process);

/** Wait briefly for a process to appear in an open cgroup. */
enum error_code dp_cgroup_wait_process(struct dp_cgroup cgroup, pid_t process,
                                       unsigned timeout_ms);

/** Remove an empty cgroup path below a trusted hierarchy root. */
enum error_code dp_cgroup_remove(const char *root, const char *path);

/**
 * Wait until cgroup.events reports no live processes in the subtree. A cgroup
 * that no longer exists counts as empty; ERROR_PROCESS_TIMEOUT means it did
 * not empty within the bounded wait.
 */
enum error_code dp_cgroup_wait_empty(const char *root, const char *path,
                                     unsigned timeout_ms);

/** Remove a cgroup and its nested cgroups, deepest first. Missing is success.
 */
enum error_code dp_cgroup_remove_tree(const char *root, const char *path);

/** Signal a subtree via cgroup.kill when available or stable process handles.
 */
enum error_code dp_cgroup_signal_tree(const char *root, const char *path,
                                      int signal);

/** Release the descriptor owned by a prepared cgroup. */
void dp_cgroup_close(struct dp_cgroup cgroup);

/** Create a delegated transient scope and resolve its cgroup-v2 path. */
struct dp_systemd_scope
dp_systemd_scope_start(const char *unit, const char *slice, pid_t process,
                       const struct cgroup_resources *resources);

/** Stop and collect a transient scope previously created by YAOCI. */
enum error_code dp_systemd_scope_stop(const char *unit);

/** Make descriptors 0, 1, and 2 safe to inherit across execution. */
enum error_code dp_prepare_standard_io(void);

/** Verify that the requested contiguous inherited descriptors are open. */
enum error_code dp_validate_inherited_fds(unsigned count);

/** Create a child with fork and return its process identifier. */
struct dp_pid_result dp_fork(void);

/** Create a child with clone and the supplied stack and entry point. */
struct dp_pid_result dp_clone(dp_child_entry entry, void *argument,
                              void *stack_top, int flags);

/** Open a stable kernel descriptor for a process ID. */
struct dp_fd_result dp_open_pidfd(int64_t process);

/**
 * Wait until a process, child or not, has exited. A process that no longer
 * exists counts as exited; an exited but unreaped process does too.
 */
enum error_code dp_wait_process_exit(pid_t process, unsigned timeout_ms);

/** Deliver a signal to a process with bounded EINTR retry. */
enum error_code dp_signal(pid_t process, int signal);

/** Liveness of a process identity checked through a stable handle. */
enum dp_process_state {
  /** Exited, reaped, or its PID now belongs to a different process. */
  DP_PROCESS_GONE,
  DP_PROCESS_ALIVE,
  /** Exited but not yet collected by its parent. */
  DP_PROCESS_ZOMBIE,
};

/**
 * A pidfd that refers to exactly one process, never to a recycled PID.
 * descriptor is -1 when state is DP_PROCESS_GONE or error is set.
 */
struct dp_process_handle {
  int descriptor;
  enum dp_process_state state;
  enum error_code error;
};

/**
 * Open a pidfd first, then confirm the process still has the saved start time
 * while holding it. A missing process or a different start time is reported
 * as DP_PROCESS_GONE, so a caller can never act on a reused PID.
 */
struct dp_process_handle dp_open_process(pid_t process, uint64_t started_at);

/**
 * Report whether the handle's process is the init of its own PID namespace,
 * so killing it kills every process inside that namespace.
 */
enum error_code
dp_process_owns_pid_namespace(const struct dp_process_handle *handle,
                              bool *owns);

/** Close a handle's descriptor and mark it unusable. */
void dp_close_process(struct dp_process_handle *handle);

/**
 * Signal exactly the process the handle refers to. A process that exited
 * since validation yields ERROR_PROCESS_NOT_FOUND and no signal is sent.
 */
enum error_code dp_signal_handle(const struct dp_process_handle *handle,
                                 int signal);

/** Wait until the handle's process has exited; works for non-children. */
enum error_code dp_wait_handle_exit(const struct dp_process_handle *handle,
                                    unsigned timeout_ms);

/**
 * Resume a stopped process through its handle and confirm that program
 * execution succeeded. The execution channel is opened through the PID and
 * accepted only if the handle shows the process was still the same one.
 */
enum error_code dp_resume_process(const struct dp_process_handle *handle,
                                  pid_t process, int execution_channel,
                                  unsigned timeout_ms);

/** Wait for one child event until the supplied timeout expires. */
struct dp_wait_result dp_wait(pid_t process, bool include_stopped,
                              unsigned timeout_ms);

/** Wait for a child to report CREATE readiness or a detailed failure. */
struct dp_child_report dp_wait_child_ready(int descriptor, unsigned timeout_ms);

/** Read the kernel identity and zombie state for one process. */
struct dp_process_info dp_inspect_process(pid_t process);

/** How a process replaces its view of the filesystem root. */
enum dp_root_entry {
  /** chroot only; used without a mount namespace, leaves the old tree. */
  DP_ROOT_CHROOT,
  /** pivot_root and detach the old root; root must be its own mount. */
  DP_ROOT_PIVOT,
  /** Move the root mount over / then chroot (--no-pivot). */
  DP_ROOT_MOVE,
};

/**
 * Enter a root directory and select the process working directory. A failure
 * names the failed step and carries its errno; destination is the working
 * directory when chdir failed.
 */
struct dp_mount_result dp_enter_root(int root, const char *directory,
                                     enum dp_root_entry entry);

/** Replace supplementary groups, GID, and UID in privilege-safe order. */
enum error_code dp_set_user(uid_t uid, gid_t gid, const gid_t *groups,
                            size_t group_count);

/** Validate supported resource names and soft/hard limit pairs. */
enum error_code dp_validate_limits(const struct process_limit *limits,
                                   size_t count);

/** Install process limits before dropping the child's identity. */
enum error_code dp_set_limits(const struct process_limit *limits, size_t count);

/** Validate one Linux OOM-killer score adjustment. */
enum error_code dp_validate_oom_score_adj(int adjustment);

/** Apply an OOM-killer score adjustment to the calling process. */
enum error_code dp_set_oom_score_adj(int adjustment);

/** Prevent the next exec from gaining new privilege when requested. */
enum error_code dp_set_no_new_privileges(bool enabled);

/** Check capability names and relationships without changing credentials. */
enum error_code
dp_validate_capabilities(const struct process_capabilities *capabilities);

/** Drop unwanted bounding capabilities and preserve sets across a UID change.
 */
enum error_code
dp_prepare_capabilities(const struct process_capabilities *capabilities);

/** Install capability sets after changing UID and before program execution. */
enum error_code
dp_set_capabilities(const struct process_capabilities *capabilities);

/** Validate a syscall-filter policy without installing it. */
enum error_code dp_validate_seccomp(const struct seccomp_settings *settings);

/** Compile and load the syscall filter for the calling child. */
enum error_code dp_apply_seccomp(const struct seccomp_settings *settings);

/** Create a terminal session and connect its slave to standard I/O. */
enum error_code dp_attach_terminal(int slave);

/** Replace the caller while preserving only the requested inherited FDs. */
enum error_code dp_execute(char **arguments, char **environment,
                           unsigned preserve_fds);

/**
 * Remember why a step failed: the current errno, the operation ("open",
 * "write") and its subject (a path). Returns code, so a failing step can
 * write `return dp_record_failure(CODE, "open", path);`. There is one note per
 * process and a new one replaces the old.
 */
enum error_code dp_record_failure(enum error_code code, const char *operation,
                                  const char *subject);

/**
 * Hand back, and clear, the note recorded for code. Returns an empty detail
 * when no note exists or it was recorded for another code, so a stale note
 * never attaches to the wrong error. The child sends this detail to the
 * parent in its report, and the command prints it after the error message.
 */
struct error_detail dp_take_failure(enum error_code code);

/** Report a child setup error and terminate without inherited cleanup. */
_Noreturn void dp_abort_child(int error_descriptor,
                              struct dp_child_report report);

/**
 * Give a new user namespace its ID maps. The kernel treats every ID in it as
 * unmapped (65534) until its uid_map and gid_map are written, and only a
 * process outside the namespace may write them. So the child pauses after
 * creating the namespace, the parent calls this with the child's PID, and the
 * child then continues as the namespace's root (dp_become_namespace_root).
 * An unprivileged caller must write "deny" to setgroups first, so it does.
 */
enum error_code dp_write_id_maps(pid_t child, const struct id_mapping *uids,
                                 size_t uid_count,
                                 const struct id_mapping *gids,
                                 size_t gid_count);

/** Whether this process lacks root, so rootless behavior applies by default. */
bool dp_unprivileged(void);

/** Become uid/gid 0 of the current user namespace once its maps exist. */
enum error_code dp_become_namespace_root(void);

/** Enter non-PID namespaces requested by a process. */
enum error_code dp_enter_namespaces(unsigned namespaces);

/**
 * Validate namespaces to join: only network, IPC, UTS, cgroup, and PID are
 * supported, each at most once and never also created, and every path must
 * open as a namespace file of exactly the declared type.
 */
enum error_code dp_validate_namespace_joins(const struct namespace_join *joins,
                                            size_t count, unsigned created);

/** Join the network, IPC, UTS, and cgroup namespaces; PID is joined by fork. */
enum error_code dp_join_namespaces(const struct namespace_join *joins,
                                   size_t count);

/**
 * Fork a child that is born inside the PID namespace named in joins, if any.
 * The caller's own PID namespace for children is restored before returning.
 */
struct dp_pid_result dp_fork_joined(const struct namespace_join *joins,
                                    size_t count);

/** Validate an OCI scheduler policy, priority, flags, and deadline values. */
enum error_code
dp_validate_scheduler(const struct scheduler_settings *settings);

/** Apply the scheduler settings to the calling process. */
enum error_code dp_apply_scheduler(const struct scheduler_settings *settings);

/** Validate an OCI I/O priority class and level. */
enum error_code
dp_validate_io_priority(const struct io_priority_settings *settings);

/** Apply the I/O priority to the calling process. */
enum error_code
dp_apply_io_priority(const struct io_priority_settings *settings);

/** Validate that a umask fits the permission bits. */
enum error_code dp_validate_umask(unsigned mask);

/** Set the calling process's file-creation mask. */
enum error_code dp_set_umask(unsigned mask);

/** Set the hostname in the already-entered private UTS namespace. */
enum error_code dp_set_hostname(const char *hostname);

/** Apply ordered mounts and identify the exact failed operation. */
struct dp_mount_result
dp_apply_mounts(int root, const struct mount_settings *mounts, size_t count);

/**
 * Run one lifecycle hook: execve its absolute path with the configured argv
 * and environment, feed input on stdin, discard its output, and wait for it.
 * A non-zero exit or signal is ERROR_HOOK_FAILED; exceeding the timeout (the
 * default is 30 seconds) kills the hook and gives ERROR_HOOK_TIMEOUT.
 */
enum error_code dp_run_hook(const struct hook_settings *hook, const char *input,
                            size_t size);

/** Fail with ERROR_KERNEL_UNSUPPORTED when openat2 or mount_setattr is missing.
 */
enum error_code dp_check_kernel_support(void);

/** Create the standard character devices required in the mounted rootfs. */
enum error_code dp_create_standard_devices(int root);

/** Create and verify the standard compatibility links below mounted /dev. */
enum error_code dp_create_standard_device_links(int root);

/** Create configured character, block, and FIFO nodes beneath the rootfs. */
enum error_code dp_create_devices(int root,
                                  const struct device_settings *devices,
                                  size_t count);

/** Hide and protect existing paths after configured mounts are in place. */
struct dp_mount_result dp_apply_path_rules(int root, char *const *masked,
                                           size_t masked_count,
                                           char *const *readonly,
                                           size_t readonly_count);

/**
 * Combine requested bind-remount flags with the flags already on the mount.
 * A bind remount replaces all flags, so restrictions such as nosuid, nodev,
 * noexec, read-only, and the access-time mode are kept unless the request
 * names its own access-time mode.
 */
unsigned long dp_merge_bind_flags(unsigned long requested,
                                  unsigned long source);

/**
 * Make the rootfs its own private mount so that it can be pivoted into and
 * remounted read-only without affecting the host. Returns a descriptor for the
 * new mount.
 */
struct dp_fd_result dp_isolate_root(int root, const char *path);

/** Remount only the rootfs mount read-only, leaving configured mounts as is. */
struct dp_mount_result dp_remount_root_readonly(int root);

/**
 * Validate namespaced sysctl keys and values for the given namespace set.
 * Only net.*, fs.mqueue.*, and the System V IPC keys are accepted.
 */
enum error_code dp_validate_sysctls(char *const *names, char *const *values,
                                    size_t count, unsigned namespaces);

/**
 * Write sysctls through the rootfs's own /proc/sys, which must be mounted.
 * Resolution is confined beneath root and refuses symlinks.
 */
enum error_code dp_apply_sysctls(int root, char *const *names,
                                 char *const *values, size_t count);

/** Return clone flags required while creating a namespaced child. */
int dp_namespace_clone_flags(unsigned namespaces);

/** Create, bind, protect, and listen on a Unix socket. */
struct dp_socket_result dp_socket_listen(struct dp_socket_options options);

/** Connect to an existing Unix socket. */
struct dp_socket_result dp_socket_connect(struct dp_socket_options options);

/** Accept one connection using the listener's descriptor policy. */
struct dp_socket_result dp_socket_accept(struct dp_socket listener);

/** Change whether socket operations return immediately when not ready. */
struct dp_socket_result dp_socket_set_nonblocking(struct dp_socket socket,
                                                  bool enabled);

/** Read once from a Unix socket. */
struct dp_socket_io dp_socket_read(struct dp_socket socket, void *data,
                                   size_t capacity);

/** Write once to a Unix socket. */
struct dp_socket_io dp_socket_write(struct dp_socket socket, const void *data,
                                    size_t size);

/** Transfer a named open descriptor over a connected Unix socket. */
enum error_code dp_socket_send_fd(struct dp_socket socket, int descriptor,
                                  const char *name);

/** Receive an open descriptor from a connected Unix socket. */
struct dp_descriptor_result dp_socket_receive_fd(struct dp_socket socket);

/** Close a socket and remove its owned filesystem path. */
enum error_code dp_socket_close(struct dp_socket socket);

/** Create a close-on-exec PTY master and slave pair. */
struct dp_terminal_pair {
  int master;
  int slave;
  enum error_code error;
};

/** Create a PTY master and slave pair. */
struct dp_terminal_pair dp_open_terminal(void);

/** Close one PTY descriptor. */
enum error_code dp_close_terminal(int descriptor);

#endif /* YAOCI_DP_H */
