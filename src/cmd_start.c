#include "cmd_support.h"
#include "logging.h"
#include "ops.h"

/** Stop a failed start and synchronize its final lifecycle state. */
static int cancel_start(const struct global_options *global,
                        struct container_state *state,
                        enum error_code error) {
  enum error_code cleanup = terminate_process(state->process);
  enum error_code saved = ERROR_NONE;

  if (cleanup)
    log_command_error("start cleanup", cleanup);
  else {
    state->status = CONTAINER_STOPPED;
    saved = save_state(global->root, state);
  }
  if (saved)
    log_command_error("start state", saved);
  return fail_command("start", error);
}

int cmd_start(const struct global_options *global,
                  const struct start_options *options) {
  struct container_state state;
  enum error_code error =
      reconcile_container(global, options->container_id, &state);

  if (error)
    return fail_command("start", error);
  if (state.status != CONTAINER_CREATED)
    return fail_command("start", ERROR_CONTAINER_NOT_CREATED);
  error = start_process(state.process, state.execution_channel);
  if (error)
    return cancel_start(global, &state, error);
  state.status = CONTAINER_RUNNING;
  error = save_state(global->root, &state);
  return error ? cancel_start(global, &state, error) : 0;
}
