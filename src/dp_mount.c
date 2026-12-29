#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <linux/openat2.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <unistd.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

#define MOUNT_DATA_MAX 4096

struct parsed_mount_options {
  unsigned long flags;
  unsigned long propagation;
  char data[MOUNT_DATA_MAX];
  size_t data_length;
  bool bind;
  enum error_code error;
};

/** Build a successful mount result. */
static struct dp_mount_result mount_success(void) {
  return (struct dp_mount_result){0};
}

/** Preserve the context of one failed mount operation. */
static struct dp_mount_result mount_failure(enum error_code error,
                                            const char *operation,
                                            const char *destination,
                                            int system_errno) {
  return (struct dp_mount_result){error, system_errno, operation, destination};
}

/** Return whether two option strings are equal. */
static bool option_is(const char *option, const char *expected) {
  return strcmp(option, expected) == 0;
}

/** Append one filesystem-specific option to the mount data string. */
static enum error_code append_mount_data(struct parsed_mount_options *parsed,
                                         const char *option) {
  size_t length = strlen(option);
  size_t separator = parsed->data_length == 0 ? 0 : 1;

  if (length + separator >= sizeof(parsed->data) - parsed->data_length)
    return ERROR_MOUNT_CONFIG;
  if (separator != 0)
    parsed->data[parsed->data_length++] = ',';
  memcpy(parsed->data + parsed->data_length, option, length);
  parsed->data_length += length;
  parsed->data[parsed->data_length] = '\0';
  return ERROR_NONE;
}

/** Apply one portable flag option and report whether it was recognized. */
static bool apply_mount_flag(struct parsed_mount_options *parsed,
                             const char *option) {
  if (option_is(option, "ro")) {
    parsed->flags |= MS_RDONLY;
  } else if (option_is(option, "rw")) {
    parsed->flags &= ~MS_RDONLY;
  } else if (option_is(option, "nosuid")) {
    parsed->flags |= MS_NOSUID;
  } else if (option_is(option, "suid")) {
    parsed->flags &= ~MS_NOSUID;
  } else if (option_is(option, "nodev")) {
    parsed->flags |= MS_NODEV;
  } else if (option_is(option, "dev")) {
    parsed->flags &= ~MS_NODEV;
  } else if (option_is(option, "noexec")) {
    parsed->flags |= MS_NOEXEC;
  } else if (option_is(option, "exec")) {
    parsed->flags &= ~MS_NOEXEC;
  } else if (option_is(option, "noatime")) {
    parsed->flags |= MS_NOATIME;
  } else if (option_is(option, "atime")) {
    parsed->flags &= ~MS_NOATIME;
  } else if (option_is(option, "nodiratime")) {
    parsed->flags |= MS_NODIRATIME;
  } else if (option_is(option, "diratime")) {
    parsed->flags &= ~MS_NODIRATIME;
  } else if (option_is(option, "relatime")) {
    parsed->flags |= MS_RELATIME;
  } else if (option_is(option, "norelatime")) {
    parsed->flags &= ~MS_RELATIME;
  } else if (option_is(option, "strictatime")) {
    parsed->flags |= MS_STRICTATIME;
  } else if (option_is(option, "nostrictatime")) {
    parsed->flags &= ~MS_STRICTATIME;
  } else if (option_is(option, "sync")) {
    parsed->flags |= MS_SYNCHRONOUS;
  } else if (option_is(option, "async")) {
    parsed->flags &= ~MS_SYNCHRONOUS;
  } else if (option_is(option, "dirsync")) {
    parsed->flags |= MS_DIRSYNC;
  } else {
    return false;
  }
  return true;
}

