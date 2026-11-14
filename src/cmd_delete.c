#include <signal.h>

#include "cgroup.h"
#include "cmd_support.h"
#include "state.h"
#include "yaoci/process.h"

int cmd_delete(const struct global_options *global,
                   const struct delete_options *options) {
  struct state_session session =
      open_state(global->root, options->container_id);
  enum error_code error = session.error;

  if (error)
    return fail_command("delete", error);
  /* A created, never-started container may be deleted without --force. */
  if (session.state.status == CONTAINER_RUNNING && !options->force)
    error = ERROR_CONTAINER_RUNNING;
  if (!error && session.state.cgroup.owned) {
    error = signal_cgroup(session.state.cgroup, SIGKILL);
    if (error == ERROR_CGROUP_OPEN)
      error = ERROR_NONE;
  }
  if (!error && session.state.status != CONTAINER_STOPPED)
    error = terminate_process(session.state.process);
  if (!error)
    error = remove_cgroup(session.state.cgroup);
  if (!error)
    error = delete_state(&session);
  close_state(&session);
  return error ? fail_command("delete", error) : 0;
}
