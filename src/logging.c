#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "logging.h"
#include "yaoci/dp.h"

static const char *debug_capture_path;

/** Describe one complete borrowed string for data-plane output. */
static struct dp_text text(const char *value) {
  return (struct dp_text){value, strlen(value)};
}

/** Redirect runtime diagnostics to path when requested. */
enum error_code configure_runtime_log(const char *path) {
  if (path == NULL || path[0] == '\0')
    return ERROR_NONE;
  return dp_redirect_errors(path) ? ERROR_LOG_CONFIGURE : ERROR_NONE;
}

/** Append one indexed invocation argument without allocating memory. */
static enum error_code append_argument(const char *path, int index,
                                       const char *argument) {
  char number[32];
  struct dp_text record[5];
  int length;

  if (argument == NULL)
    return ERROR_CONFIG_CAPTURE;
  length = snprintf(number, sizeof(number), "%d", index);
  if (length < 0 || (size_t)length >= sizeof(number))
    return ERROR_CONFIG_CAPTURE;
  record[0] = text("  argv[");
  record[1] = (struct dp_text){number, (size_t)length};
  record[2] = text("]: ");
  record[3] = text(argument);
  record[4] = text("\n");
  return dp_append_text(path, record, sizeof(record) / sizeof(record[0]));
}

/** Validate invocation arguments before creating a partial capture record. */
static bool valid_arguments(int argc, char *argv[]) {
  int index;

  if (argc < 0 || (argc != 0 && argv == NULL))
    return false;
  for (index = 0; index < argc; index++) {
    if (argv[index] == NULL)
      return false;
  }
  return true;
}

/** Record the invocation and retain the configured capture path. */
enum error_code configure_debug_capture(const char *path, int argc,
                                        char *argv[]) {
  struct dp_text heading = text("yaoci invocation:\n");
  enum error_code error;
  int index;

  if (path == NULL || path[0] == '\0')
    return ERROR_NONE;
  if (!valid_arguments(argc, argv))
    return ERROR_INVALID_ARGUMENT;
  error = dp_append_text(path, &heading, 1);
  for (index = 0; !error && index < argc; index++)
    error = append_argument(path, index, argv[index]);
  if (error)
    return ERROR_DEBUG_CAPTURE;
  debug_capture_path = path;
  return ERROR_NONE;
}

enum error_code capture_config(const oci_config *config) {
  enum error_code error;
  char *json;
  struct dp_text record[3];

  if (debug_capture_path == NULL)
    return ERROR_NONE;
  error = make_config_json(config, &json);
  if (error)
    return error;
  record[0] = text("OCI configuration:\n");
  record[1] = text(json);
  record[2] = text("\n");
  error = dp_append_text(debug_capture_path, record, 3);
  free_config_json(json);
  return error ? ERROR_CONFIG_CAPTURE : ERROR_NONE;
}
