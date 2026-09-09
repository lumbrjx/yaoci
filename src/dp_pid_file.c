#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "yaoci/dp.h"

#define PID_TEXT_MAX 32
#define PID_TEMP_ATTEMPTS 10U

struct pid_path {
  char directory[PATH_MAX];
  char name[DP_PID_FILE_NAME_MAX + 1];
  enum error_code error;
};

/** Split a PID path into a parent directory and one safe final component. */
static struct pid_path split_pid_path(const char *path) {
  struct pid_path result = {{0}, {0}, ERROR_NONE};
  char copy[PATH_MAX];
  char *separator;
  const char *name;
  size_t length;

  if (path == NULL || *path == '\0')
    return (struct pid_path){{0}, {0}, ERROR_PID_FILE_PATH};
  length = strlen(path);
  if (length >= sizeof(copy) || path[length - 1] == '/')
    return (struct pid_path){{0}, {0}, ERROR_PID_FILE_PATH};
  memcpy(copy, path, length + 1);
  separator = strrchr(copy, '/');
  name = separator == NULL ? copy : separator + 1;
  if (*name == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
      strlen(name) > DP_PID_FILE_NAME_MAX)
    return (struct pid_path){{0}, {0}, ERROR_PID_FILE_PATH};
  if (separator == NULL)
    memcpy(result.directory, ".", 2);
  else if (separator == copy)
    memcpy(result.directory, "/", 2);
  else {
    *separator = '\0';
    memcpy(result.directory, copy, strlen(copy) + 1);
  }
  memcpy(result.name, name, strlen(name) + 1);
  return result;
}

/** Open the PID file parent without following its final path component. */
static struct dp_fd_result open_pid_directory(const char *path) {
  int descriptor =
      open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);

  return descriptor >= 0
             ? (struct dp_fd_result){descriptor, ERROR_NONE}
             : (struct dp_fd_result){-1, ERROR_PID_FILE_PATH};
}

/** Require that the publication target does not already exist. */
static enum error_code check_pid_target(int directory, const char *name) {
  struct stat metadata;

  if (fstatat(directory, name, &metadata, AT_SYMLINK_NOFOLLOW) == 0)
    return ERROR_PID_FILE_EXISTS;
  return errno == ENOENT ? ERROR_NONE : ERROR_PID_FILE_PATH;
}

/** Create a unique temporary PID file in its target directory. */
static struct dp_fd_result open_pid_temporary(struct dp_pid_file *file) {
  unsigned attempt;

  for (attempt = 0; attempt < PID_TEMP_ATTEMPTS; attempt++) {
    int length = snprintf(file->temporary, sizeof(file->temporary),
                          ".yaoci-pid.%ld.%u", (long)getpid(), attempt);
    int descriptor;

    if (length < 0 || (size_t)length >= sizeof(file->temporary))
      break;
    descriptor = openat(file->directory, file->temporary,
                        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                        0644);
    if (descriptor >= 0)
      return (struct dp_fd_result){descriptor, ERROR_NONE};
    if (errno != EEXIST)
      break;
  }
  file->temporary[0] = '\0';
  return (struct dp_fd_result){-1, ERROR_PID_FILE_WRITE};
}

/** Remove the temporary name and release its parent directory. */
static enum error_code discard_prepared_file(struct dp_pid_file *file) {
  enum error_code error = ERROR_NONE;

  if (file->temporary[0] != '\0' &&
      unlinkat(file->directory, file->temporary, 0) == -1 && errno != ENOENT)
    error = ERROR_PID_FILE_REMOVE;
  close(file->directory);
  file->directory = 0;
  file->prepared = false;
  file->temporary[0] = '\0';
  file->target[0] = '\0';
  return error;
}

/** Write and synchronize the PID contents before publication. */
static enum error_code write_pid(int descriptor, pid_t process) {
  char text[PID_TEXT_MAX];
  int length = snprintf(text, sizeof(text), "%ld\n", (long)process);
  struct dp_fd_io written;

  if (length < 0 || (size_t)length >= sizeof(text))
    return ERROR_PID_FILE_WRITE;
  written = dp_write(descriptor, text, (size_t)length);
  if (written.error || written.size != (size_t)length ||
      fsync(descriptor) == -1)
    return ERROR_PID_FILE_WRITE;
  return ERROR_NONE;
}

struct dp_pid_file dp_prepare_pid_file(const char *path, pid_t process) {
  struct dp_pid_file file = {0};
  struct dp_fd_result directory;
  struct dp_fd_result temporary = {-1, ERROR_NONE};
  struct pid_path split;

  if (process <= 0) {
    file.error = ERROR_INVALID_ARGUMENT;
    return file;
  }
  split = split_pid_path(path);
  if (split.error) {
    file.error = split.error;
    return file;
  }
  directory = open_pid_directory(split.directory);
  if (directory.error) {
    file.error = directory.error;
    return file;
  }
  file.directory = directory.descriptor;
  file.prepared = true;
  memcpy(file.target, split.name, strlen(split.name) + 1);
  file.error = check_pid_target(file.directory, file.target);
  if (!file.error)
    temporary = open_pid_temporary(&file);
  if (!file.error)
    file.error = temporary.error;
  if (!file.error)
    file.error = write_pid(temporary.descriptor, process);
  if (temporary.descriptor >= 0) {
    if (close(temporary.descriptor) == -1 && !file.error)
      file.error = ERROR_PID_FILE_WRITE;
    temporary.descriptor = -1;
  }
  if (file.error)
    discard_prepared_file(&file);
  return file;
}

enum error_code dp_commit_pid_file(struct dp_pid_file *file) {
  enum error_code error = ERROR_NONE;
  bool published = false;

  if (file == NULL || !file->prepared || file->temporary[0] == '\0' ||
      file->target[0] == '\0')
    return ERROR_INVALID_ARGUMENT;
  if (linkat(file->directory, file->temporary, file->directory, file->target,
             0) == 0)
    published = true;
  else
    error = errno == EEXIST ? ERROR_PID_FILE_EXISTS : ERROR_PID_FILE_WRITE;
  if (!error && unlinkat(file->directory, file->temporary, 0) == -1)
    error = ERROR_PID_FILE_WRITE;
  if (!error && fsync(file->directory) == -1)
    error = ERROR_PID_FILE_WRITE;
  if (error) {
    if (published)
      unlinkat(file->directory, file->target, 0);
    discard_prepared_file(file);
    return error;
  }
  close(file->directory);
  file->directory = 0;
  file->prepared = false;
  file->temporary[0] = '\0';
  file->target[0] = '\0';
  return ERROR_NONE;
}

enum error_code dp_discard_pid_file(struct dp_pid_file *file) {
  if (file == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (!file->prepared)
    return ERROR_NONE;
  return discard_prepared_file(file);
}
