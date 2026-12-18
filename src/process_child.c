#include <stdio.h>
#include <string.h>

#include "hooks.h"
#include "process_child.h"
#include "yaoci/dp.h"

/** Convert a mount result into the fixed child-report representation. */
static struct dp_child_report mount_report(struct dp_mount_result mounted) {
  struct dp_child_report report = {.error = mounted.error};

  report.detail.system_errno = mounted.system_errno;
  if (mounted.operation != NULL)
    snprintf(report.detail.operation, sizeof(report.detail.operation), "%s",
             mounted.operation);
  if (mounted.destination != NULL)
    snprintf(report.detail.subject, sizeof(report.detail.subject), "%s",
             mounted.destination);
  return report;
}

/** Report one error code, with the detail its failing step recorded if any. */
static struct dp_child_report child_error(enum error_code error) {
  return (struct dp_child_report){.error = error,
                                  .detail = dp_take_failure(error)};
}

/** Apply configured supplementary groups, GID, and UID. */
static enum error_code apply_user(struct user_settings user) {
  if (!user.configured)
    return ERROR_NONE;
  return dp_set_user(user.uid, user.gid, user.groups, user.group_count);
}

/** Return whether configured mounts replace the rootfs's existing /dev. */
static bool replaces_device_directory(struct process_settings settings) {
  size_t index;

  for (index = 0; index < settings.mount_count; index++) {
    const char *destination = settings.mounts[index].destination;

    if (destination != NULL && strcmp(destination, "/dev") == 0)
      return true;
  }
  return false;
}

/** Apply the filesystem and identity settings required before execution. */
static enum error_code apply_process_settings(
    struct process_settings settings) {
  enum error_code error;

  /* Scheduling and I/O priority may need privileges dropped later. */
  error = dp_apply_scheduler(&settings.scheduler);
  if (error)
    return error;
  error = dp_apply_io_priority(&settings.io_priority);
  if (error)
    return error;
  if (settings.umask_configured) {
    error = dp_set_umask(settings.umask_value);
    if (error)
      return error;
  }
  error = dp_set_limits(settings.limits, settings.limit_count);
  if (error)
    return error;
  error = dp_prepare_capabilities(&settings.capabilities);
  if (error)
    return error;
  error = apply_user(settings.user);
  if (error)
    return error;
  return dp_set_capabilities(&settings.capabilities);
}

/** Tell the parent why this child waits, then learn the host PID from it. */
static enum error_code pause_for_parent(struct creation_files files,
                                        enum dp_pause stage, int64_t *pid) {
  struct dp_child_report paused = {.pause = stage};
  struct dp_fd_io transferred = dp_write(files.errors[1], &paused,
                                         sizeof(paused));

  if (transferred.error || transferred.size != sizeof(paused))
    return ERROR_PROCESS_CREATE;
  transferred = dp_read(files.hook_gate[0], pid, sizeof(*pid));
  if (transferred.error || transferred.size != sizeof(*pid))
    return ERROR_PROCESS_CREATE;
  return ERROR_NONE;
}

/**
 * Pause for the parent's runtime hooks, then run the createContainer hooks
 * inside this child's namespaces.
 */
static enum error_code pause_for_runtime_hooks(
    const struct process_request *request, struct creation_files files,
    int64_t *pid) {
  enum error_code error = pause_for_parent(files, DP_PAUSE_HOOKS, pid);

  if (error)
    return error;
  dp_close(files.hook_gate[0]);
  return run_hook_list(&request->settings.hooks.stages[HOOK_CREATE_CONTAINER],
                       request->id, request->bundle, "creating", *pid);
}

/** Report completed setup and wait until CREATE releases the START gate. */
static enum error_code wait_for_start(struct creation_files files) {
  struct dp_child_report ready = {0};
  char unexpected;
  struct dp_fd_io transferred;
  enum error_code error = dp_close(files.start_gate[1]);

  if (error)
    return error;
  transferred = dp_write(files.errors[1], &ready, sizeof(ready));
  if (transferred.error || transferred.size != sizeof(ready))
    return ERROR_PROCESS_CREATE;
  transferred = dp_read(files.start_gate[0], &unexpected, 1);
  if (dp_close(files.start_gate[0]) && !transferred.error)
    return ERROR_PROCESS_START;
  if (transferred.error || transferred.size != 0)
    return ERROR_PROCESS_START;
  return ERROR_NONE;
}

