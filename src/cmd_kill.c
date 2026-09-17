#include "cmd_support.h"
#include "state.h"
#include "yaoci/process.h"

int cmd_kill(const struct global_options *global,
                 const struct kill_options *options) {
  struct state_session session =
      open_state(global->root, options->container_id);
  enum error_code error = session.error;

  if (error)
    return fail_command("kill", error);
  if (session.state.status == CONTAINER_STOPPED)
    error = ERROR_PROCESS_NOT_FOUND;
  else if (options->all)
    error = signal_processes(session.state.process, session.state.cgroup,
                             options->signal);
  else
    error = signal_process(session.state.process, options->signal);
  close_state(&session);
  return error ? fail_command("kill", error) : 0;
}
