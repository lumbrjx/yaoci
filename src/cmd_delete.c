#include "cmd_support.h"
#include "ops.h"

int cmd_delete(const struct global_options *global,
                   const struct delete_options *options) {
  struct container_state state;
  enum error_code error =
      reconcile_container(global, options->container_id, &state);

  if (error)
    return fail_command("delete", error);
  if (state.status != CONTAINER_STOPPED && !options->force)
    return fail_command("delete", ERROR_CONTAINER_RUNNING);
  if (state.status != CONTAINER_STOPPED)
    error = terminate_process(state.process);
  if (!error)
    error = remove_state(global->root, options->container_id);
  return error ? fail_command("delete", error) : 0;
}
