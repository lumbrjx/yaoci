#include <limits.h>

#include "command.h"
#include "logging.h"
#include "ops.h"
#include "yaoci/oci_config.h"

/** Terminate a partially created container and report its primary error. */
static int cancel_create(struct process_identity process,
                         enum error_code error) {
  enum error_code cleanup_error = terminate_process(process);

  if (cleanup_error)
    log_command_error("create cleanup", cleanup_error);
  return fail_command("create", error);
}

/** Create a stopped process from a validated bundle configuration. */
static struct process_result create_bundle_process(const char *bundle) {
  struct process_result result = {0};
  struct process_request request;
  struct process_settings settings;
  char rootfs[PATH_MAX];
  oci_config *config = NULL;
  enum error_code error = load_config(bundle, &config);

  if (error) {
    result.error = error;
    return result;
  }
  error = capture_config(config);
  if (error)
    log_command_error("debug capture", error);
  error = validate_config(config);
  if (!error)
    error = resolve_rootfs(bundle, config, rootfs);
  if (!error) {
    settings = config_process(config);
    request = (struct process_request){settings, rootfs};
    result = create_process(request);
  } else {
    result.error = error;
  }
  free_config(config);
  return result;
}

int create_command(const struct global_options *global,
                   const struct create_options *options) {
  struct process_result created = create_bundle_process(options->bundle);
  struct container_state state;
  enum error_code error;

  if (created.error)
    return fail_command("create", created.error);
  error = init_state(&state, options->container_id, options->bundle,
                     created.process);
  if (!error)
    error = add_state(global->root, &state);
  return error ? cancel_create(created.process, error) : 0;
}
