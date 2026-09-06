#include <limits.h>

#include "cmd_support.h"
#include "logging.h"
#include "output.h"
#include "state.h"
#include "yaoci/dp.h"
#include "yaoci/oci_config.h"
#include "yaoci/process.h"

/** Terminate a partially created container and report its primary error. */
static int cancel_create(struct process_identity process,
                         enum error_code error) {
  enum error_code cleanup_error = terminate_process(process);

  if (cleanup_error)
    print_command_error("create cleanup", cleanup_error);
  return fail_command("create", error);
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
  error = dp_socket_send_fd(connection.socket, *master);
  if (dp_socket_close(connection.socket) && !error)
    error = ERROR_SOCKET_CLOSE;
  if (dp_close_terminal(*master) && !error)
    error = ERROR_TERMINAL_CLOSE;
  *master = -1;
  return error;
}

/** Create a stopped process from a validated bundle configuration. */
static struct process_result create_bundle_process(const char *bundle) {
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
    error = resolve_rootfs(bundle, config, rootfs);
  if (!error) {
    settings = config_process(config);
    request = (struct process_request){settings, rootfs};
    result = create_process(request);
  } else {
    result.error = error;
  }
  free_config(config);
  return result;
}

int cmd_create(const struct global_options *global,
                   const struct create_options *options) {
  struct process_result created = create_bundle_process(options->bundle);
  struct container_state state;
  enum error_code error;

  if (created.error)
    return fail_command("create", created.error);
  error = deliver_terminal(&created.terminal_master,
                           options->console_socket);
  if (error)
    return cancel_create(created.process, error);
  error = init_state(&state, options->container_id, options->bundle,
                     created.process, created.execution_channel);
  if (!error)
    error = add_state(global->root, &state);
  return error ? cancel_create(created.process, error) : 0;
}
