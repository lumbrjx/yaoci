#include "cmd_support.h"
#include "hooks.h"
#include "yaoci/dp.h"
#include "yaoci/oci_config.h"
#include "output.h"
#include "state.h"
#include "yaoci/process.h"

/** Stop a failed start and synchronize its final lifecycle state. */
static int cancel_start(struct state_session *session, enum error_code error) {
  /* Take the reason first: the cleanup below must not disturb it. */
  struct error_detail detail = dp_take_failure(error);
  enum error_code cleanup = terminate_process(session->state.process);
  enum error_code saved = ERROR_NONE;

  if (cleanup)
    print_command_error("start cleanup", cleanup);
  else
    saved = mark_state_stopped(session);
  if (saved)
    print_command_error("start state", saved);
  close_state(session);
  return fail_command_detail("start", error, detail);
}

int cmd_start(const struct global_options *global,
                  const struct start_options *options) {
  struct state_session session =
      open_state(global->root, options->container_id);
  enum error_code error = session.error;
  struct hooks_settings hooks;
  oci_config *config = NULL;

  if (error)
    return fail_command("start", error);
  if (session.state.status != CONTAINER_CREATED) {
    close_state(&session);
    return fail_command("start", ERROR_CONTAINER_NOT_CREATED);
  }
  /* The bundle's hooks decide how long START may wait for the exec. */
  error = load_config(session.state.bundle, &config);
  if (error)
    return cancel_start(&session, error);
  hooks = config_hooks(config);
  error = start_process_within(
      session.state.process, session.state.execution_channel,
      5000U + hook_list_budget_ms(&hooks.stages[HOOK_START_CONTAINER]));
  if (!error)
    error = mark_state_running(&session);
  if (error) {
    free_config(config);
    return cancel_start(&session, error);
  }
  /* A failing poststart hook is reported but the container keeps running. */
  error = run_hook_list(&hooks.stages[HOOK_POSTSTART], session.state.id,
                        session.state.bundle, "running",
                        session.state.process.id);
  if (error)
    print_command_error("start poststart hook", error);
  free_config(config);
  close_state(&session);
  return 0;
}
