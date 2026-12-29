#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/magic.h>
#include <linux/openat2.h>
#include <stdbool.h>
#include <string.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "yaoci/dp.h"

#define SYSCTL_NAME_MAX 255
#define SYSCTL_VALUE_MAX 4096

/** Return whether text starts with a prefix. */
static bool has_prefix(const char *text, const char *prefix) {
  return strncmp(text, prefix, strlen(prefix)) == 0;
}

/** Return whether a key is a namespaced IPC sysctl. */
static bool ipc_sysctl(const char *name) {
  static const char *const exact[] = {
      "kernel.msgmax",   "kernel.msgmnb", "kernel.msgmni", "kernel.sem",
      "kernel.shmall",   "kernel.shmmax", "kernel.shmmni", "kernel.shm_rmid_forced"};
  size_t index;

  if (has_prefix(name, "fs.mqueue."))
    return true;
  for (index = 0; index < sizeof(exact) / sizeof(exact[0]); index++) {
    if (strcmp(name, exact[index]) == 0)
      return true;
  }
  return false;
}

/** Validate one dotted key made of non-empty safe components. */
static bool valid_sysctl_name(const char *name) {
  size_t length = strlen(name);
  size_t index;
  bool component = false;

  if (length == 0 || length > SYSCTL_NAME_MAX)
    return false;
  for (index = 0; index < length; index++) {
    char character = name[index];

    if (character == '.') {
      if (!component)
        return false;
      component = false;
    } else if ((character >= 'a' && character <= 'z') ||
               (character >= 'A' && character <= 'Z') ||
               (character >= '0' && character <= '9') || character == '_' ||
               character == '-') {
      component = true;
    } else {
      return false;
    }
  }
  return component;
}

/**
 * Check linux.sysctl before anything is written to /proc/sys.
 *
 * Accepts no sysctls. Otherwise rejects when:
 *   - there is no mount namespace (writes go through the container's own
 *     /proc/sys)
 *   - a key is empty, longer than 255, has an empty part (a..b), or uses
 *     characters other than letters, digits, '_', '-' and '.'
 *   - a value is longer than 4096 bytes
 *   - a net.* key without a created network namespace
 *   - an fs.mqueue.* or System V IPC key (ipc_sysctl) without a created IPC
 *     namespace
 *   - any other key (vm.*, kernel.hostname, ...): those are host-wide
 * Owning the namespace is required so a container never changes a setting
 * it shares with the host or another container.
 */
enum error_code dp_validate_sysctls(char *const *names, char *const *values,
                                    size_t count, unsigned namespaces) {
  size_t index;

  if (count == 0)
    return ERROR_NONE;
  if (names == NULL || values == NULL || !(namespaces & DP_NAMESPACE_MOUNT))
    return ERROR_SYSCTL_CONFIG;
  for (index = 0; index < count; index++) {
    const char *name = names[index];
    const char *value = values[index];

    if (name == NULL || value == NULL || !valid_sysctl_name(name) ||
        strlen(value) > SYSCTL_VALUE_MAX)
      return ERROR_SYSCTL_CONFIG;
    if (has_prefix(name, "net.")) {
      if (!(namespaces & DP_NAMESPACE_NETWORK))
        return ERROR_SYSCTL_CONFIG;
    } else if (ipc_sysctl(name)) {
      if (!(namespaces & DP_NAMESPACE_IPC))
        return ERROR_SYSCTL_CONFIG;
    } else {
      return ERROR_SYSCTL_CONFIG;
    }
  }
  return ERROR_NONE;
}

/** Open the container's /proc/sys directory and verify it is procfs. */
static int open_sysctl_root(int root) {
  struct open_how how = {.flags = O_PATH | O_DIRECTORY | O_CLOEXEC,
                         .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS |
                                    RESOLVE_NO_MAGICLINKS};
  struct statfs filesystem;
  int descriptor =
      (int)syscall(SYS_openat2, root, "proc/sys", &how, sizeof(how));

  if (descriptor == -1)
    return -1;
  if (fstatfs(descriptor, &filesystem) == -1 ||
      filesystem.f_type != PROC_SUPER_MAGIC) {
    close(descriptor);
    errno = ENODEV;
    return -1;
  }
  return descriptor;
}

/** Write one value to the sysctl named by a validated dotted key. */
static enum error_code write_sysctl(int directory, const char *name,
                                    const char *value) {
  char path[SYSCTL_NAME_MAX + 1];
  struct open_how how = {.flags = O_WRONLY | O_CLOEXEC,
                         .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS |
                                    RESOLVE_NO_MAGICLINKS};
  struct dp_fd_io written;
  enum error_code error = ERROR_NONE;
  size_t length = strlen(value);
  size_t index;
  int descriptor;

  for (index = 0; name[index] != '\0'; index++)
    path[index] = name[index] == '.' ? '/' : name[index];
  path[index] = '\0';
  descriptor = (int)syscall(SYS_openat2, directory, path, &how, sizeof(how));
  if (descriptor == -1)
    return dp_record_failure(ERROR_SYSCTL_APPLY, "open", name);
  errno = 0;
  written = dp_write(descriptor, value, length);
  if (written.error || written.size != length)
    error = dp_record_failure(ERROR_SYSCTL_APPLY, "write", name);
  if (close(descriptor) == -1 && !error)
    error = dp_record_failure(ERROR_SYSCTL_APPLY, "close", name);
  return error;
}

enum error_code dp_apply_sysctls(int root, char *const *names,
                                 char *const *values, size_t count) {
  enum error_code error = ERROR_NONE;
  size_t index;
  int directory;

  if (count == 0)
    return ERROR_NONE;
  if (root < 0 || names == NULL || values == NULL)
    return ERROR_INVALID_ARGUMENT;
  directory = open_sysctl_root(root);
  if (directory == -1)
    return dp_record_failure(ERROR_SYSCTL_APPLY, "open", "/proc/sys");
  for (index = 0; !error && index < count; index++)
    error = write_sysctl(directory, names[index], values[index]);
  if (close(directory) == -1 && !error)
    error = dp_record_failure(ERROR_SYSCTL_APPLY, "close", "/proc/sys");
  return error;
}
