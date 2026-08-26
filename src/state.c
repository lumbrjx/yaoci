#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "state.h"

static bool valid_container_id(const char *id) {
  const unsigned char *character = (const unsigned char *)id;

  if (id == NULL || id[0] == '\0')
    return false;
  for (; *character != '\0'; character++) {
    if (!isalnum(*character) && *character != '.' && *character != '_' &&
        *character != '-') {
      return false;
    }
  }
  return true;
}

static int state_directory_path(const char *root, const char *id,
                                char path[PATH_MAX]) {
  int length;

  if (root == NULL || root[0] == '\0' || !valid_container_id(id)) {
    errno = EINVAL;
    return -1;
  }
  length = snprintf(path, PATH_MAX, "%s/%s", root, id);
  if (length < 0 || length >= PATH_MAX) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return 0;
}

static int state_file_path(const char *root, const char *id,
                           char path[PATH_MAX]) {
  int length;

  if (root == NULL || root[0] == '\0' || !valid_container_id(id)) {
    errno = EINVAL;
    return -1;
  }
  length = snprintf(path, PATH_MAX, "%s/%s/state.json", root, id);
  if (length < 0 || length >= PATH_MAX) {
    errno = ENAMETOOLONG;
    return -1;
  }
  return 0;
}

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

static int parse_status(const char *name, enum container_status *status) {
  if (strcmp(name, "created") == 0) {
    *status = CONTAINER_CREATED;
  } else if (strcmp(name, "running") == 0) {
    *status = CONTAINER_RUNNING;
  } else if (strcmp(name, "stopped") == 0) {
    *status = CONTAINER_STOPPED;
  } else {
    errno = EINVAL;
    return -1;
  }
  return 0;
}

static int write_all(int fd, const char *data, size_t length) {
  size_t written = 0;

  while (written < length) {
    ssize_t result = write(fd, data + written, length - written);
    if (result < 0)
      return -1;
    written += (size_t)result;
  }
  return 0;
}

