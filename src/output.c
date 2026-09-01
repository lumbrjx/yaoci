#include <json-c/json.h>
#include <stdio.h>

#include "output.h"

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
  int result;

  if (state == NULL)
    return ERROR_INVALID_ARGUMENT;
  json = build_state_output(state);
  if (json == NULL)
    return ERROR_MEMORY;
  contents = json_object_to_json_string_ext(json, JSON_C_TO_STRING_PRETTY);
  result = contents == NULL ? EOF : puts(contents);
  json_object_put(json);
  return result == EOF ? ERROR_OUTPUT : ERROR_NONE;
}
