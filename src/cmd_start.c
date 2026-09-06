#include "cmd_support.h"
#include "output.h"
#include "state.h"
#include "yaoci/process.h"

/** Stop a failed start and synchronize its final lifecycle state. */
static int cancel_start(struct state_session *session, enum error_code error) {
  enum error_code cleanup = terminate_process(session->state.process);
  enum error_code saved = ERROR_NONE;

  if (cleanup)
    print_command_error("start cleanup", cleanup);
  else
    saved = mark_state_stopped(session);
  if (saved)
    print_command_error("start state", saved);
  close_state(session);
  return fail_command("start", error);
}

int cmd_start(const struct global_options *global,
                  const struct start_options *options) {
  struct state_session session =
      open_state(global->root, options->container_id);
  enum error_code error = session.error;

  if (error)
    return fail_command("start", error);
  if (session.state.status != CONTAINER_CREATED) {
    close_state(&session);
    return fail_command("start", ERROR_CONTAINER_NOT_CREATED);
  }
  error = start_process(session.state.process,
                        session.state.execution_channel);
  if (error)
    return cancel_start(&session, error);
  error = mark_state_running(&session);
  if (error)
    return cancel_start(&session, error);
  close_state(&session);
  return 0;
}