static int write_temporary_state_file(const char *path, const char *contents) {
  char temporary_path[PATH_MAX];
  int fd;
  int temporary_length;

  temporary_length =
      snprintf(temporary_path, sizeof(temporary_path), "%s.tmp.XXXXXX", path);
  if (temporary_length < 0 || temporary_length >= (int)sizeof(temporary_path)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  fd = mkstemp(temporary_path);
  if (fd == -1) return -1;
  if (fchmod(fd, 0600) == -1 ||
      write_all(fd, contents, strlen(contents)) == -1 || fsync(fd) == -1) {
    int saved_errno = errno;
    close(fd);
    unlink(temporary_path);
    errno = saved_errno;
    return -1;
  }
  if (close(fd) == -1) {
    int saved_errno = errno;
    unlink(temporary_path);
    errno = saved_errno;
    return -1;
  }
  if (rename(temporary_path, path) == -1) {
    int saved_errno = errno;
    unlink(temporary_path);
    errno = saved_errno;
    return -1;
  }
  return 0;
}

static int write_state_file(const char *path,
                            const struct container_state *state) {
  json_object *json;
  const char *contents;
  int result;

  json = json_object_new_object();
  if (json == NULL)
    return -1;
  json_object_object_add(json, "id", json_object_new_string(state->id));
  json_object_object_add(json, "status",
                         json_object_new_string(status_name(state->status)));
  json_object_object_add(json, "pid", json_object_new_int64(state->pid));
  json_object_object_add(json, "pidStartTime",
                         json_object_new_uint64(state->pid_start_time));
  if (state->bundle != NULL) {
    json_object_object_add(json, "bundle",
                           json_object_new_string(state->bundle));
  }
  contents = json_object_to_json_string_ext(json, JSON_C_TO_STRING_PRETTY);
  result = write_temporary_state_file(path, contents);
  json_object_put(json);
  return result;
}

void container_state_init(struct container_state *state) {
  if (state != NULL)
    memset(state, 0, sizeof(*state));
}

void container_state_reset(struct container_state *state) {
  if (state == NULL)
    return;
  free(state->id);
  free(state->bundle);
  container_state_init(state);
}

int container_state_create(const char *root,
                           const struct container_state *state) {
  char directory[PATH_MAX];
  char path[PATH_MAX];
  int result;

  if (state == NULL || state->id == NULL ||
      status_name(state->status) == NULL) {
    errno = EINVAL;
    return -1;
  }
  if (state_directory_path(root, state->id, directory) != 0)
    return -1;
  if (mkdir(root, 0700) == -1 && errno != EEXIST) {
    return -1;
  }
  if (mkdir(directory, 0700) == -1) {
    return -1;
  }
  if (state_file_path(root, state->id, path) != 0) {
    rmdir(directory);
    return -1;
  }
  result = write_state_file(path, state);
  if (result != 0)
    rmdir(directory);
  return result;
}

int container_state_write(const char *root,
                          const struct container_state *state) {
  char path[PATH_MAX];

  if (state == NULL || state->id == NULL ||
      status_name(state->status) == NULL) {
    errno = EINVAL;
    return -1;
  }
  if (state_file_path(root, state->id, path) != 0)
    return -1;
  return write_state_file(path, state);
}

static int state_load_error(json_object *json, struct container_state *state,
                            int error) {
  container_state_reset(state);
  json_object_put(json);
  errno = error;
  return -1;
}

int container_state_load(const char *root, const char *id,
                         struct container_state *state) {
  json_object *json;
  json_object *value;
  char path[PATH_MAX];
  const char *status;

  if (state == NULL || !valid_container_id(id)) {
    errno = EINVAL;
    return -1;
  }
  if (state_file_path(root, id, path) != 0)
    return -1;
  json = json_object_from_file(path);
  if (json == NULL || !json_object_is_type(json, json_type_object)) {
    if (json != NULL)
      json_object_put(json);
    errno = EINVAL;
    return -1;
  }

  container_state_reset(state);
  if (!json_object_object_get_ex(json, "id", &value) ||
      !json_object_is_type(value, json_type_string) ||
      strcmp(json_object_get_string(value), id) != 0 ||
      !json_object_object_get_ex(json, "status", &value) ||
      !json_object_is_type(value, json_type_string)) {
    return state_load_error(json, state, EINVAL);
  }
  status = json_object_get_string(value);
  state->id = strdup(id);
  if (state->id == NULL)
    return state_load_error(json, state, ENOMEM);
  if (parse_status(status, &state->status) != 0)
    return state_load_error(json, state, EINVAL);
  if (!json_object_object_get_ex(json, "pid", &value) ||
      !json_object_is_type(value, json_type_int)) {
    return state_load_error(json, state, EINVAL);
  }
  state->pid = (pid_t)json_object_get_int64(value);
  if (!json_object_object_get_ex(json, "pidStartTime", &value) ||
      !json_object_is_type(value, json_type_int)) {
    return state_load_error(json, state, EINVAL);
  }
  state->pid_start_time = json_object_get_uint64(value);
  if (json_object_object_get_ex(json, "bundle", &value)) {
    if (!json_object_is_type(value, json_type_string))
      return state_load_error(json, state, EINVAL);
    state->bundle = strdup(json_object_get_string(value));
    if (state->bundle == NULL)
      return state_load_error(json, state, ENOMEM);
  }
  json_object_put(json);
  return 0;
}

int container_state_delete(const char *root, const char *id) {
  char directory[PATH_MAX];
  char path[PATH_MAX];
  int result;

  if (state_directory_path(root, id, directory) != 0)
    return -1;
  if (state_file_path(root, id, path) != 0)
    return -1;
  result = unlink(path);
  if (result == 0)
    result = rmdir(directory);
  return result;
}

static int process_start_time(pid_t pid, unsigned long long *start_time,
                              bool *zombie) {
  char path[64];
  char buffer[4096];
  char *field;
  FILE *stream;
  int index;

  snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);
  stream = fopen(path, "r");
  if (stream == NULL)
    return -1;
  if (fgets(buffer, sizeof(buffer), stream) == NULL) {
    fclose(stream);
    return -1;
  }
  fclose(stream);
  field = strrchr(buffer, ')');
  if (field == NULL || field[1] != ' ') {
    errno = EINVAL;
    return -1;
  }
  field += 2;
  *zombie = field[0] == 'Z';
  for (index = 3; index <= 22; index++) {
    char *end;
    while (*field == ' ')
      field++;
    if (*field == '\0') {
      errno = EINVAL;
      return -1;
    }
    if (index == 22) {
      errno = 0;
      *start_time = strtoull(field, &end, 10);
      if (errno != 0 || end == field)
        return -1;
      return 0;
    }
    while (*field != '\0' && *field != ' ')
      field++;
  }
  errno = EINVAL;
  return -1;
}

int container_state_reconcile(struct container_state *state, bool *changed) {
  unsigned long long start_time;
  bool zombie;

  if (state == NULL || changed == NULL) {
    errno = EINVAL;
    return -1;
  }
  *changed = false;
  if (state->status == CONTAINER_STOPPED)
    return 0;
  if (state->pid <= 0 || kill(state->pid, 0) == -1) {
    if (state->pid > 0 && errno != ESRCH && errno != EPERM)
      return -1;
    state->status = CONTAINER_STOPPED;
    *changed = true;
    return 0;
  }
  if (process_start_time(state->pid, &start_time, &zombie) == -1) {
    if (errno == ENOENT) {
      state->status = CONTAINER_STOPPED;
      *changed = true;
      return 0;
    }
    return -1;
  }
  if (zombie || start_time != state->pid_start_time) {
    state->status = CONTAINER_STOPPED;
    *changed = true;
  }
  return 0;
}
