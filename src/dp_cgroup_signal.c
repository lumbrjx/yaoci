#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/pidfd.h>
#include <unistd.h>

#include "yaoci/dp.h"

#define CGROUP_SIGNAL_DEPTH_MAX 64U

/** One open directory and its unread children in an iterative walk. */
struct signal_frame {
  struct dp_cgroup cgroup;
  DIR *children;
};

/** Signal one member only while it still belongs to this cgroup. */
static enum error_code signal_member(struct dp_cgroup cgroup, pid_t process,
                                     int signal) {
  struct dp_fd_result handle;
  enum error_code error;

  if (process == getpid())
    return ERROR_CGROUP_SIGNAL;
  handle = dp_open_pidfd(process);
  if (handle.error == ERROR_PROCESS_NOT_FOUND)
    return ERROR_NONE;
  if (handle.error)
    return ERROR_CGROUP_SIGNAL;
  error = dp_cgroup_has_process(cgroup, process);
  if (error == ERROR_NONE && pidfd_send_signal(handle.descriptor, signal, NULL,
                                                0) == -1 &&
      errno != ESRCH)
    error = ERROR_CGROUP_SIGNAL;
  if (error == ERROR_CGROUP_MEMBERSHIP)
    error = ERROR_NONE;
  if (close(handle.descriptor) == -1 && !error)
    error = ERROR_CGROUP_SIGNAL;
  return error == ERROR_CGROUP_VERIFY ? ERROR_CGROUP_SIGNAL : error;
}

/** Read direct members without allocating a list of process IDs. */
static enum error_code signal_members(struct dp_cgroup cgroup, int signal) {
  char line[32];
  FILE *stream;
  enum error_code error = ERROR_NONE;
  int descriptor;

  descriptor = openat(cgroup.directory, "cgroup.procs",
                      O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor == -1)
    return ERROR_CGROUP_SIGNAL;
  stream = fdopen(descriptor, "r");
  if (stream == NULL) {
    close(descriptor);
    return ERROR_CGROUP_SIGNAL;
  }
  while (fgets(line, sizeof(line), stream) != NULL) {
    char *end;
    long value;

    errno = 0;
    value = strtol(line, &end, 10);
    if (errno != 0 || value <= 0 || value > INT_MAX || *end != '\n') {
      error = ERROR_CGROUP_SIGNAL;
      break;
    }
    error = signal_member(cgroup, (pid_t)value, signal);
    if (error)
      break;
  }
  if (ferror(stream))
    error = ERROR_CGROUP_SIGNAL;
  if (fclose(stream) == EOF && !error)
    error = ERROR_CGROUP_SIGNAL;
  return error;
}

/** Open a directory stream while retaining its cgroup descriptor. */
static enum error_code open_frame(struct dp_cgroup cgroup,
                                  struct signal_frame *frame) {
  int copy;

  copy = fcntl(cgroup.directory, F_DUPFD_CLOEXEC, 0);
  if (copy == -1)
    return ERROR_CGROUP_SIGNAL;
  frame->children = fdopendir(copy);
  if (frame->children == NULL) {
    close(copy);
    return ERROR_CGROUP_SIGNAL;
  }
  frame->cgroup = cgroup;
  return ERROR_NONE;
}

/** Release one completed or abandoned directory frame. */
static enum error_code close_frame(struct signal_frame *frame) {
  enum error_code error = ERROR_NONE;

  if (closedir(frame->children) == -1)
    error = ERROR_CGROUP_SIGNAL;
  if (close(frame->cgroup.directory) == -1)
    error = ERROR_CGROUP_SIGNAL;
  return error;
}

/** Walk child cgroups with bounded stack storage and no recursive calls. */
static enum error_code signal_subtree(struct dp_cgroup root, int signal) {
  struct signal_frame frames[CGROUP_SIGNAL_DEPTH_MAX];
  size_t count = 0;
  enum error_code error;

  error = open_frame(root, &frames[0]);
  if (error) {
    dp_cgroup_close(root);
    return error;
  }
  count = 1;
  while (count > 0 && !error) {
    struct signal_frame *current = &frames[count - 1];
    struct dirent *entry;
    struct dp_cgroup child;

    errno = 0;
    entry = readdir(current->children);
    if (entry == NULL) {
      if (errno != 0)
        error = ERROR_CGROUP_SIGNAL;
      else
        error = signal_members(current->cgroup, signal);
      if (close_frame(current) && !error)
        error = ERROR_CGROUP_SIGNAL;
      count--;
      continue;
    }
    if (entry->d_name[0] == '.' &&
        (entry->d_name[1] == '\0' ||
         (entry->d_name[1] == '.' && entry->d_name[2] == '\0')))
      continue;
    if (entry->d_type != DT_DIR && entry->d_type != DT_UNKNOWN)
      continue;
    if (count == CGROUP_SIGNAL_DEPTH_MAX) {
      error = ERROR_CGROUP_SIGNAL;
      break;
    }
    child.directory = openat(current->cgroup.directory, entry->d_name,
                             O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (child.directory == -1) {
      if (errno == ENOENT || errno == ENOTDIR || errno == ELOOP)
        continue;
      error = ERROR_CGROUP_SIGNAL;
      break;
    }
    error = open_frame(child, &frames[count]);
    if (error)
      dp_cgroup_close(child);
    else
      count++;
  }
  while (count > 0) {
    close_frame(&frames[count - 1]);
    count--;
  }
  return error;
}

/** Use the kernel's whole-subtree kill when the control file exists. */
static enum error_code kill_subtree(struct dp_cgroup cgroup, bool *handled) {
  int descriptor = openat(cgroup.directory, "cgroup.kill",
                          O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
  enum error_code error = ERROR_NONE;

  *handled = false;
  if (descriptor == -1)
    return errno == ENOENT || errno == EOPNOTSUPP ? ERROR_NONE
                                                   : ERROR_CGROUP_SIGNAL;
  *handled = true;
  if (write(descriptor, "1", 1) != 1)
    error = ERROR_CGROUP_SIGNAL;
  if (close(descriptor) == -1 && !error)
    error = ERROR_CGROUP_SIGNAL;
  return error;
}

enum error_code dp_cgroup_signal_tree(const char *root, const char *path,
                                      int signal) {
  struct dp_cgroup cgroup;
  enum error_code error;
  bool handled = false;

  if (signal <= 0)
    return ERROR_INVALID_ARGUMENT;
  cgroup = dp_cgroup_open(root, path);
  if (cgroup.error)
    return cgroup.error;
  error = signal == SIGKILL ? kill_subtree(cgroup, &handled) : ERROR_NONE;
  if (!error && !handled)
    return signal_subtree(cgroup, signal);
  dp_cgroup_close(cgroup);
  return error;
}
