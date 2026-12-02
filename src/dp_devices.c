#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

/** Description of one standard character device supplied by the runtime. */
struct standard_device {
  const char *name;
  unsigned major;
  unsigned minor;
};

/** One conventional name and exact target supplied below container /dev. */
struct standard_device_link {
  const char *name;
  const char *target;
};

/** Open parent directory and final name for one trusted rootfs path. */
struct device_target {
  int parent;
  char name[NAME_MAX + 1];
  enum error_code error;
};

/** Standard devices required by the OCI Linux runtime configuration. */
static const struct standard_device standard_devices[] = {
    {"null", 1, 3},   {"zero", 1, 5},   {"full", 1, 7},
    {"random", 1, 8}, {"urandom", 1, 9}, {"tty", 5, 0},
};

/** Compatibility links expected by Linux programs and terminal allocation. */
static const struct standard_device_link standard_device_links[] = {
    {"ptmx", "pts/ptmx"},
    {"fd", "/proc/self/fd"},
    {"stdin", "/proc/self/fd/0"},
    {"stdout", "/proc/self/fd/1"},
    {"stderr", "/proc/self/fd/2"},
};

/** Copy one safe component and advance an absolute device-path cursor. */
static enum error_code next_component(const char **cursor,
                                      char name[NAME_MAX + 1], bool *last) {
  const char *end = strchr(*cursor, '/');
  size_t length = end == NULL ? strlen(*cursor) : (size_t)(end - *cursor);

  if (length == 0 || length > NAME_MAX ||
      (length == 1 && (*cursor)[0] == '.') ||
      (length == 2 && (*cursor)[0] == '.' && (*cursor)[1] == '.'))
    return ERROR_DEVICE_CONFIG;
  memcpy(name, *cursor, length);
  name[length] = '\0';
  *last = end == NULL;
  *cursor = *last ? *cursor + length : end + 1;
  if (!*last && **cursor == '\0')
    return ERROR_DEVICE_CONFIG;
  return ERROR_NONE;
}

