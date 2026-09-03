#include "command.h"
#include "ops.h"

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
  return error ? fail_command("start", error) : 0;
}
