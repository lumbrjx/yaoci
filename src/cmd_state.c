#include "cmd_support.h"
#include "output.h"

int cmd_state(const struct global_options *global,
                  const struct state_options *options) {
  struct state_session session =
      open_state(global->root, options->container_id);
  enum error_code error = session.error;

  if (!error)
    error = print_state(&session.state);
  close_state(&session);
  return error ? fail_command("state", error) : 0;
}
