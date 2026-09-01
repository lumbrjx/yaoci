#include "commands/commands.h"
#include "logging.h"
#include "ops.h"
#include "state.h"
#include "yaoci/oci_config.h"

/** Report a create failure and return the OCI runtime failure status. */
static int create_error(enum error_code error) {
  log_command_error("create", error);
  return 125;
}

/** Roll back a created process while retaining the primary error. */
static int cancel_create(struct process_identity process,
                         enum error_code error) {
  enum error_code cleanup_error = terminate_process(&process);

  if (cleanup_error)
    log_command_error("create cleanup", cleanup_error);
  return create_error(error);
}

/** Create a stopped process from a valid OCI bundle. */
static enum error_code create_bundle_process(
    const char *bundle, struct process_identity *process) {
  oci_config *config = 0;
  enum error_code capture_error;
  enum error_code error;

  error = load_oci_config(bundle, &config);
  if (error)
    return error;
  capture_error = capture_config(config);
  if (capture_error)
    log_command_error("debug capture", capture_error);
  error = validate_oci_config(config);
  if (error) {
    free_oci_config(config);
    return error;
  }
  error = create_process(oci_args(config), process);
  free_oci_config(config);
  return error;
}

int create_command(const struct global_options *global,
                   const struct create_options *options) {
  struct process_identity process;
  struct container_state state;
  enum error_code error;

  error = create_bundle_process(options->bundle, &process);
  if (error)
    return create_error(error);
  error = init_state(&state, options->container_id, options->bundle, process);
  if (error)
    return cancel_create(process, error);
  error = add_state(global->root, &state);
  if (error)
    return cancel_create(process, error);
  return 0;
}
