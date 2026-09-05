#include "cmd_support.h"
#include "ops.h"

int cmd_kill(const struct global_options *global,
                 const struct kill_options *options) {
  struct container_state state;
  enum error_code error =
      reconcile_container(global, options->container_id, &state);

  if (error)
    return fail_command("kill", error);
  if (state.status == CONTAINER_STOPPED)
    return fail_command("kill", ERROR_PROCESS_NOT_FOUND);
  error = signal_process(state.process, options->signal);
  return error ? fail_command("kill", error) : 0;
}
