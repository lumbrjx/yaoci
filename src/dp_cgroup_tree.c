#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "yaoci/dp.h"

#define CGROUP_TREE_DEPTH_MAX 64U
#define CGROUP_POLL_SLICE_MS 50

/** Read monotonic time in milliseconds. */
static long long now_ms(void) {
  struct timespec now;

  if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    return -1;
  return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/** Report whether cgroup.events says the subtree has no live processes. */
static enum error_code read_populated(int events, bool *populated) {
  char text[256];
  ssize_t length = pread(events, text, sizeof(text) - 1, 0);
  const char *field;

  if (length < 0)
    return ERROR_CGROUP_REMOVE;
  text[length] = '\0';
  field = strstr(text, "populated ");
  if (field == NULL)
    return ERROR_CGROUP_REMOVE;
  *populated = field[10] != '0';
  return ERROR_NONE;
}

enum error_code dp_cgroup_wait_empty(const char *root, const char *path,
                                     unsigned timeout_ms) {
  struct dp_cgroup cgroup = dp_cgroup_open(root, path);
  enum error_code error = ERROR_NONE;
  long long deadline;
  bool populated = true;
  int events;

  if (cgroup.error)
    return cgroup.error == ERROR_CGROUP_OPEN ? ERROR_NONE : cgroup.error;
  events = openat(cgroup.directory, "cgroup.events",
                  O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (events == -1) {
    dp_cgroup_close(cgroup);
    return ERROR_CGROUP_REMOVE;
  }
  deadline = now_ms() + timeout_ms;
  while (!error) {
    long long remaining;
    struct pollfd watch = {.fd = events, .events = POLLPRI};

    error = read_populated(events, &populated);
    if (error || !populated)
      break;
    remaining = deadline - now_ms();
    if (remaining <= 0) {
      error = ERROR_PROCESS_TIMEOUT;
      break;
    }
    if (poll(&watch, 1, remaining < CGROUP_POLL_SLICE_MS
                            ? (int)remaining
                            : CGROUP_POLL_SLICE_MS) == -1 &&
        errno != EINTR)
      error = ERROR_CGROUP_REMOVE;
  }
  if (close(events) == -1 && !error)
    error = ERROR_CGROUP_REMOVE;
  dp_cgroup_close(cgroup);
  return error;
}

/** Return whether a directory entry names a child cgroup. */
static bool child_directory(int directory, const struct dirent *entry) {
  struct stat status;

  if (entry->d_name[0] == '.' &&
      (entry->d_name[1] == '\0' ||
       (entry->d_name[1] == '.' && entry->d_name[2] == '\0')))
    return false;
  if (entry->d_type == DT_DIR)
    return true;
  if (entry->d_type != DT_UNKNOWN)
    return false;
  return fstatat(directory, entry->d_name, &status, AT_SYMLINK_NOFOLLOW) == 0 &&
         S_ISDIR(status.st_mode);
}

/** Find the first child cgroup of an open directory. */
static enum error_code first_child(int directory, char *name, bool *found) {
  struct dirent *entry;
  DIR *stream;
  int copy = fcntl(directory, F_DUPFD_CLOEXEC, 0);

  *found = false;
  if (copy == -1)
    return ERROR_CGROUP_REMOVE;
  stream = fdopendir(copy);
  if (stream == NULL) {
    close(copy);
    return ERROR_CGROUP_REMOVE;
  }
  rewinddir(stream);
  errno = 0;
  while (!*found && (entry = readdir(stream)) != NULL) {
    if (child_directory(directory, entry)) {
      memcpy(name, entry->d_name, strlen(entry->d_name) + 1);
      *found = true;
    }
  }
  if (closedir(stream) == -1 || (!*found && errno != 0))
    return ERROR_CGROUP_REMOVE;
  return ERROR_NONE;
}

/** Remove one deepest empty child cgroup, reporting whether one existed. */
static enum error_code remove_leaf(int root, bool *removed) {
  int directories[CGROUP_TREE_DEPTH_MAX + 1];
  char names[CGROUP_TREE_DEPTH_MAX + 1][NAME_MAX + 1];
  size_t depth = 0;
  enum error_code error = ERROR_NONE;
  bool found = true;

  *removed = false;
  directories[0] = fcntl(root, F_DUPFD_CLOEXEC, 0);
  if (directories[0] == -1)
    return ERROR_CGROUP_REMOVE;
  while (!error && found) {
    error = first_child(directories[depth], names[depth + 1], &found);
    if (error)
      break;
    if (!found) {
      if (depth == 0)
        break;
      if (unlinkat(directories[depth - 1], names[depth], AT_REMOVEDIR) == -1 &&
          errno != ENOENT)
        error = ERROR_CGROUP_REMOVE;
      *removed = !error;
      break;
    }
    if (depth == CGROUP_TREE_DEPTH_MAX) {
      error = ERROR_CGROUP_REMOVE;
      break;
    }
    directories[depth + 1] =
        openat(directories[depth], names[depth + 1],
               O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directories[depth + 1] == -1) {
      if (errno == ENOENT) {
        *removed = true;
        break;
      }
      error = ERROR_CGROUP_REMOVE;
      break;
    }
    depth++;
  }
  for (;; depth--) {
    close(directories[depth]);
    if (depth == 0)
      break;
  }
  return error;
}

enum error_code dp_cgroup_remove_tree(const char *root, const char *path) {
  struct dp_cgroup cgroup = dp_cgroup_open(root, path);
  enum error_code error = ERROR_NONE;
  bool removed = true;

  if (cgroup.error)
    return cgroup.error == ERROR_CGROUP_OPEN ? ERROR_NONE : cgroup.error;
  while (!error && removed)
    error = remove_leaf(cgroup.directory, &removed);
  dp_cgroup_close(cgroup);
  return error ? error : dp_cgroup_remove(root, path);
}
