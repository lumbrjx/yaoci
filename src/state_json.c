#include <stdio.h>
#include <string.h>

#include "state_json.h"

/** Copy text into bounded state-owned storage. */
static enum error_code copy_text(char *destination, size_t capacity,
                                 const char *source) {
  int length;

  if (source == NULL)
    return ERROR_STATE_INVALID;
  length = snprintf(destination, capacity, "%s", source);
  return length < 0 || (size_t)length >= capacity ? ERROR_STATE_INVALID
                                                  : ERROR_NONE;
}

/** Convert a lifecycle status to its persisted spelling. */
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

/** Convert a cgroup manager to its persisted spelling. */
static const char *cgroup_manager_name(enum cgroup_manager manager) {
  if (manager == CGROUP_MANAGER_FILESYSTEM)
    return "filesystem";
  if (manager == CGROUP_MANAGER_SYSTEMD)
    return "systemd";
  return NULL;
}

/** Parse a persisted lifecycle status. */
static enum error_code parse_status(const char *name,
                                    enum container_status *status) {
  if (strcmp(name, "created") == 0)
    *status = CONTAINER_CREATED;
  else if (strcmp(name, "running") == 0)
    *status = CONTAINER_RUNNING;
  else if (strcmp(name, "stopped") == 0)
    *status = CONTAINER_STOPPED;
  else
    return ERROR_STATE_INVALID;
  return ERROR_NONE;
}

struct state_encoding encode_state(const struct container_state *state) {
  struct state_encoding result = {NULL, ERROR_NONE};
  const char *status = status_name(state->status);

  if (status == NULL) {
    result.error = ERROR_STATE_INVALID;
    return result;
  }
  result.json = json_object_new_object();
  if (result.json == NULL) {
    result.error = ERROR_MEMORY;
    return result;
  }
  json_object_object_add(result.json, "id", json_object_new_string(state->id));
  json_object_object_add(result.json, "status", json_object_new_string(status));
  json_object_object_add(result.json, "pid",
                         json_object_new_int64(state->process.id));
  json_object_object_add(result.json, "pidStartTime",
                         json_object_new_uint64(state->process.started_at));
  json_object_object_add(result.json, "executionChannel",
                         json_object_new_int(state->execution_channel));
  if (state->bundle[0] != '\0')
    json_object_object_add(result.json, "bundle",
                           json_object_new_string(state->bundle));
  if (state->cgroup.path[0] != '\0') {
    const char *manager = cgroup_manager_name(state->cgroup.manager);

    if (manager == NULL) {
      json_object_put(result.json);
      result.json = NULL;
      result.error = ERROR_STATE_INVALID;
      return result;
    }
    json_object_object_add(result.json, "cgroupPath",
                           json_object_new_string(state->cgroup.path));
    json_object_object_add(result.json, "cgroupManager",
                           json_object_new_string(manager));
    json_object_object_add(result.json, "cgroupOwned",
                           json_object_new_boolean(state->cgroup.owned));
    if (state->cgroup.unit[0] != '\0')
      json_object_object_add(result.json, "cgroupUnit",
                             json_object_new_string(state->cgroup.unit));
  }
  return result;
}

/** Decode the identity and lifecycle fields. */
static enum error_code decode_header(json_object *json,
                                     const char *container_id,
                                     struct container_state *state) {
  json_object *value;
  enum error_code error;

  if (!json_object_object_get_ex(json, "id", &value) ||
      !json_object_is_type(value, json_type_string) ||
      strcmp(json_object_get_string(value), container_id) != 0)
    return ERROR_STATE_INVALID;
  error = copy_text(state->id, sizeof(state->id), container_id);
  if (error)
    return error;
  if (!json_object_object_get_ex(json, "status", &value) ||
      !json_object_is_type(value, json_type_string))
    return ERROR_STATE_INVALID;
  return parse_status(json_object_get_string(value), &state->status);
}

/** Decode the persistent process identity. */
static enum error_code decode_process(json_object *json,
                                      struct container_state *state) {
  json_object *value;

  if (!json_object_object_get_ex(json, "pid", &value) ||
      !json_object_is_type(value, json_type_int))
    return ERROR_STATE_INVALID;
  state->process.id = json_object_get_int64(value);
  if (state->process.id <= 0)
    return ERROR_STATE_INVALID;
  if (!json_object_object_get_ex(json, "pidStartTime", &value) ||
      !json_object_is_type(value, json_type_int))
    return ERROR_STATE_INVALID;
  state->process.started_at = json_object_get_uint64(value);
  if (!json_object_object_get_ex(json, "executionChannel", &value) ||
      !json_object_is_type(value, json_type_int))
    return ERROR_STATE_INVALID;
  state->execution_channel = json_object_get_int(value);
  if (state->execution_channel < 0)
    return ERROR_STATE_INVALID;
  return ERROR_NONE;
}

/** Decode the optional bundle path. */
static enum error_code decode_bundle(json_object *json,
                                     struct container_state *state) {
  json_object *value;

  if (!json_object_object_get_ex(json, "bundle", &value))
    return ERROR_NONE;
  if (!json_object_is_type(value, json_type_string))
    return ERROR_STATE_INVALID;
  return copy_text(state->bundle, sizeof(state->bundle),
                   json_object_get_string(value));
}

/** Decode optional cgroup ownership used by DELETE and later KILL --all. */
static enum error_code decode_cgroup(json_object *json,
                                     struct container_state *state) {
  json_object *path;
  json_object *manager;
  json_object *owned;
  const char *manager_name;
  enum error_code error;

  if (!json_object_object_get_ex(json, "cgroupPath", &path))
    return ERROR_NONE;
  if (!json_object_is_type(path, json_type_string) ||
      json_object_get_string(path)[0] == '\0' ||
      !json_object_object_get_ex(json, "cgroupManager", &manager) ||
      !json_object_is_type(manager, json_type_string) ||
      !json_object_object_get_ex(json, "cgroupOwned", &owned) ||
      !json_object_is_type(owned, json_type_boolean))
    return ERROR_STATE_INVALID;
  error = copy_text(state->cgroup.path, sizeof(state->cgroup.path),
                    json_object_get_string(path));
  if (error)
    return error;
  manager_name = json_object_get_string(manager);
  if (strcmp(manager_name, "filesystem") == 0)
    state->cgroup.manager = CGROUP_MANAGER_FILESYSTEM;
  else if (strcmp(manager_name, "systemd") == 0)
    state->cgroup.manager = CGROUP_MANAGER_SYSTEMD;
  else
    return ERROR_STATE_INVALID;
  state->cgroup.owned = json_object_get_boolean(owned);
  if (state->cgroup.manager == CGROUP_MANAGER_SYSTEMD) {
    json_object *unit;

    if (!json_object_object_get_ex(json, "cgroupUnit", &unit) ||
        !json_object_is_type(unit, json_type_string) ||
        json_object_get_string(unit)[0] == '\0')
      return ERROR_STATE_INVALID;
    return copy_text(state->cgroup.unit, sizeof(state->cgroup.unit),
                     json_object_get_string(unit));
  }
  return ERROR_NONE;
}

enum error_code decode_state(json_object *json, const char *container_id,
                             struct container_state *state) {
  enum error_code error;

  if (!json_object_is_type(json, json_type_object))
    return ERROR_STATE_INVALID;
  error = decode_header(json, container_id, state);
  if (!error)
    error = decode_process(json, state);
  if (!error)
    error = decode_bundle(json, state);
  if (!error)
    error = decode_cgroup(json, state);
  return error;
}
