#include "commands.h"
#include "logging.h"
#include "ops.h"
#include "output.h"
#include "state.h"

/** Return a command failure after reporting its domain error. */
static int command_error(const char *command, enum error_code error) {
  log_command_error(command, error);
  return 125;
}

/** Load state and persist reconciliation against the current process. */
static enum error_code load_synced_state(const struct global_options *global,
                                         const char *container_id,
                                         struct container_state *state) {
  enum process_status process_status;
  enum error_code error;

  error = load_state(global->root, container_id, state);
  if (error)
    return error;
  if (state->status == CONTAINER_STOPPED)
    return ERROR_NONE;
  error = check_process(&state->process, &process_status);
  if (error)
    return error;
  if (!sync_state(state, process_status))
    return ERROR_NONE;
  return save_state(global->root, state);
}

int start_command(const struct global_options *global,
                  const struct start_options *options) {
  struct container_state state;
  enum error_code error;

  error = load_synced_state(global, options->container_id, &state);
  if (error)
    return command_error("start", error);
  if (state.status != CONTAINER_CREATED)
    return command_error("start", ERROR_CONTAINER_NOT_CREATED);
  error = start_process(&state.process);
  if (error)
    return command_error("start", error);
  state.status = CONTAINER_RUNNING;
  error = save_state(global->root, &state);
  if (error)
    return command_error("start", error);
  return 0;
}

int state_command(const struct global_options *global,
                  const struct state_options *options) {
  struct container_state state;
  enum error_code error;

  error = load_synced_state(global, options->container_id, &state);
  if (error)
    return command_error("state", error);
  error = print_state(&state);
  if (error)
    return command_error("state", error);
  return 0;
}

int kill_command(const struct global_options *global,
                 const struct kill_options *options) {
  struct container_state state;
  enum error_code error;

  error = load_synced_state(global, options->container_id, &state);
  if (error)
    return command_error("kill", error);
  if (state.status == CONTAINER_STOPPED)
    return command_error("kill", ERROR_PROCESS_NOT_FOUND);
  error = signal_process(&state.process, options->signal);
  if (error)
    return command_error("kill", error);
  return 0;
}

int delete_command(const struct global_options *global,
                   const struct delete_options *options) {
  struct container_state state;
  enum error_code error;

  error = load_synced_state(global, options->container_id, &state);
  if (error)
    return command_error("delete", error);
  if (state.status != CONTAINER_STOPPED && !options->force)
    return command_error("delete", ERROR_CONTAINER_RUNNING);
  if (state.status != CONTAINER_STOPPED) {
    error = terminate_process(&state.process);
    if (error)
      return command_error("delete", error);
  }
  error = remove_state(global->root, options->container_id);
  if (error)
    return command_error("delete", error);
  return 0;
}
