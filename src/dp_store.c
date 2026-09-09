#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "yaoci/dp.h"

#define STORE_LOCK_ATTEMPTS 501U
#define STORE_LOCK_TIMEOUT_MS 5000U
#define STORE_LOCK_PAUSE_MS 10

struct lock_request {
  int descriptor;
};

struct root_ancestor {
  int descriptor;
  size_t path_length;
  enum error_code error;
};

/** Return whether a name is exactly one safe directory component. */
static bool valid_name(const char *name) {
  return name != NULL && *name != '\0' && strcmp(name, ".") != 0 &&
         strcmp(name, "..") != 0 && strchr(name, '/') == NULL &&
         strlen(name) <= DP_STORE_NAME_MAX;
}

/** Open or create one child directory without following symbolic links. */
static struct dp_fd_result open_root_component(int parent, const char *name) {
  int descriptor;

  if (mkdirat(parent, name, 0700) == -1 && errno != EEXIST)
    return (struct dp_fd_result){-1, ERROR_STATE_WRITE};
  descriptor =
      openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  return descriptor < 0 ? (struct dp_fd_result){-1, ERROR_STATE_WRITE}
                        : (struct dp_fd_result){descriptor, ERROR_NONE};
}

/** Return the length of a path after removing its final component. */
static size_t parent_path_length(const char *path, size_t length) {
  while (length > 0 && path[length - 1] != '/')
    length--;
  while (length > 1 && path[length - 1] == '/')
    length--;
  return length;
}

/** Open the longest existing parent of a state root path. */
static struct root_ancestor open_root_ancestor(const char *path) {
  struct root_ancestor result = {-1, 0, ERROR_NONE};
  char candidate[PATH_MAX];
  size_t length = strlen(path);

  if (length >= sizeof(candidate))
    return (struct root_ancestor){-1, 0, ERROR_STATE_WRITE};
  memcpy(candidate, path, length + 1);
  while (length > 1 && candidate[length - 1] == '/')
    candidate[--length] = '\0';
  length = parent_path_length(candidate, length);
  while (length > 0) {
    candidate[length] = '\0';
    result.descriptor =
        open(candidate, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (result.descriptor >= 0) {
      result.path_length = length;
      return result;
    }
    if (errno != ENOENT)
      return (struct root_ancestor){-1, 0, ERROR_STATE_WRITE};
    length = parent_path_length(candidate, length);
  }
  result.descriptor =
      open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (result.descriptor < 0)
    result.error = ERROR_STATE_WRITE;
  return result;
}

/** Read one safe path component and advance the caller's cursor. */
static enum error_code next_root_component(const char **cursor,
                                           char component[NAME_MAX + 1]) {
  size_t length = 0;

  while (**cursor == '/')
    (*cursor)++;
  while ((*cursor)[length] != '\0' && (*cursor)[length] != '/')
    length++;
  if (length > NAME_MAX)
    return ERROR_STATE_WRITE;
  memcpy(component, *cursor, length);
  component[length] = '\0';
  *cursor += length;
  if (strcmp(component, "..") == 0)
    return ERROR_STATE_WRITE;
  return ERROR_NONE;
}

/** Securely create and open every component of a state root path. */
static struct dp_fd_result create_root(const char *path) {
  struct dp_fd_result opened;
  struct root_ancestor ancestor;
  const char *cursor;
  char component[NAME_MAX + 1];

  opened.descriptor =
      open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  opened.error = ERROR_NONE;
  if (opened.descriptor >= 0)
    return opened;
  if (errno != ENOENT)
    return (struct dp_fd_result){-1, ERROR_STATE_WRITE};
  ancestor = open_root_ancestor(path);
  if (ancestor.error)
    return (struct dp_fd_result){-1, ancestor.error};
  opened.descriptor = ancestor.descriptor;
  cursor = path + ancestor.path_length;
  while (*cursor != '\0') {
    struct dp_fd_result next;

    opened.error = next_root_component(&cursor, component);
    if (opened.error)
      break;
    if (component[0] == '\0' || strcmp(component, ".") == 0)
      continue;
    next = open_root_component(opened.descriptor, component);
    if (next.error) {
      opened.error = next.error;
      break;
    }
    close(opened.descriptor);
    opened.descriptor = next.descriptor;
  }
  if (opened.error) {
    close(opened.descriptor);
    opened.descriptor = -1;
  }
  return opened;
}

/** Open the state root, creating a secure directory chain when requested. */
static struct dp_fd_result open_root(const char *path, bool create) {
  int descriptor;

  if (path == NULL || path[0] == '\0')
    return (struct dp_fd_result){-1, ERROR_INVALID_ARGUMENT};
  if (create)
    return create_root(path);
  descriptor = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor >= 0)
    return (struct dp_fd_result){descriptor, ERROR_NONE};
  return (struct dp_fd_result){-1, errno == ENOENT ? ERROR_STATE_NOT_FOUND
                                                   : ERROR_STATE_READ};
}

/** Create a new store directory or require an existing one. */
static enum error_code prepare_directory(int root, const char *name,
                                         bool create) {
  if (!create)
    return ERROR_NONE;
  if (mkdirat(root, name, 0700) == 0) {
    if (fsync(root) == 0)
      return ERROR_NONE;
    unlinkat(root, name, AT_REMOVEDIR);
    return ERROR_STATE_WRITE;
  }
  return errno == EEXIST ? ERROR_STATE_EXISTS : ERROR_STATE_WRITE;
}

/** Attempt a non-blocking lock after a short delay when it is busy. */
static struct dp_attempt lock_attempt(void *context) {
  struct lock_request *request = context;

