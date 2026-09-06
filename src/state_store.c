#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include <json-c/json.h>

#include "state_json.h"
#include "state_store.h"
#include "yaoci/dp.h"

#define STATE_FILE "state.json"

/** Return whether an ID is safe as one state-directory component. */
static bool valid_id(const char *id) {
  const unsigned char *character;

  if (id == NULL || *id == '\0' || strcmp(id, ".") == 0 ||
      strcmp(id, "..") == 0)
    return false;
  for (character = (const unsigned char *)id; *character != '\0'; character++) {
    if (!isalnum(*character) && *character != '.' && *character != '_' &&
        *character != '-')
      return false;
  }
  return true;
}

/** Rebuild the data-plane handle represented by a state session. */
static struct dp_store session_store(const struct state_session *session) {
  struct dp_store store = {
      .root = session->root_handle, .directory = session->container_handle};

  if (session->state.id[0] != '\0')
    memcpy(store.name, session->state.id, strlen(session->state.id) + 1);
  return store;
}

enum error_code open_state_store(struct state_session *session,
                                 const char *root, const char *container_id,
                                 bool create) {
  struct dp_store store;
  int length;

  if (session == NULL || !valid_id(container_id))
    return ERROR_STATE_ID;
  store = dp_store_open(root, container_id, create);
  if (store.error)
    return store.error;
  length = snprintf(session->state.id, sizeof(session->state.id), "%s",
                    container_id);
  if (length < 0 || (size_t)length >= sizeof(session->state.id)) {
    dp_store_close(store);
    return ERROR_STATE_ID;
  }
  session->root_handle = store.root;
  session->container_handle = store.directory;
  return ERROR_NONE;
}

enum error_code read_state_store(struct state_session *session,
                                 const char *container_id) {
  struct dp_fd_result file =
      dp_store_read(session_store(session), STATE_FILE);
  json_object *json;
  enum error_code error;

  if (file.error)
    return file.error;
  json = json_object_from_fd(file.descriptor);
  error = dp_close(file.descriptor) ? ERROR_STATE_READ : ERROR_NONE;
  if (json == NULL)
    return ERROR_STATE_READ;
  if (!error)
    error = decode_state(json, container_id, &session->state);
  json_object_put(json);
  return error;
}

enum error_code write_state_store(struct state_session *session) {
  struct state_encoding encoding = encode_state(&session->state);
  const char *contents;
  enum error_code error;

  if (encoding.error)
    return encoding.error;
  contents =
      json_object_to_json_string_ext(encoding.json, JSON_C_TO_STRING_PRETTY);
  error = contents == NULL
              ? ERROR_MEMORY
              : dp_store_replace(session_store(session), STATE_FILE, contents,
                                 strlen(contents));
  json_object_put(encoding.json);
  return error;
}

enum error_code delete_state_store(struct state_session *session) {
  return dp_store_remove(session_store(session), STATE_FILE);
}

void close_state_store(struct state_session *session) {
  if (session == NULL)
    return;
  dp_store_close(session_store(session));
  session->root_handle = -1;
  session->container_handle = -1;
}
