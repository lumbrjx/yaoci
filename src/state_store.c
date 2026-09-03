#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "state.h"
#include "state_json.h"

/** Return whether an ID is safe as one state-directory component. */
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

/** Build a path below the configured state root. */
static enum error_code state_path(const char *root, const char *id,
                                  const char *suffix, char path[PATH_MAX]) {
  int length;

  if (root == NULL || !valid_id(id))
    return ERROR_STATE_ID;
  length = snprintf(path, PATH_MAX, "%s/%s%s", root, id, suffix);
  return length < 0 || length >= PATH_MAX ? ERROR_STATE_ID : ERROR_NONE;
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
    written += (size_t)result;
  }
  return ERROR_NONE;
}

/** Close and unlink an incomplete temporary state file. */
static enum error_code discard_file(int descriptor, const char *path,
                                    enum error_code error) {
  close(descriptor);
  unlink(path);
  return error;
}

/** Atomically replace a file after its contents are durable. */
static enum error_code replace_file(const char *path, const char *contents) {
  char temporary[PATH_MAX];
  int descriptor;
  int length = snprintf(temporary, sizeof(temporary), "%s.tmp.XXXXXX", path);

  if (length < 0 || length >= PATH_MAX)
    return ERROR_STATE_WRITE;
  descriptor = mkstemp(temporary);
  if (descriptor == -1)
    return ERROR_STATE_WRITE;
  if (fchmod(descriptor, 0600) == -1 ||
      write_all(descriptor, contents, strlen(contents)) ||
      fsync(descriptor) == -1)
    return discard_file(descriptor, temporary, ERROR_STATE_WRITE);
  if (close(descriptor) == -1 || rename(temporary, path) == -1) {
    unlink(temporary);
    return ERROR_STATE_WRITE;
  }
  return ERROR_NONE;
}

/** Serialize and atomically persist one state record. */
static enum error_code write_state(const char *root,
                                   const struct container_state *state) {
  struct state_encoding encoding = encode_state(state);
  const char *contents;
  char path[PATH_MAX];
  enum error_code error;

  if (encoding.error)
    return encoding.error;
  error = state_path(root, state->id, "/state.json", path);
  contents =
      json_object_to_json_string_ext(encoding.json, JSON_C_TO_STRING_PRETTY);
  if (!error)
    error = contents == NULL ? ERROR_MEMORY : replace_file(path, contents);
  json_object_put(encoding.json);
  return error;
}

enum error_code add_state(const char *root,
                          const struct container_state *state) {
  char directory[PATH_MAX];
  enum error_code error;

  if (root == NULL || state == NULL)
    return ERROR_INVALID_ARGUMENT;
  error = state_path(root, state->id, "", directory);
  if (error)
    return error;
  if (mkdir(root, 0700) == -1 && errno != EEXIST)
    return ERROR_STATE_WRITE;
  if (mkdir(directory, 0700) == -1)
    return errno == EEXIST ? ERROR_STATE_EXISTS : ERROR_STATE_WRITE;
  error = write_state(root, state);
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
  error = state_path(root, container_id, "/state.json", path);
  if (error)
    return error;
  errno = 0;
  json = json_object_from_file(path);
  if (json == NULL)
    return errno == ENOENT ? ERROR_STATE_NOT_FOUND : ERROR_STATE_READ;
  error = decode_state(json, container_id, state);
  json_object_put(json);
  return error;
}

enum error_code save_state(const char *root,
                           const struct container_state *state) {
  if (root == NULL || state == NULL)
    return ERROR_INVALID_ARGUMENT;
  return write_state(root, state);
}

enum error_code remove_state(const char *root, const char *container_id) {
  char directory[PATH_MAX];
  char path[PATH_MAX];
  enum error_code error = state_path(root, container_id, "", directory);

  if (!error)
    error = state_path(root, container_id, "/state.json", path);
  if (error)
    return error;
  if (unlink(path) == -1)
    return errno == ENOENT ? ERROR_STATE_NOT_FOUND : ERROR_STATE_REMOVE;
  return rmdir(directory) == 0 ? ERROR_NONE : ERROR_STATE_REMOVE;
}
