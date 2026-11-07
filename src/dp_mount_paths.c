#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/mount.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "yaoci/dp.h"

/** Open an existing target beneath root without following any symlink. */
static struct dp_fd_result open_rule_target(int root, const char *path) {
  struct dp_fd_result current;
  const char *part;

  if (root < 0 || path == NULL || path[0] != '/' || path[1] == '\0')
    return (struct dp_fd_result){-1, ERROR_MOUNT_CONFIG};
  current.descriptor = fcntl(root, F_DUPFD_CLOEXEC, 3);
  current.error = current.descriptor == -1 ? ERROR_MOUNT_PATH_RULE
                                           : ERROR_NONE;
  part = path + 1;
  while (!current.error && *part != '\0') {
    char name[NAME_MAX + 1];
    const char *end = strchr(part, '/');
    size_t length = end == NULL ? strlen(part) : (size_t)(end - part);
    int next;

    if (length == 0 || length > NAME_MAX ||
        (length == 1 && part[0] == '.') ||
        (length == 2 && part[0] == '.' && part[1] == '.')) {
      current.error = ERROR_MOUNT_CONFIG;
      break;
    }
    memcpy(name, part, length);
    name[length] = '\0';
    next = openat(current.descriptor, name,
                  O_PATH | O_CLOEXEC | O_NOFOLLOW |
                      (end == NULL ? 0 : O_DIRECTORY));
    if (next == -1) {
      if (errno != ENOENT)
        current.error = ERROR_MOUNT_PATH_RULE;
      close(current.descriptor);
      current.descriptor = -1;
      return current;
    }
    close(current.descriptor);
    current.descriptor = next;
    part = end == NULL ? part + length : end + 1;
    if (end != NULL && *part == '\0')
      current.error = ERROR_MOUNT_CONFIG;
  }
  if (current.error) {
    close(current.descriptor);
    current.descriptor = -1;
  }
  return current;
}

/** Address an opened target without resolving its user-supplied path again. */
static enum error_code target_name(int descriptor, char target[64]) {
  int length = snprintf(target, 64, "/proc/self/fd/%d", descriptor);

  return length < 0 || length >= 64 ? ERROR_MOUNT_PATH_RULE : ERROR_NONE;
}

/** Cover an existing file or directory with an unreadable empty mount. */
static enum error_code mask_target(const char *target, bool directory) {
  if (directory)
    return mount("tmpfs", target, "tmpfs",
                 MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=0") == 0
               ? ERROR_NONE
               : ERROR_MOUNT_PATH_RULE;
  if (mount("/dev/null", target, NULL, MS_BIND, NULL) == -1)
    return ERROR_MOUNT_PATH_RULE;
  return ERROR_NONE;
}

/** Give one path a private bind mount instead of changing its source. */
static enum error_code protect_target(const char *target, bool directory) {
  unsigned long flags = MS_BIND | (directory ? MS_REC : 0);

  return mount(target, target, NULL, flags, NULL) == 0 ? ERROR_NONE
                                                       : ERROR_MOUNT_PATH_RULE;
}

/** Change only the new mount's attributes, including descendant mounts. */
static enum error_code protect_new_mount(int root, const char *path,
                                          bool masked, bool directory) {
  struct mount_attr attributes = {.attr_set = MOUNT_ATTR_RDONLY};
  struct dp_fd_result opened = open_rule_target(root, path);
  unsigned flags = AT_EMPTY_PATH | (directory ? AT_RECURSIVE : 0);
  enum error_code error = ERROR_NONE;

  if (opened.error || opened.descriptor < 0)
    return ERROR_MOUNT_PATH_RULE;
  if (masked)
    attributes.attr_set |= MOUNT_ATTR_NOSUID | MOUNT_ATTR_NODEV |
                           MOUNT_ATTR_NOEXEC;
  if (syscall(SYS_mount_setattr, opened.descriptor, "", flags, &attributes,
              sizeof(attributes)) == -1)
    error = ERROR_MOUNT_PATH_RULE;
  if (close(opened.descriptor) == -1 && !error)
    error = ERROR_MOUNT_PATH_RULE;
  return error;
}

/** Apply one path rule and report the exact failing target. */
static struct dp_mount_result apply_rule(int root, const char *path,
                                         bool masked) {
  struct dp_fd_result opened = open_rule_target(root, path);
  struct stat metadata;
  char target[64];
  enum error_code error;
  int saved_errno = 0;

  if (opened.descriptor == -1 && !opened.error)
    return (struct dp_mount_result){0};
  if (opened.error)
    return (struct dp_mount_result){opened.error,
                                    opened.error == ERROR_MOUNT_CONFIG ? 0
                                                                       : errno,
                                    "open path", path};
  error = target_name(opened.descriptor, target);
  if (!error && fstat(opened.descriptor, &metadata) == -1)
    error = ERROR_MOUNT_PATH_RULE;
  if (!error && S_ISLNK(metadata.st_mode))
    error = ERROR_MOUNT_CONFIG;
  if (!error)
    error = masked ? mask_target(target, S_ISDIR(metadata.st_mode))
                   : protect_target(target, S_ISDIR(metadata.st_mode));
  if (!error && (!masked || !S_ISDIR(metadata.st_mode)))
    error = protect_new_mount(root, path, masked, S_ISDIR(metadata.st_mode));
  if (error)
    saved_errno = error == ERROR_MOUNT_CONFIG ? 0 : errno;
  if (close(opened.descriptor) == -1 && !error) {
    error = ERROR_MOUNT_PATH_RULE;
    saved_errno = errno;
  }
  return (struct dp_mount_result){error, saved_errno,
                                  masked ? "mask path" : "protect path", path};
}

struct dp_mount_result dp_apply_path_rules(int root, char *const *masked,
                                           size_t masked_count,
                                           char *const *readonly,
                                           size_t readonly_count) {
  struct dp_mount_result result = {0};
  size_t index;

  if (root < 0 || (masked_count != 0 && masked == NULL) ||
      (readonly_count != 0 && readonly == NULL))
    return (struct dp_mount_result){ERROR_MOUNT_CONFIG, 0,
                                    "validate path rules", NULL};
  for (index = 0; index < masked_count && !result.error; index++)
    result = apply_rule(root, masked[index], true);
  for (index = 0; index < readonly_count && !result.error; index++)
    result = apply_rule(root, readonly[index], false);
  return result;
}

struct dp_fd_result dp_isolate_root(int root, const char *path) {
  char target[64];
  enum error_code error = target_name(root, target);

  if (error)
    return (struct dp_fd_result){-1, error};
  if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) == -1 ||
      mount(target, target, NULL, MS_BIND | MS_REC, NULL) == -1)
    return (struct dp_fd_result){-1, ERROR_MOUNT_APPLY};
  return dp_reopen_root(root, path);
}

struct dp_mount_result dp_remount_root_readonly(int root) {
  struct mount_attr attributes = {.attr_set = MOUNT_ATTR_RDONLY};
  int saved_errno = 0;

  if (root < 0)
    return (struct dp_mount_result){ERROR_INVALID_ARGUMENT, 0,
                                    "remount root", "/"};
  if (syscall(SYS_mount_setattr, root, "", AT_EMPTY_PATH, &attributes,
              sizeof(attributes)) == -1)
    saved_errno = errno;
  return (struct dp_mount_result){saved_errno ? ERROR_MOUNT_APPLY
                                              : ERROR_NONE,
                                  saved_errno, "remount root readonly", "/"};
}
