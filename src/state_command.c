#include "command.h"
#include "output.h"

int state_command(const struct global_options *global,
                  const struct state_options *options) {
  struct container_state state;
  enum error_code error =
      reconcile_container(global, options->container_id, &state);

  if (!error)
    error = print_state(&state);
  return error ? fail_command("state", error) : 0;
}
