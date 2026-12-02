#include <limits.h>

#include "cgroup.h"
#include "cmd_support.h"
#include "logging.h"
#include "output.h"
#include "state.h"
#include "yaoci/dp.h"
#include "yaoci/oci_config.h"
#include "yaoci/process.h"

/** Terminate a partially created container and report its primary error. */
static int cancel_create(struct process_identity process,
                         struct cgroup_identity cgroup,
                         struct dp_pid_file *pid_file,
                         enum error_code error) {
  enum error_code cleanup_error = dp_discard_pid_file(pid_file);

  if (cleanup_error)
    print_command_error("create PID cleanup", cleanup_error);
  cleanup_error = terminate_process(process);
  if (cleanup_error)
    print_command_error("create cleanup", cleanup_error);
  cleanup_error = remove_cgroup(cgroup);
  if (cleanup_error)
    print_command_error("create cgroup cleanup", cleanup_error);
  return fail_command("create", error);
}

/** Remove state persisted by a CREATE whose final publication failed. */
static enum error_code remove_created_state(const char *root,
                                            const char *container_id) {
  struct state_session session = open_state(root, container_id);
  enum error_code error = session.error;

  if (!error)
    error = delete_state(&session);
  close_state(&session);
  return error;
}

/** Deliver a terminal master to the requested console socket. */
static enum error_code deliver_terminal(int *master, const char *path) {
  struct dp_socket_result connection;
  enum error_code error;

  if (*master < 0)
    return ERROR_NONE;
  if (path == NULL) {
    dp_close_terminal(*master);
    *master = -1;
    return ERROR_INVALID_ARGUMENT;
  }
  connection = dp_socket_connect((struct dp_socket_options){.path = path});
  if (connection.error) {
    dp_close_terminal(*master);
    *master = -1;
    return connection.error;
  }
  error = dp_socket_send_fd(connection.socket, *master, "console");
  if (dp_socket_close(connection.socket) && !error)
    error = ERROR_SOCKET_CLOSE;
  if (dp_close_terminal(*master) && !error)
    error = ERROR_TERMINAL_CLOSE;
  *master = -1;
  return error;
}

/** Deliver a stable container process descriptor to the requested socket. */
static enum error_code deliver_process_descriptor(
    struct process_identity process, const char *path) {
  struct dp_fd_result pidfd;
  struct dp_socket_result connection;
  enum error_code error;

  if (path == NULL)
    return ERROR_NONE;
  pidfd = dp_open_pidfd(process.id);
  if (pidfd.error)
    return pidfd.error;
  connection = dp_socket_connect((struct dp_socket_options){.path = path});
  if (connection.error) {
    dp_close(pidfd.descriptor);
    return connection.error;
  }
  error = dp_socket_send_fd(connection.socket, pidfd.descriptor, "init");
  if (dp_socket_close(connection.socket) && !error)
    error = ERROR_SOCKET_CLOSE;
  if (dp_close(pidfd.descriptor) && !error)
    error = ERROR_PROCESS_CLEANUP;
  return error;
}

/** Create a stopped process from a validated bundle configuration. */
static struct process_result create_bundle_process(const char *bundle,
                                                   const char *id,
                                                   unsigned preserve_fds,
                                                   bool no_pivot, bool rootless,
                                                   enum cgroup_manager manager) {
  struct process_result result = {0};
  struct process_request request;
  struct process_settings settings;
  char rootfs[PATH_MAX];
  oci_config *config = NULL;
  enum error_code error = load_config(bundle, &config);

  if (error) {
    result.error = error;
    return result;
  }
  error = capture_config(config);
  if (error)
    print_command_error("debug capture", error);
  error = validate_config(config);
  if (!error)
    error = validate_cgroup_config(config, manager);
  if (!error)
    error = resolve_rootfs(bundle, config, rootfs);
  if (!error) {
    settings = config_process(config);
    request = (struct process_request){.settings = settings,
                                       .cgroup = config_cgroup(config, manager),
                                       .rootfs = rootfs,
                                       .preserve_fds = preserve_fds,
                                       .no_pivot = no_pivot,
                                       .rootless = rootless,
                                       .id = id,
                                       .bundle = bundle};
    request.cgroup.rootless = rootless;
    result = create_process(request);
  } else {
    result.error = error;
  }
  free_config(config);
  return result;
}

int cmd_create(const struct global_options *global,
                   const struct create_options *options) {
  enum cgroup_manager manager = global->systemd_cgroup
                                    ? CGROUP_MANAGER_SYSTEMD
                                    : CGROUP_MANAGER_FILESYSTEM;
  struct dp_path_result bundle = dp_canonical_path(options->bundle);
  struct process_result created = {0};
  struct dp_pid_file pid_file = {0};
  struct container_state state;
  enum error_code error;
  bool state_saved = false;

  if (bundle.error)
    return fail_command("create", bundle.error);
  created = create_bundle_process(bundle.path, options->container_id,
                                  options->preserve_fds, options->no_pivot,
                                  rootless_enabled(global), manager);
  if (created.error)
    return fail_command_detail("create", created.error, created.detail);
  error = deliver_terminal(&created.terminal_master,
                           options->console_socket);
  if (!error)
    error = deliver_process_descriptor(created.process,
                                       options->pidfd_socket);
  if (error)
    return cancel_create(created.process, created.cgroup, &pid_file, error);
  if (options->pid_file != NULL) {
    pid_file = dp_prepare_pid_file(options->pid_file, created.process.id);
    error = pid_file.error;
  }
  if (error)
    return cancel_create(created.process, created.cgroup, &pid_file, error);
  error = init_state(&state, options->container_id, bundle.path,
                     created.process, created.cgroup,
                     created.execution_channel);
  if (!error) {
    error = add_state(global->root, &state);
    state_saved = !error;
  }
  if (!error && options->pid_file != NULL)
    error = dp_commit_pid_file(&pid_file);
  if (error && state_saved) {
    enum error_code cleanup =
        remove_created_state(global->root, options->container_id);

    if (cleanup)
      print_command_error("create state cleanup", cleanup);
  }
  return error ? cancel_create(created.process, created.cgroup, &pid_file,
                               error)
               : 0;
}