/** Apply one bind or propagation option when recognized. */
static bool apply_mount_behavior(struct parsed_mount_options *parsed,
                                 const char *option) {
  if (option_is(option, "bind")) {
    parsed->flags |= MS_BIND;
    parsed->bind = true;
  } else if (option_is(option, "rbind")) {
    parsed->flags |= MS_BIND | MS_REC;
    parsed->bind = true;
  } else if (option_is(option, "private")) {
    parsed->propagation = MS_PRIVATE;
  } else if (option_is(option, "rprivate")) {
    parsed->propagation = MS_PRIVATE | MS_REC;
  } else if (option_is(option, "shared")) {
    parsed->propagation = MS_SHARED;
  } else if (option_is(option, "rshared")) {
    parsed->propagation = MS_SHARED | MS_REC;
  } else if (option_is(option, "slave")) {
    parsed->propagation = MS_SLAVE;
  } else if (option_is(option, "rslave")) {
    parsed->propagation = MS_SLAVE | MS_REC;
  } else if (option_is(option, "unbindable")) {
    parsed->propagation = MS_UNBINDABLE;
  } else if (option_is(option, "runbindable")) {
    parsed->propagation = MS_UNBINDABLE | MS_REC;
  } else {
    return false;
  }
  return true;
}

/** Parse generic flags while retaining filesystem-specific option data. */
static struct parsed_mount_options parse_mount_options(
    const struct mount_settings *mount) {
  struct parsed_mount_options parsed = {0};
  size_t index;

  if (mount->option_count != 0 && mount->options == NULL) {
    parsed.error = ERROR_MOUNT_CONFIG;
    return parsed;
  }
  if (mount->filesystem != NULL && option_is(mount->filesystem, "bind")) {
    parsed.flags |= MS_BIND;
    parsed.bind = true;
  }
  for (index = 0; index < mount->option_count; index++) {
    const char *option = mount->options[index];

    if (option == NULL) {
      parsed.error = ERROR_MOUNT_CONFIG;
      break;
    }
    if (option_is(option, "defaults") || apply_mount_flag(&parsed, option) ||
        apply_mount_behavior(&parsed, option))
      continue;
    parsed.error = append_mount_data(&parsed, option);
    if (parsed.error)
      break;
  }
  return parsed;
}

/** Read one absolute destination component and advance its cursor. */
static enum error_code next_destination_component(
    const char **cursor, char component[NAME_MAX + 1], bool *last) {
  size_t length = 0;

  while (**cursor == '/')
    (*cursor)++;
  while ((*cursor)[length] != '\0' && (*cursor)[length] != '/')
    length++;
  if (length == 0 || length > NAME_MAX)
    return ERROR_MOUNT_DESTINATION;
  memcpy(component, *cursor, length);
  component[length] = '\0';
  *cursor += length;
  while (**cursor == '/')
    (*cursor)++;
  *last = **cursor == '\0';
  if (strcmp(component, ".") == 0 || strcmp(component, "..") == 0)
    return ERROR_MOUNT_DESTINATION;
  return ERROR_NONE;
}

/**
 * Check the kernel has the calls yaoci needs: openat2 (Linux 5.6) and
 * mount_setattr (5.12). Each is called with bad arguments: a kernel that
 * has it fails with EBADF/EFAULT, one that lacks it fails with ENOSYS.
 * Rejects only on ENOSYS.
 */
enum error_code dp_check_kernel_support(void) {
  /* Invalid arguments: a kernel that has the call fails with EBADF/EFAULT. */
  if (syscall(SYS_openat2, -1, "", NULL, 0) == -1 && errno == ENOSYS)
    return ERROR_KERNEL_UNSUPPORTED;
  if (syscall(SYS_mount_setattr, -1, "", 0, NULL, 0) == -1 &&
      errno == ENOSYS)
    return ERROR_KERNEL_UNSUPPORTED;
  return ERROR_NONE;
}

/** Open a path below root, following symlinks only inside that root. */
static int open_in_root(int root, const char *path, unsigned long flags) {
  struct open_how how = {.flags = flags | O_CLOEXEC,
                         .resolve = RESOLVE_IN_ROOT | RESOLVE_NO_MAGICLINKS};

  return (int)syscall(SYS_openat2, root, path, &how, sizeof(how));
}

