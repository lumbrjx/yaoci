#include <stdio.h>
#include <json-c/json.h>
#include <string.h>

#include "logging.h"
#include "output.h"
#include "yaoci/dp.h"
#include "yaoci/runtime.h"

/** Describe one complete borrowed string for data-plane output. */
static struct dp_text text(const char *value) {
  return (struct dp_text){value, strlen(value)};
}

enum error_code print_usage(const char *program) {
  struct dp_text message[3];

  if (program == NULL)
    return ERROR_INVALID_ARGUMENT;
  message[0] = text("Usage: ");
  message[1] = text(program);
  message[2] = text(" <command> [options] <container-id>\n"
                    "\nOCI runtime commands:\n"
                    "  create [--bundle PATH] [--pid-file PATH] "
                    "<container-id>\n"
                    "                                            Create a "
                    "container from a bundle.\n"
                    "  start <container-id>                   Start a created "
                    "container.\n"
                    "  state <container-id>                   Write container "
                    "state as JSON.\n"
                    "  kill [--all] <container-id> <signal>   Send a signal to "
                    "a container.\n"
                    "  delete [--force] <container-id>        Delete a stopped "
                    "container.\n"
                    "  version                                Print runtime "
                    "version information.\n");
  return dp_write_text(DP_OUTPUT_STANDARD, message,
                       sizeof(message) / sizeof(message[0]));
}

enum error_code print_version(void) {
  struct dp_text message[] = {text(yaoci_version()), text("\n")};

  return dp_write_text(DP_OUTPUT_STANDARD, message,
                       sizeof(message) / sizeof(message[0]));
}

enum error_code print_error(const char *message) {
  if (message == NULL)
    return ERROR_INVALID_ARGUMENT;
  return log_runtime_error(NULL, message);
}

enum error_code print_command_error(const char *command,
                                    enum error_code error) {
  if (command == NULL)
    return ERROR_INVALID_ARGUMENT;
  return log_runtime_error(command, error_message(error));
}

enum error_code print_command_error_detail(const char *command,
                                           enum error_code error,
                                           struct error_detail detail) {
  char message[768];
  const char *system_message;
  int length;

  if (detail.operation[0] == '\0')
    return print_command_error(command, error);
  system_message = detail.system_errno == 0 ? NULL
                                             : strerror(detail.system_errno);
  if (system_message != NULL)
    length = snprintf(message, sizeof(message), "%s: %s%s%s: %s",
                      error_message(error), detail.operation,
                      detail.subject[0] != '\0' ? " " : "", detail.subject,
                      system_message);
  else
    length = snprintf(message, sizeof(message), "%s: %s%s%s",
                      error_message(error), detail.operation,
                      detail.subject[0] != '\0' ? " " : "", detail.subject);
  if (length < 0 || (size_t)length >= sizeof(message))
    return ERROR_OUTPUT;
  return log_runtime_error(command, message);
}

/** Convert a lifecycle status to its OCI spelling. */
static const char *status_name(enum container_status status) {
  switch (status) {
  case CONTAINER_CREATED:
    return "created";
  case CONTAINER_RUNNING:
    return "running";
  case CONTAINER_STOPPED:
    return "stopped";
  }
  return NULL;
}

/** Build the public state response without persistence-only fields. */
static json_object *build_state_output(const struct container_state *state) {
  json_object *json;

  json = json_object_new_object();
  if (json == NULL)
    return NULL;
  json_object_object_add(json, "ociVersion", json_object_new_string("1.0.2"));
  json_object_object_add(json, "id", json_object_new_string(state->id));
  json_object_object_add(json, "status",
                         json_object_new_string(status_name(state->status)));
  json_object_object_add(json, "pid",
                         json_object_new_int64(state->process.id));
  if (state->bundle[0] != '\0')
    json_object_object_add(json, "bundle",
                           json_object_new_string(state->bundle));
  return json;
}

enum error_code print_state(const struct container_state *state) {
  json_object *json;
  const char *contents;
  struct dp_text output[2];
  enum error_code error;

  if (state == NULL)
    return ERROR_INVALID_ARGUMENT;
  json = build_state_output(state);
  if (json == NULL)
    return ERROR_MEMORY;
  contents = json_object_to_json_string_ext(json, JSON_C_TO_STRING_PRETTY);
  if (contents == NULL) {
    json_object_put(json);
    return ERROR_OUTPUT;
  }
  output[0] = text(contents);
  output[1] = text("\n");
  error = dp_write_text(DP_OUTPUT_STANDARD, output,
                        sizeof(output) / sizeof(output[0]));
  json_object_put(json);
  return error;
}
