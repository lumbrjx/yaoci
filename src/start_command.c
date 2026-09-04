#include "command.h"
#include "logging.h"
#include "ops.h"

/** Undo a started process while preserving the state-write error. */
static int rollback_start(struct process_identity process,
                          enum error_code error) {
  enum error_code cleanup = terminate_process(process);

  if (cleanup)
    log_command_error("start cleanup", cleanup);
  return fail_command("start", error);
}

int start_command(const struct global_options *global,
                  const struct start_options *options) {
  struct container_state state;
  enum error_code error =
      reconcile_container(global, options->container_id, &state);

  if (error)
    return fail_command("start", error);
  if (state.status != CONTAINER_CREATED)
    return fail_command("start", ERROR_CONTAINER_NOT_CREATED);
  error = start_process(state.process);
  if (error)
    return fail_command("start", error);
  state.status = CONTAINER_RUNNING;
  error = save_state(global->root, &state);
  return error ? rollback_start(state.process, error) : 0;
}