/** Create one missing destination component inside its resolved parent. */
static bool create_destination(int parent, const char *name, bool file) {
  int created;

  if (!file)
    return mkdirat(parent, name, 0755) == 0;
  created = openat(parent, name,
                   O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                   0644);
  return created >= 0 && close(created) == 0;
}

/**
 * Create and open a mount destination below the rootfs. Symlinks in the path
 * are followed as if the rootfs were /, so an absolute link such as
 * /var/run -> /run lands inside the container and can never reach the host.
 * A dangling link, or a component of the wrong type, is rejected.
 */
static struct dp_fd_result open_mount_destination(int root, const char *path,
                                                  bool directory) {
  char prefix[PATH_MAX];
  size_t length = 0;
  const char *cursor = path;
  char component[NAME_MAX + 1];
  struct dp_fd_result current = {-1, ERROR_NONE};
  bool last = false;

  if (root < 0 || path == NULL || path[0] != '/' || path[1] == '\0')
    return (struct dp_fd_result){-1, ERROR_MOUNT_DESTINATION};
  current.descriptor = fcntl(root, F_DUPFD_CLOEXEC, 3);
  if (current.descriptor < 0)
    return (struct dp_fd_result){-1, ERROR_MOUNT_DESTINATION};
  while (!current.error && !last) {
    unsigned long flags = O_PATH;
    size_t name_length;
    bool file;
    int next;

    current.error = next_destination_component(&cursor, component, &last);
    if (current.error)
      break;
    name_length = strlen(component);
    if (length + name_length + 2 > sizeof(prefix)) {
      current.error = ERROR_MOUNT_DESTINATION;
      break;
    }
    prefix[length++] = '/';
    memcpy(prefix + length, component, name_length + 1);
    length += name_length;
    file = last && !directory;
    if (!file)
      flags |= O_DIRECTORY;
    next = open_in_root(root, prefix, flags);
    if (next == -1 && errno == ENOENT && create_destination(current.descriptor,
                                                            component, file))
      next = open_in_root(root, prefix, flags);
    if (next == -1) {
      current.error = ERROR_MOUNT_DESTINATION;
      break;
    }
    if (file) {
      struct stat metadata;

      if (fstat(next, &metadata) == -1 || !S_ISREG(metadata.st_mode)) {
        close(next);
        current.error = ERROR_MOUNT_DESTINATION;
        break;
      }
    }
    close(current.descriptor);
    current.descriptor = next;
  }
  if (current.error && current.descriptor >= 0) {
    close(current.descriptor);
    current.descriptor = -1;
  }
  return current;
}

/**
 * Open the topmost mount at an existing destination, so later steps act on
 * what was just mounted instead of the directory underneath it.
 */
static struct dp_fd_result open_existing_destination(int root,
                                                     const char *destination) {
  int descriptor = open_in_root(root, destination, O_PATH);

  return descriptor < 0 ? (struct dp_fd_result){-1, ERROR_MOUNT_DESTINATION}
                        : (struct dp_fd_result){descriptor, ERROR_NONE};
}

/** Format the procfs path that names an opened destination descriptor. */
static enum error_code descriptor_path(int descriptor, char path[PATH_MAX]) {
  int length = snprintf(path, PATH_MAX, "/proc/self/fd/%d", descriptor);

  return length < 0 || length >= PATH_MAX ? ERROR_MOUNT_DESTINATION
                                          : ERROR_NONE;
}

/** Determine whether a bind source requires a directory destination. */
static enum error_code bind_source_is_directory(const char *source,
                                                bool *directory) {
  struct stat metadata;

  errno = 0;
  if (source == NULL || source[0] == '\0' || stat(source, &metadata) == -1)
    return ERROR_MOUNT_CONFIG;
  *directory = S_ISDIR(metadata.st_mode);
  if (!*directory && !S_ISREG(metadata.st_mode))
    return ERROR_MOUNT_CONFIG;
  return ERROR_NONE;
}