  if (flock(request->descriptor, LOCK_EX | LOCK_NB) == 0)
    return (struct dp_attempt){ERROR_NONE, false};
  if (errno == EWOULDBLOCK || errno == EAGAIN) {
    poll(NULL, 0, STORE_LOCK_PAUSE_MS);
    return (struct dp_attempt){ERROR_STATE_LOCK, true};
  }
  return (struct dp_attempt){ERROR_STATE_LOCK, errno == EINTR};
}

/** Open and exclusively lock a store directory. */
static struct dp_fd_result lock_directory(int root, const char *name,
                                          bool create) {
  int descriptor =
      openat(root, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  struct lock_request request;
  enum error_code error;

  if (descriptor == -1)
    return (struct dp_fd_result){-1, errno == ENOENT ? ERROR_STATE_NOT_FOUND
                                                     : ERROR_STATE_READ};
  request.descriptor = descriptor;
  error = dp_run(lock_attempt, &request,
                 (struct dp_policy){STORE_LOCK_ATTEMPTS,
                                    STORE_LOCK_TIMEOUT_MS});
  if (!error)
    return (struct dp_fd_result){descriptor, ERROR_NONE};
  close(descriptor);
  if (create)
    unlinkat(root, name, AT_REMOVEDIR);
  return (struct dp_fd_result){-1, error};
}

struct dp_store dp_store_open(const char *root, const char *name, bool create) {
  struct dp_store store = {.root = -1, .directory = -1};
  struct dp_fd_result opened;

  if (!valid_name(name)) {
    store.error = ERROR_STATE_ID;
    return store;
  }
  opened = open_root(root, create);
  if (opened.error) {
    store.error = opened.error;
    return store;
  }
  store.root = opened.descriptor;
  store.error = prepare_directory(store.root, name, create);
  if (!store.error) {
    opened = lock_directory(store.root, name, create);
    store.directory = opened.descriptor;
    store.error = opened.error;
  }
  if (store.error) {
    close(store.root);
    store.root = -1;
    return store;
  }
  memcpy(store.name, name, strlen(name) + 1);
  return store;
}

struct dp_fd_result dp_store_read(struct dp_store store, const char *name) {
  struct stat metadata;
  int descriptor;

  if (store.directory < 0 || !valid_name(name))
    return (struct dp_fd_result){-1, ERROR_INVALID_ARGUMENT};
  descriptor = openat(store.directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor == -1)
    return (struct dp_fd_result){-1, errno == ENOENT ? ERROR_STATE_NOT_FOUND
                                                     : ERROR_STATE_READ};
  if (fstat(descriptor, &metadata) == -1 || !S_ISREG(metadata.st_mode)) {
    close(descriptor);
    return (struct dp_fd_result){-1, ERROR_STATE_READ};
  }
  return (struct dp_fd_result){descriptor, ERROR_NONE};
}

/** Open a unique temporary file inside a locked store. */
static struct dp_fd_result open_temporary(struct dp_store store,
                                          char name[64]) {
  unsigned attempt;

  for (attempt = 0; attempt < 10; attempt++) {
    int length = snprintf(name, 64, ".state.%ld.%u.tmp", (long)getpid(),
                          attempt);
    int descriptor;

    if (length < 0 || length >= 64)
      return (struct dp_fd_result){-1, ERROR_STATE_WRITE};
    descriptor = openat(store.directory, name,
                        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                        0600);
    if (descriptor >= 0)
      return (struct dp_fd_result){descriptor, ERROR_NONE};
    if (errno != EEXIST)
      break;
  }
  return (struct dp_fd_result){-1, ERROR_STATE_WRITE};
}

/** Close and remove an incomplete temporary file. */
static enum error_code discard_temporary(struct dp_store store,
                                         int descriptor, const char *name) {
  close(descriptor);
  unlinkat(store.directory, name, 0);
  return ERROR_STATE_WRITE;
}

enum error_code dp_store_replace(struct dp_store store, const char *name,
                                 const void *data, size_t size) {
  struct dp_fd_result temporary;
  struct dp_fd_io written;
  char temporary_name[64];

  if (store.directory < 0 || !valid_name(name) ||
      (data == NULL && size != 0))
    return ERROR_INVALID_ARGUMENT;
  temporary = open_temporary(store, temporary_name);
  if (temporary.error)
    return temporary.error;
  written = dp_write(temporary.descriptor, data, size);
  if (written.error || written.size != size ||
      fsync(temporary.descriptor) == -1)
    return discard_temporary(store, temporary.descriptor, temporary_name);
  if (close(temporary.descriptor) == -1) {
    unlinkat(store.directory, temporary_name, 0);
    return ERROR_STATE_WRITE;
  }
  if (renameat(store.directory, temporary_name, store.directory, name) == -1) {
    unlinkat(store.directory, temporary_name, 0);
    return ERROR_STATE_WRITE;
  }
  return fsync(store.directory) == 0 ? ERROR_NONE : ERROR_STATE_WRITE;
}

enum error_code dp_store_remove(struct dp_store store, const char *name) {
  bool missing = false;

  if (store.root < 0 || store.directory < 0 || !valid_name(name))
    return ERROR_INVALID_ARGUMENT;
  if (unlinkat(store.directory, name, 0) == -1) {
    if (errno != ENOENT)
      return ERROR_STATE_REMOVE;
    missing = true;
  }
  if (fsync(store.directory) == -1 ||
      unlinkat(store.root, store.name, AT_REMOVEDIR) == -1 ||
      fsync(store.root) == -1)
    return ERROR_STATE_REMOVE;
  return missing ? ERROR_STATE_NOT_FOUND : ERROR_NONE;
}

void dp_store_close(struct dp_store store) {
  if (store.directory >= 0)
    close(store.directory);
  if (store.root >= 0)
    close(store.root);
}