/** Open one parent directory, creating it when it does not exist. */
static int open_parent_directory(int parent, const char *name) {
  if (mkdirat(parent, name, 0755) == -1 && errno != EEXIST)
    return -1;
  return openat(parent, name, O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}

/** Open or create every parent without following a configured symlink. */
static struct device_target open_device_target(int root, const char *path) {
  struct device_target result = {.parent = -1};
  const char *cursor;
  bool last = false;

  if (root < 0 || path == NULL || path[0] != '/' || path[1] == '\0') {
    result.error = ERROR_DEVICE_CONFIG;
    return result;
  }
  result.parent = fcntl(root, F_DUPFD_CLOEXEC, 3);
  if (result.parent < 0) {
    result.error = ERROR_DEVICE_CREATE;
    return result;
  }
  cursor = path + 1;
  while (!result.error && !last) {
    int next;

    result.error = next_component(&cursor, result.name, &last);
    if (result.error || last)
      break;
    next = open_parent_directory(result.parent, result.name);
    if (next < 0) {
      result.error = ERROR_DEVICE_CREATE;
      break;
    }
    if (close(result.parent) == -1) {
      close(next);
      result.parent = -1;
      result.error = ERROR_DEVICE_CREATE;
      break;
    }
    result.parent = next;
  }
  if (result.error && result.parent >= 0) {
    close(result.parent);
    result.parent = -1;
  }
  return result;
}

/** Open the container's mounted /dev directory without following a symlink. */
static int open_device_directory(int root) {
  if (root < 0)
    return -1;
  return openat(root, "dev", O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}

/** Return whether an existing entry is the expected character device. */
static bool matching_device(int directory,
                            const struct standard_device *device) {
  struct stat metadata;

  return fstatat(directory, device->name, &metadata, AT_SYMLINK_NOFOLLOW) == 0 &&
         S_ISCHR(metadata.st_mode) && major(metadata.st_rdev) == device->major &&
         minor(metadata.st_rdev) == device->minor;
}

/**
 * A user namespace may not mknod; bind the host's node onto a placeholder
 * file instead. The mode and owner are the host node's: changing them would
 * change the host device itself, so callers must not chmod or chown it.
 */
static bool bind_host_device(int directory, const char *name,
                             const char *host_path) {
  char target[64];
  int placeholder = openat(directory, name,
                           O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                           0666);
  int handle;
  bool bound;

  if (placeholder == -1)
    return false;
  close(placeholder);
  handle = openat(directory, name, O_PATH | O_CLOEXEC | O_NOFOLLOW);
  if (handle == -1 ||
      snprintf(target, sizeof(target), "/proc/self/fd/%d", handle) < 0) {
    if (handle != -1)
      close(handle);
    unlinkat(directory, name, 0);
    return false;
  }
  bound = mount(host_path, target, NULL, MS_BIND, NULL) == 0;
  close(handle);
  if (!bound)
    unlinkat(directory, name, 0);
  return bound;
}

/** Create or verify one standard device and apply its required metadata. */
static enum error_code create_device(int directory,
                                     const struct standard_device *device,
                                     bool *created) {
  dev_t number = makedev(device->major, device->minor);
  char host_path[NAME_MAX + 8];

  *created = false;
  if (mknodat(directory, device->name, S_IFCHR | 0666, number) == 0) {
    *created = true;
  } else if (errno == EPERM &&
             snprintf(host_path, sizeof(host_path), "/dev/%s", device->name) > 0 &&
             bind_host_device(directory, device->name, host_path)) {
    *created = true;
    return ERROR_NONE;
  } else if (errno != EEXIST || !matching_device(directory, device)) {
    return ERROR_DEVICE_CREATE;
  }
  if (fchmodat(directory, device->name, 0666, 0) == -1 ||
      fchownat(directory, device->name, 0, 0, AT_SYMLINK_NOFOLLOW) == -1) {
    if (*created)
      unlinkat(directory, device->name, 0);
    return ERROR_DEVICE_CREATE;
  }
  return ERROR_NONE;
}

/** Remove nodes created by this operation after a later node fails. */
static void remove_created_devices(int directory, const bool *created,
                                   size_t count) {
  while (count > 0) {
    count--;
    if (created[count])
      unlinkat(directory, standard_devices[count].name, 0);
  }
}

enum error_code dp_create_standard_devices(int root) {
  bool created[sizeof(standard_devices) / sizeof(standard_devices[0])] = {0};
  const size_t count = sizeof(standard_devices) / sizeof(standard_devices[0]);
  enum error_code error = ERROR_NONE;
  int directory;
  size_t index;

  if (root < 0)
    return ERROR_INVALID_ARGUMENT;
  directory = open_device_directory(root);
  if (directory < 0)
    return ERROR_DEVICE_CREATE;
  for (index = 0; index < count && !error; index++)
    error = create_device(directory, &standard_devices[index],
                          &created[index]);
  if (error)
    remove_created_devices(directory, created, index);
  if (close(directory) == -1 && !error)
    error = ERROR_DEVICE_CREATE;
  return error;
}

/** Return whether an existing entry is the exact expected symbolic link. */
static bool matching_device_link(
    int directory, const struct standard_device_link *link) {
  char target[PATH_MAX];
  struct stat metadata;
  size_t expected = strlen(link->target);
  ssize_t length;

  if (fstatat(directory, link->name, &metadata, AT_SYMLINK_NOFOLLOW) == -1 ||
      !S_ISLNK(metadata.st_mode))
    return false;
  length = readlinkat(directory, link->name, target, sizeof(target));
  return length >= 0 && (size_t)length == expected &&
         memcmp(target, link->target, expected) == 0;
}

/** Create one missing link or verify an existing link without replacing it. */
static enum error_code create_device_link(
    int directory, const struct standard_device_link *link, bool *created) {
  *created = false;
  if (symlinkat(link->target, directory, link->name) == 0) {
    *created = true;
    return ERROR_NONE;
  }
  return errno == EEXIST && matching_device_link(directory, link)
             ? ERROR_NONE
             : ERROR_DEVICE_LINK;
}

/** Remove links created by this operation after a later link fails. */
static void remove_created_device_links(int directory, const bool *created,
                                        size_t count) {
  while (count > 0) {
    count--;
    if (created[count])
      unlinkat(directory, standard_device_links[count].name, 0);
  }
}

enum error_code dp_create_standard_device_links(int root) {
  bool created[sizeof(standard_device_links) /
               sizeof(standard_device_links[0])] = {0};
  const size_t count =
      sizeof(standard_device_links) / sizeof(standard_device_links[0]);
  enum error_code error = ERROR_NONE;
  int directory;
  size_t index;

  if (root < 0)
    return ERROR_INVALID_ARGUMENT;
  directory = open_device_directory(root);
  if (directory < 0)
    return ERROR_DEVICE_LINK;
  for (index = 0; index < count && !error; index++)
    error = create_device_link(directory, &standard_device_links[index],
                               &created[index]);
  if (error)
    remove_created_device_links(directory, created, index);
  if (close(directory) == -1 && !error)
    error = ERROR_DEVICE_LINK;
  return error;
}

/** Return the file-type bits used to create one normalized node. */
static mode_t device_mode(enum device_node_type type) {
  if (type == DEVICE_NODE_CHAR)
    return S_IFCHR;
  if (type == DEVICE_NODE_BLOCK)
    return S_IFBLK;
  if (type == DEVICE_NODE_FIFO)
    return S_IFIFO;
  return 0;
}

/** Return whether an existing path has the requested node identity. */
static bool matching_configured_device(
    int parent, const char *name, const struct device_settings *device) {
  struct stat metadata;

  if (fstatat(parent, name, &metadata, AT_SYMLINK_NOFOLLOW) == -1)
    return false;
  if (device->type == DEVICE_NODE_FIFO)
    return S_ISFIFO(metadata.st_mode);
  if (device->type == DEVICE_NODE_CHAR && !S_ISCHR(metadata.st_mode))
    return false;
  if (device->type == DEVICE_NODE_BLOCK && !S_ISBLK(metadata.st_mode))
    return false;
  return major(metadata.st_rdev) == device->major &&
         minor(metadata.st_rdev) == device->minor;
}

/** Validate values that direct data-plane callers could supply. */
static bool valid_device(const struct device_settings *device) {
  dev_t number;

  if (device == NULL || device_mode(device->type) == 0 ||
      (device->mode & ~07777) != 0)
    return false;
  if (device->type == DEVICE_NODE_FIFO)
    return true;
  number = makedev(device->major, device->minor);
  return major(number) == device->major && minor(number) == device->minor;
}

/** Create or verify one configured node without replacing existing paths. */
static enum error_code create_configured_device(
    int root, const struct device_settings *device, bool *created) {
  struct device_target target = open_device_target(root, device->path);
  dev_t number = device->type == DEVICE_NODE_FIFO
                     ? 0
                     : makedev(device->major, device->minor);
  enum error_code error = target.error;

  bool bound = false;

  *created = false;
  if (error)
    return error;
  if (mknodat(target.parent, target.name,
              device_mode(device->type) | device->mode, number) == 0) {
    *created = true;
  } else if (errno == EPERM && device->type != DEVICE_NODE_FIFO &&
             bind_host_device(target.parent, target.name, device->path)) {
    /* shortcut: the host node's mode and owner are kept, not the config's. */
    *created = true;
    bound = true;
  } else if (errno != EEXIST || !matching_configured_device(
                                    target.parent, target.name, device)) {
    error = ERROR_DEVICE_CREATE;
  }
  if (!error && !bound &&
      (fchmodat(target.parent, target.name, device->mode, 0) == -1 ||
       fchownat(target.parent, target.name, device->uid, device->gid,
                AT_SYMLINK_NOFOLLOW) == -1))
    error = ERROR_DEVICE_CREATE;
  if (error && *created) {
    unlinkat(target.parent, target.name, 0);
    *created = false;
  }
  if (close(target.parent) == -1 && !error)
    error = ERROR_DEVICE_CREATE;
  return error;
}

/** Remove one node created earlier in the same failed operation. */
static void remove_configured_device(int root,
                                     const struct device_settings *device) {
  struct device_target target = open_device_target(root, device->path);

  if (!target.error) {
    unlinkat(target.parent, target.name, 0);
    close(target.parent);
  }
}

enum error_code dp_create_devices(int root,
                                  const struct device_settings *devices,
                                  size_t count) {
  bool created[PROCESS_DEVICE_MAX] = {0};
  enum error_code error = ERROR_NONE;
  size_t index;

  if (root < 0 || count > PROCESS_DEVICE_MAX ||
      (count != 0 && devices == NULL))
    return ERROR_INVALID_ARGUMENT;
  for (index = 0; index < count; index++) {
    if (!valid_device(&devices[index]))
      return ERROR_DEVICE_CONFIG;
  }
  for (index = 0; index < count && !error; index++)
    error = create_configured_device(root, &devices[index], &created[index]);
  if (error) {
    while (index > 0) {
      index--;
      if (created[index])
        remove_configured_device(root, &devices[index]);
    }
  }
  return error;
}