/** Select the cgroup filesystem already used by the host hierarchy. */
static const char *mount_filesystem(const struct mount_settings *settings) {
  struct statfs filesystem;

  if (strcmp(settings->filesystem, "cgroup") != 0)
    return settings->filesystem;
  if (statfs("/sys/fs/cgroup", &filesystem) == 0 &&
      (unsigned long)filesystem.f_type == CGROUP2_SUPER_MAGIC)
    return "cgroup2";
  return "cgroup";
}

/** Mount the selected filesystem, tolerating an unavailable v1 hierarchy. */
static int perform_mount(const struct mount_settings *settings,
                         const char *target, unsigned long flags,
                         const void *data) {
  const char *filesystem = mount_filesystem(settings);
  int result = mount(settings->source, target, filesystem, flags, data);

  if (result == -1 && errno == ENODEV &&
      strcmp(filesystem, "cgroup") == 0)
    result = mount(settings->source, target, "cgroup2", flags, data);
  return result;
}

#define BIND_ATIME_FLAGS (MS_NOATIME | MS_RELATIME | MS_STRICTATIME)

unsigned long dp_merge_bind_flags(unsigned long requested,
                                  unsigned long source) {
  unsigned long merged = requested;

  /* A bind remount replaces every flag, so source restrictions must be kept. */
  merged |= source & (MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC |
                      MS_SYNCHRONOUS | MS_NODIRATIME);
  /* The access-time modes are exclusive; the request wins if it names one. */
  if ((requested & BIND_ATIME_FLAGS) == 0)
    merged |= source & (MS_NOATIME | MS_RELATIME);
  return merged;
}

/** Read the mount flags currently applied to a mounted target. */
static enum error_code read_mount_flags(const char *target,
                                        unsigned long *flags) {
  struct statvfs status;

  if (statvfs(target, &status) == -1)
    return ERROR_MOUNT_APPLY;
  *flags = 0;
  if (status.f_flag & ST_RDONLY)
    *flags |= MS_RDONLY;
  if (status.f_flag & ST_NOSUID)
    *flags |= MS_NOSUID;
  if (status.f_flag & ST_NODEV)
    *flags |= MS_NODEV;
  if (status.f_flag & ST_NOEXEC)
    *flags |= MS_NOEXEC;
  if (status.f_flag & ST_SYNCHRONOUS)
    *flags |= MS_SYNCHRONOUS;
  if (status.f_flag & ST_NOATIME)
    *flags |= MS_NOATIME;
  if (status.f_flag & ST_NODIRATIME)
    *flags |= MS_NODIRATIME;
  if (status.f_flag & ST_RELATIME)
    *flags |= MS_RELATIME;
  return ERROR_NONE;
}

/** Apply bind restrictions that Linux ignores on the initial bind call. */
static enum error_code remount_bind(const char *target,
                                    struct parsed_mount_options parsed) {
  unsigned long restrictions =
      parsed.flags & (MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC |
                      MS_NOATIME | MS_NODIRATIME | MS_RELATIME |
                      MS_STRICTATIME | MS_SYNCHRONOUS | MS_DIRSYNC);
  unsigned long current = 0;
  enum error_code error;

  if (restrictions == 0)
    return ERROR_NONE;
  error = read_mount_flags(target, &current);
  if (error)
    return error;
  restrictions = dp_merge_bind_flags(restrictions, current);
  return mount(NULL, target, NULL, MS_BIND | MS_REMOUNT | restrictions, NULL) ==
                 0
             ? ERROR_NONE
             : ERROR_MOUNT_APPLY;
}

