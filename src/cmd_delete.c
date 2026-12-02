#include <signal.h>

#include "cgroup.h"
#include "cmd_support.h"
#include "hooks.h"
#include "output.h"
#include "yaoci/oci_config.h"
#include "state.h"
#include "yaoci/process.h"

/** Run poststop hooks from the bundle; failures are reported, not fatal. */
static void run_poststop_hooks(const struct container_state *state) {
  oci_config *config = NULL;
  enum error_code error = load_config(state->bundle, &config);
  struct hooks_settings hooks;

  /* Deleting must work even when the bundle is already gone. */
  if (error) {
    print_command_error("delete poststop hooks", error);
    return;
  }
  hooks = config_hooks(config);
  error = run_hook_list(&hooks.stages[HOOK_POSTSTOP], state->id, state->bundle,
                        "stopped", state->process.id);
  if (error)
    print_command_error("delete poststop hook", error);
  free_config(config);
}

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
  /* Without a cgroup or PID namespace, descendants could outlive init. */
  if (!error && session.state.status == CONTAINER_RUNNING &&
      !session.state.cgroup.owned)
    error = verify_cleanup_provable(session.state.process);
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
  if (!error)
    run_poststop_hooks(&session.state);
  close_state(&session);
  return error ? fail_command("delete", error) : 0;
}
