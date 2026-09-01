#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "state.h"

/** Return whether id is safe as one state-directory component. */
static bool valid_id(const char *id) {
  const unsigned char *character;

  if (id == NULL || *id == '\0')
    return false;
  for (character = (const unsigned char *)id; *character != '\0'; character++) {
    if (!isalnum(*character) && *character != '.' && *character != '_' &&
        *character != '-')
      return false;
  }
  return true;
}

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

/** Build a state path below the configured store root. */
static enum error_code make_state_path(const char *root, const char *id,
                                       const char *suffix,
                                       char path[PATH_MAX]) {
  int length;

  if (root == NULL || !valid_id(id))
    return ERROR_STATE_ID;
  length = snprintf(path, PATH_MAX, "%s/%s%s", root, id, suffix);
  return length < 0 || length >= PATH_MAX ? ERROR_STATE_ID : ERROR_NONE;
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

/** Parse an OCI lifecycle status. */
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

/** Write an entire buffer while retrying interrupted writes. */
static enum error_code write_all(int descriptor, const char *data,
                                 size_t length) {
  size_t written = 0;

  while (written < length) {
    ssize_t result = write(descriptor, data + written, length - written);
    if (result == -1 && errno == EINTR)
      continue;
    if (result <= 0)
      return ERROR_STATE_WRITE;
    written += result;
  }
  return ERROR_NONE;
}

/** Close and unlink an incomplete temporary state file. */
static enum error_code discard_temp_file(int descriptor, const char *path,
                                         enum error_code error) {
  close(descriptor);
  unlink(path);
  return error;
}

/** Replace a file only after its complete new contents are durable. */
static enum error_code save_file(const char *path, const char *contents) {
  char temporary[PATH_MAX];
  int descriptor;
  int length;

  length = snprintf(temporary, sizeof(temporary), "%s.tmp.XXXXXX", path);
  if (length < 0 || length >= PATH_MAX)
    return ERROR_STATE_WRITE;
  descriptor = mkstemp(temporary);
  if (descriptor == -1)
    return ERROR_STATE_WRITE;
  if (fchmod(descriptor, 0600) == -1)
    return discard_temp_file(descriptor, temporary, ERROR_STATE_WRITE);
  if (write_all(descriptor, contents, strlen(contents)))
    return discard_temp_file(descriptor, temporary, ERROR_STATE_WRITE);
  if (fsync(descriptor) == -1)
    return discard_temp_file(descriptor, temporary, ERROR_STATE_WRITE);
  if (close(descriptor) == -1) {
    unlink(temporary);
    return ERROR_STATE_WRITE;
  }
  if (rename(temporary, path) == -1) {
    unlink(temporary);
    return ERROR_STATE_WRITE;
  }
  return ERROR_NONE;
}

/** Build the private persisted JSON representation of state. */
static json_object *encode_state(const struct container_state *state) {
  json_object *json;

  json = json_object_new_object();
  if (json == NULL)
    return NULL;
  json_object_object_add(json, "id", json_object_new_string(state->id));
  json_object_object_add(json, "status",
                         json_object_new_string(status_name(state->status)));
  json_object_object_add(json, "pid",
                         json_object_new_int64(state->process.id));
  json_object_object_add(json, "pidStartTime",
                         json_object_new_uint64(state->process.started_at));
  if (state->bundle[0] != '\0')
    json_object_object_add(json, "bundle",
                           json_object_new_string(state->bundle));
  return json;
}

/** Serialize and atomically persist one state record. */
static enum error_code save_state_file(const char *root,
                                       const struct container_state *state) {
  json_object *json;
  const char *contents;
  char path[PATH_MAX];
  enum error_code error;

  if (status_name(state->status) == NULL)
    return ERROR_STATE_INVALID;
  error = make_state_path(root, state->id, "/state.json", path);
  if (error)
    return error;
  json = encode_state(state);
  if (json == NULL)
    return ERROR_MEMORY;
  contents = json_object_to_json_string_ext(json, JSON_C_TO_STRING_PRETTY);
  error = contents == NULL ? ERROR_MEMORY : save_file(path, contents);
  json_object_put(json);
  return error;
}

/** Decode the identity and lifecycle fields from JSON. */
static enum error_code read_state_header(json_object *json, const char *id,
                                         struct container_state *state) {
  json_object *value;
  enum error_code error;

  if (!json_object_object_get_ex(json, "id", &value) ||
      !json_object_is_type(value, json_type_string) ||
      strcmp(json_object_get_string(value), id) != 0)
    return ERROR_STATE_INVALID;
  error = copy_text(state->id, sizeof(state->id), id);
  if (error)
    return error;
  if (!json_object_object_get_ex(json, "status", &value) ||
      !json_object_is_type(value, json_type_string))
    return ERROR_STATE_INVALID;
  return parse_status(json_object_get_string(value), &state->status);
}

/** Decode the persistent process identity from JSON. */
static enum error_code read_process_id(json_object *json,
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
  return ERROR_NONE;
}

/** Decode the optional bundle path from JSON. */
static enum error_code read_bundle(json_object *json,
                                   struct container_state *state) {
  json_object *value;

  if (!json_object_object_get_ex(json, "bundle", &value))
    return ERROR_NONE;
  if (!json_object_is_type(value, json_type_string))
    return ERROR_STATE_INVALID;
  return copy_text(state->bundle, sizeof(state->bundle),
                   json_object_get_string(value));
}

enum error_code init_state(struct container_state *state,
                           const char *container_id, const char *bundle,
                           struct process_identity process) {
  enum error_code error;

  if (state == NULL)
    return ERROR_INVALID_ARGUMENT;
  memset(state, 0, sizeof(*state));
  error = copy_text(state->id, sizeof(state->id), container_id);
  if (error)
    return error;
  error = copy_text(state->bundle, sizeof(state->bundle), bundle);
  if (error)
    return error;
  state->process = process;
  state->status = CONTAINER_CREATED;
  return ERROR_NONE;
}

enum error_code add_state(const char *root,
                          const struct container_state *state) {
  char directory[PATH_MAX];
  enum error_code error;

  if (root == NULL || state == NULL)
    return ERROR_INVALID_ARGUMENT;
  error = make_state_path(root, state->id, "", directory);
  if (error)
    return error;
  if (mkdir(root, 0700) == -1 && errno != EEXIST)
    return ERROR_STATE_WRITE;
  if (mkdir(directory, 0700) == -1)
    return errno == EEXIST ? ERROR_STATE_EXISTS : ERROR_STATE_WRITE;
  error = save_state_file(root, state);
  if (error)
    rmdir(directory);
  return error;
}

enum error_code load_state(const char *root, const char *container_id,
                           struct container_state *state) {
  json_object *json;
  char path[PATH_MAX];
  enum error_code error;

  if (state == NULL)
    return ERROR_INVALID_ARGUMENT;
  memset(state, 0, sizeof(*state));
  error = make_state_path(root, container_id, "/state.json", path);
  if (error)
    return error;
  errno = 0;
  json = json_object_from_file(path);
  if (json == NULL)
    return errno == ENOENT ? ERROR_STATE_NOT_FOUND : ERROR_STATE_READ;
  if (!json_object_is_type(json, json_type_object)) {
    error = ERROR_STATE_INVALID;
    goto done;
  }
  error = read_state_header(json, container_id, state);
  if (error)
    goto done;
  error = read_process_id(json, state);
  if (error)
    goto done;
  error = read_bundle(json, state);

done:
  json_object_put(json);
  return error;
}

enum error_code save_state(const char *root,
                           const struct container_state *state) {
  if (root == NULL || state == NULL)
    return ERROR_INVALID_ARGUMENT;
  return save_state_file(root, state);
}

enum error_code remove_state(const char *root, const char *container_id) {
  char directory[PATH_MAX];
  char path[PATH_MAX];
  enum error_code error;

  error = make_state_path(root, container_id, "", directory);
  if (error)
    return error;
  error = make_state_path(root, container_id, "/state.json", path);
  if (error)
    return error;
  if (unlink(path) == -1)
    return errno == ENOENT ? ERROR_STATE_NOT_FOUND : ERROR_STATE_REMOVE;
  return rmdir(directory) == 0 ? ERROR_NONE : ERROR_STATE_REMOVE;
}

bool sync_state(struct container_state *state,
                enum process_status process_status) {
  if (state == NULL || state->status == CONTAINER_STOPPED ||
      process_status == PROCESS_ALIVE)
    return false;
  state->status = CONTAINER_STOPPED;
  return true;
}
