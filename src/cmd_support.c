#include "cmd_support.h"

#include "logging.h"
#include "ops.h"

int fail_command(const char *command, enum error_code error) {
  log_command_error(command, error);
  return 125;
}

enum error_code reconcile_container(const struct global_options *global,
                                    const char *container_id,
                                    struct container_state *state) {
  struct process_check check;
  enum error_code error = load_state(global->root, container_id, state);

  if (error || state->status == CONTAINER_STOPPED)
    return error;
  check = check_process(state->process);
  if (check.error)
    return check.error;
  if (!sync_state(state, check.status))
    return ERROR_NONE;
  return save_state(global->root, state);
}