/** Apply one prepared mount and identify its exact failed stage. */
static struct dp_mount_result apply_mount(
    const struct mount_settings *settings, struct parsed_mount_options parsed,
    int root, int destination) {
  const void *data = parsed.data_length == 0 ? NULL : parsed.data;
  struct dp_fd_result mounted;
  char target[PATH_MAX];
  enum error_code error = descriptor_path(destination, target);

  if (error)
    return mount_failure(error, "format mount destination",
                         settings->destination, 0);
  if (perform_mount(settings, target, parsed.flags, data) == -1)
    return mount_failure(ERROR_MOUNT_APPLY, "mount", settings->destination,
                         errno);
  if (!parsed.bind && parsed.propagation == 0)
    return mount_success();
  /* Later steps must act on the new mount, not on the directory beneath it. */
  mounted = open_existing_destination(root, settings->destination);
  if (!mounted.error)
    error = descriptor_path(mounted.descriptor, target);
  if (mounted.error || error)
    return mount_failure(ERROR_MOUNT_DESTINATION, "reopen mount destination",
                         settings->destination, errno);
  if (parsed.bind) {
    error = remount_bind(target, parsed);
    if (error) {
      int saved_errno = errno;

      close(mounted.descriptor);
      return mount_failure(error, "remount bind", settings->destination,
                           saved_errno);
    }
  }
  if (parsed.propagation != 0 &&
      mount(NULL, target, NULL, parsed.propagation, NULL) == -1) {
    int saved_errno = errno;

    close(mounted.descriptor);
    return mount_failure(ERROR_MOUNT_APPLY, "set propagation",
                         settings->destination, saved_errno);
  }
  close(mounted.descriptor);
  return mount_success();
}

/** Best-effort unmount completed entries in reverse dependency order. */
static void rollback_mounts(int root, const struct mount_settings *mounts,
                            size_t count) {
  while (count > 0) {
    char target[PATH_MAX];
    struct dp_fd_result mounted;

    count--;
    mounted = open_existing_destination(root, mounts[count].destination);
    if (mounted.error)
      continue;
    if (!descriptor_path(mounted.descriptor, target))
      umount2(target, MNT_DETACH);
    close(mounted.descriptor);
  }
}

struct dp_mount_result dp_apply_mounts(int root,
                                       const struct mount_settings *mounts,
                                       size_t count) {
  struct dp_mount_result result = mount_success();
  size_t completed = 0;
  size_t index;

  if (root < 0 || (count != 0 && mounts == NULL) ||
      count > PROCESS_MOUNT_MAX)
    return mount_failure(ERROR_INVALID_ARGUMENT, "validate mounts", NULL, 0);
  if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) == -1)
    return mount_failure(ERROR_MOUNT_APPLY, "isolate propagation", "/",
                         errno);
  for (index = 0; index < count; index++) {
    struct parsed_mount_options parsed = parse_mount_options(&mounts[index]);
    struct dp_fd_result target;
    enum error_code error = parsed.error;
    bool directory = true;

    if (!error && parsed.bind)
      error = bind_source_is_directory(mounts[index].source, &directory);
    if (error) {
      result = mount_failure(error,
                             parsed.bind ? "inspect bind source"
                                         : "parse mount options",
                             mounts[index].destination,
                             parsed.bind ? errno : 0);
      break;
    }
    target = open_mount_destination(root, mounts[index].destination,
                                    directory);
    if (target.error) {
      result = mount_failure(target.error, "prepare mount destination",
                             mounts[index].destination, errno);
      break;
    }
    result = apply_mount(&mounts[index], parsed, root, target.descriptor);
    if (close(target.descriptor) == -1 && !result.error)
      result = mount_failure(ERROR_MOUNT_DESTINATION,
                             "close mount destination",
                             mounts[index].destination, errno);
    if (result.error)
      break;
    completed++;
  }
  if (result.error)
    rollback_mounts(root, mounts, completed);
  return result;
}