void run_process_child(struct process_request request,
                       struct creation_files files) {
  struct process_settings settings = request.settings;
  enum dp_root_entry entry = DP_ROOT_CHROOT;
  struct dp_mount_result entered;
  enum error_code error;
  int64_t host_pid = 0;

  dp_close(files.terminal_master);
  dp_close(files.hook_gate[1]);
  /*
   * The OOM score is written first. Once we become the namespace's root our
   * kernel uid changes, the process stops being dumpable, and
   * /proc/self/oom_score_adj is then owned by the host's root and refuses us.
   */
  error = ERROR_NONE;
  if (settings.oom_score_adj_configured)
    error = dp_set_oom_score_adj(settings.oom_score_adj);
  /* The parent writes our ID maps once the user namespace exists. */
  if (!error && (settings.namespaces & DP_NAMESPACE_USER)) {
    error = pause_for_parent(files, DP_PAUSE_USER_MAPS, &host_pid);
    if (!error)
      error = dp_become_namespace_root();
  }
  if (!error)
    error = dp_join_namespaces(settings.joins, settings.join_count);
  if (!error)
    error = dp_enter_namespaces(settings.namespaces);
  if (!error)
    error = dp_set_hostname(settings.hostname);
  if (error)
    dp_abort_child(files.errors[1], child_error(error));
  if (settings.namespaces & DP_NAMESPACE_MOUNT) {
    struct dp_fd_result reopened =
        dp_reopen_root(files.rootfs, request.rootfs);
    struct dp_mount_result mounted;

    if (reopened.error)
      dp_abort_child(files.errors[1], child_error(reopened.error));
    files.rootfs = reopened.descriptor;
    reopened = dp_isolate_root(files.rootfs, request.rootfs);
    if (reopened.error)
      dp_abort_child(files.errors[1], child_error(reopened.error));
    files.rootfs = reopened.descriptor;
    entry = request.no_pivot ? DP_ROOT_MOVE : DP_ROOT_PIVOT;
    mounted = dp_apply_mounts(files.rootfs, settings.mounts,
                              settings.mount_count);
    if (mounted.error)
      dp_abort_child(files.errors[1], mount_report(mounted));
    if (replaces_device_directory(settings)) {
      error = dp_create_standard_devices(files.rootfs);
      if (error)
        dp_abort_child(files.errors[1], child_error(error));
      error = dp_create_standard_device_links(files.rootfs);
      if (error)
        dp_abort_child(files.errors[1], child_error(error));
    }
    error = dp_create_devices(files.rootfs, settings.devices,
                              settings.device_count);
    if (error)
      dp_abort_child(files.errors[1], child_error(error));
    error = dp_apply_sysctls(files.rootfs, settings.sysctl_names,
                             settings.sysctl_values, settings.sysctl_count);
    if (error)
      dp_abort_child(files.errors[1], child_error(error));
    mounted = dp_apply_path_rules(files.rootfs, settings.masked_paths,
                                  settings.masked_path_count,
                                  settings.readonly_paths,
                                  settings.readonly_path_count);
    if (mounted.error)
      dp_abort_child(files.errors[1], mount_report(mounted));
    if (settings.root_readonly) {
      mounted = dp_remount_root_readonly(files.rootfs);
      if (mounted.error)
        dp_abort_child(files.errors[1], mount_report(mounted));
    }
  } else if (settings.device_count != 0) {
    dp_abort_child(files.errors[1], child_error(ERROR_DEVICE_CONFIG));
  }
  if (settings.terminal)
    error = dp_attach_terminal(files.terminal_slave);
  if (error)
    dp_abort_child(files.errors[1], child_error(error));
  if (hooks_need_handoff(&settings.hooks)) {
    error = pause_for_runtime_hooks(&request, files, &host_pid);
    if (error)
      dp_abort_child(files.errors[1], child_error(error));
  }
  entered = dp_enter_root(files.rootfs, settings.directory, entry);
  if (entered.error)
    dp_abort_child(files.errors[1], mount_report(entered));
  error = apply_process_settings(settings);
  if (error)
    dp_abort_child(files.errors[1], child_error(error));
  error = wait_for_start(files);
  if (!error)
    error = run_hook_list(&settings.hooks.stages[HOOK_START_CONTAINER],
                          request.id, request.bundle, "created", host_pid);
  if (!error)
    error = dp_set_no_new_privileges(settings.no_new_privileges);
  if (!error)
    error = dp_apply_seccomp(&settings.seccomp);
  if (!error)
    error = dp_execute(settings.arguments, settings.environment,
                       request.preserve_fds);
  dp_abort_child(files.errors[1], child_error(error));
}
