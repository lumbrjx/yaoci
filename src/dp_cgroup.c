#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

#define CGROUP_PROCESSES "cgroup.procs"
#define CGROUP_TASK_LIMIT "pids.max"
#define CGROUP_V2_MARKER "cgroup.controllers"

/** Open and validate a cgroup-v2 hierarchy root. */
static struct dp_fd_result open_cgroup_root(const char *root) {
  int marker;
  int descriptor;

  if (root == NULL || *root == '\0')
    return (struct dp_fd_result){-1, ERROR_INVALID_ARGUMENT};
  descriptor = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor == -1)
    return (struct dp_fd_result){-1, ERROR_CGROUP_CREATE};
  marker = openat(descriptor, CGROUP_V2_MARKER,
                  O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (marker == -1) {
    close(descriptor);
    return (struct dp_fd_result){-1, ERROR_CGROUP_CREATE};
  }
  if (close(marker) == -1) {
    close(descriptor);
    return (struct dp_fd_result){-1, ERROR_CGROUP_CREATE};
  }
  return (struct dp_fd_result){descriptor, ERROR_NONE};
}

/** Read one safe cgroup path component and advance its cursor. */
static enum error_code next_component(const char **cursor,
                                      char component[NAME_MAX + 1]) {
  size_t length = 0;

  while (**cursor == '/')
    (*cursor)++;
  while ((*cursor)[length] != '\0' && (*cursor)[length] != '/')
    length++;
  if (length == 0 || length > NAME_MAX)
    return ERROR_CGROUP_CONFIG;
  memcpy(component, *cursor, length);
  component[length] = '\0';
  *cursor += length;
  if (strcmp(component, ".") == 0 || strcmp(component, "..") == 0)
    return ERROR_CGROUP_CONFIG;
  return ERROR_NONE;
}

/** Return whether no further cgroup path component remains. */
static bool path_complete(const char *cursor) {
  while (*cursor == '/')
    cursor++;
  return *cursor == '\0';
}

/** Create or open one cgroup directory without following symbolic links. */
static struct dp_fd_result open_component(int parent, const char *name,
                                          bool *created) {
  int descriptor;

  *created = mkdirat(parent, name, 0755) == 0;
  if (!*created && errno != EEXIST)
    return (struct dp_fd_result){-1, ERROR_CGROUP_CREATE};
  descriptor =
      openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor == -1) {
    if (*created)
      unlinkat(parent, name, AT_REMOVEDIR);
    return (struct dp_fd_result){-1, ERROR_CGROUP_CREATE};
  }
  return (struct dp_fd_result){descriptor, ERROR_NONE};
}

struct dp_cgroup dp_cgroup_prepare(const char *root, const char *path) {
  struct dp_cgroup result = {.directory = -1};
  struct dp_fd_result current;
  const char *cursor = path;
  char component[NAME_MAX + 1];

  if (path == NULL || *path == '\0' || path_complete(path)) {
    result.error = ERROR_CGROUP_CONFIG;
    return result;
  }
  current = open_cgroup_root(root);
  if (current.error) {
    result.error = current.error;
    return result;
  }
  while (!path_complete(cursor)) {
    struct dp_fd_result next;
    bool created;

    result.error = next_component(&cursor, component);
    if (result.error)
      break;
    next = open_component(current.descriptor, component, &created);
    if (next.error) {
      result.error = next.error;
      break;
    }
    close(current.descriptor);
    current = next;
    if (path_complete(cursor))
      result.created = created;
  }
  if (result.error) {
    close(current.descriptor);
    return result;
  }
  result.directory = current.descriptor;
  return result;
}

struct dp_cgroup dp_cgroup_open(const char *root, const char *path) {
  struct dp_cgroup result = {.directory = -1};
  struct dp_fd_result current;
  const char *cursor = path;
  char component[NAME_MAX + 1];

  if (path == NULL || *path == '\0' || path_complete(path)) {
    result.error = ERROR_CGROUP_CONFIG;
    return result;
  }
  current = open_cgroup_root(root);
  if (current.error) {
    result.error = current.error;
    return result;
  }
  while (!path_complete(cursor)) {
    struct dp_fd_result next;

    result.error = next_component(&cursor, component);
    if (result.error)
      break;
    next.descriptor = openat(current.descriptor, component,
                             O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (next.descriptor == -1)
      next.error = errno == ENOENT ? ERROR_CGROUP_OPEN : ERROR_CGROUP_CREATE;
    else
      next.error = ERROR_NONE;
    close(current.descriptor);
    if (next.error) {
      result.error = next.error;
      return result;
    }
    current = next;
  }
  if (result.error) {
    close(current.descriptor);
    return result;
  }
  result.directory = current.descriptor;
  return result;
}

/** Replace one cgroup-v2 control with a complete validated value. */
static enum error_code write_control(struct dp_cgroup cgroup, const char *name,
                                     const char *value, size_t length) {
  struct dp_fd_io written;
  enum error_code error = ERROR_NONE;
  int descriptor;

  if (cgroup.directory < 0 || name == NULL || value == NULL || length == 0)
    return ERROR_INVALID_ARGUMENT;
  descriptor = openat(cgroup.directory, name,
                      O_WRONLY | O_TRUNC | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor == -1)
    return ERROR_CGROUP_RESOURCES;
  written = dp_write(descriptor, value, length);
  if (written.error || written.size != length)
    error = ERROR_CGROUP_RESOURCES;
  if (close(descriptor) == -1 && !error)
    error = ERROR_CGROUP_RESOURCES;
  return error;
}

/** Write one cgroup-v2 byte or task limit using numeric or max syntax. */
static enum error_code write_limit(struct dp_cgroup cgroup, const char *name,
                                   int64_t limit) {
  char value[32];
  int length;

  if (limit < -1)
    return ERROR_INVALID_ARGUMENT;
  if (limit == -1)
    length = snprintf(value, sizeof(value), "max");
  else
    length = snprintf(value, sizeof(value), "%" PRId64, limit);
  if (length < 0 || (size_t)length >= sizeof(value))
    return ERROR_CGROUP_RESOURCES;
  return write_control(cgroup, name, value, (size_t)length);
}

/** Write one unsigned cgroup-v2 control value. */
static enum error_code write_unsigned(struct dp_cgroup cgroup,
                                      const char *name, uint64_t value) {
  char text[32];
  int length = snprintf(text, sizeof(text), "%" PRIu64, value);

  if (length < 0 || (size_t)length >= sizeof(text))
    return ERROR_CGROUP_RESOURCES;
  return write_control(cgroup, name, text, (size_t)length);
}

/** Write the OCI task limit to pids.max. */
enum error_code dp_cgroup_set_task_limit(struct dp_cgroup cgroup,
                                         int64_t limit) {
  return write_limit(cgroup, CGROUP_TASK_LIMIT, limit);
}

/** Apply configured cgroup-v2 memory controls in a stable order. */
enum error_code
dp_cgroup_set_memory(struct dp_cgroup cgroup,
                     const struct cgroup_resources *resources) {
  enum error_code error = ERROR_NONE;

  if (cgroup.directory < 0 || resources == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (resources->memory_reservation_set)
    error = write_limit(cgroup, "memory.low",
                        resources->memory_reservation);
  if (!error && resources->memory_limit_set)
    error = write_limit(cgroup, "memory.max", resources->memory_limit);
  if (!error && resources->swap_limit_set)
    error = write_limit(cgroup, "memory.swap.max", resources->swap_limit);
  return error;
}

/** Write cpu.max using OCI's quota and the default or requested period. */
static enum error_code set_cpu_bandwidth(
    struct dp_cgroup cgroup, const struct cgroup_resources *resources) {
  const uint64_t default_period = 100000;
  uint64_t period = resources->cpu_period_set ? resources->cpu_period
                                               : default_period;
  char value[64];
  int length;

  if (!resources->cpu_quota_set && !resources->cpu_period_set)
    return ERROR_NONE;
  if (resources->cpu_quota_set && resources->cpu_quota != -1)
    length = snprintf(value, sizeof(value), "%" PRId64 " %" PRIu64,
                      resources->cpu_quota, period);
  else
    length = snprintf(value, sizeof(value), "max %" PRIu64, period);
  if (length < 0 || (size_t)length >= sizeof(value))
    return ERROR_CGROUP_RESOURCES;
  return write_control(cgroup, "cpu.max", value, (size_t)length);
}

/** Validate backend-independent CPU values before touching the cgroup. */
static bool valid_cpu_resources(const struct cgroup_resources *resources) {
  return (!resources->cpu_weight_set ||
          (resources->cpu_weight >= 1 && resources->cpu_weight <= 10000)) &&
         (!resources->cpu_quota_set || resources->cpu_quota == -1 ||
          resources->cpu_quota > 0) &&
         (!resources->cpu_period_set ||
          (resources->cpu_period >= 1000 &&
           resources->cpu_period <= 1000000)) &&
         (!resources->cpu_burst_set || !resources->cpu_quota_set ||
          resources->cpu_quota == -1 ||
          resources->cpu_burst <= (uint64_t)resources->cpu_quota) &&
         (!resources->cpu_idle_set || resources->cpu_idle == 0 ||
          resources->cpu_idle == 1) &&
         (resources->allowed_cpus == NULL ||
          *resources->allowed_cpus != '\0') &&
         (resources->allowed_memory_nodes == NULL ||
          *resources->allowed_memory_nodes != '\0');
}

/** Apply configured cgroup-v2 CPU controls in dependency-safe order. */
enum error_code
dp_cgroup_set_cpu(struct dp_cgroup cgroup,
                  const struct cgroup_resources *resources) {
  enum error_code error = ERROR_NONE;

  if (cgroup.directory < 0 || resources == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (!valid_cpu_resources(resources))
    return ERROR_CGROUP_CONFIG;
  if (resources->allowed_memory_nodes != NULL)
    error = write_control(cgroup, "cpuset.mems",
                          resources->allowed_memory_nodes,
                          strlen(resources->allowed_memory_nodes));
  if (!error && resources->allowed_cpus != NULL)
    error = write_control(cgroup, "cpuset.cpus", resources->allowed_cpus,
                          strlen(resources->allowed_cpus));
  if (!error && resources->cpu_weight_set)
    error = write_unsigned(cgroup, "cpu.weight", resources->cpu_weight);
  if (!error)
    error = set_cpu_bandwidth(cgroup, resources);
  if (!error && resources->cpu_burst_set)
    error = write_unsigned(cgroup, "cpu.max.burst", resources->cpu_burst);
  if (!error && resources->cpu_idle_set)
    error = write_limit(cgroup, "cpu.idle", resources->cpu_idle);
  return error;
}

/** Return whether normalized block-I/O controls are internally consistent. */
static bool valid_io_resources(const struct cgroup_io_resources *io) {
  size_t index;

  if (io->device_count > CGROUP_IO_DEVICE_MAX ||
      (io->weight_set && (io->weight < 1 || io->weight > 10000)))
    return false;
  for (index = 0; index < io->device_count; index++) {
    const struct cgroup_io_device *device = &io->devices[index];

    if ((!device->weight_set && !device->read_bps_set &&
         !device->write_bps_set && !device->read_iops_set &&
         !device->write_iops_set) ||
        (device->weight_set &&
         (device->weight < 1 || device->weight > 10000)) ||
        (device->read_bps_set && device->read_bps == 0) ||
        (device->write_bps_set && device->write_bps == 0) ||
        (device->read_iops_set && device->read_iops == 0) ||
        (device->write_iops_set && device->write_iops == 0))
      return false;
  }
  return true;
}

/** Write one default or per-device entry to io.weight. */
static enum error_code set_io_weight(struct dp_cgroup cgroup,
                                     const char *device, uint64_t weight) {
  char value[64];
  int length = snprintf(value, sizeof(value), "%s %" PRIu64, device, weight);

  if (length < 0 || (size_t)length >= sizeof(value))
    return ERROR_CGROUP_RESOURCES;
  return write_control(cgroup, "io.weight", value, (size_t)length);
}

/** Append one named limit to an io.max command. */
static int append_io_limit(char *value, size_t capacity, int length,
                           const char *name, uint64_t limit) {
  int added;

  if (length < 0 || (size_t)length >= capacity)
    return -1;
  added = snprintf(value + length, capacity - (size_t)length, " %s=%" PRIu64,
                   name, limit);
  if (added < 0 || (size_t)added >= capacity - (size_t)length)
    return -1;
  return length + added;
}

/** Write all throughput limits for one device as one io.max command. */
static enum error_code set_io_limits(struct dp_cgroup cgroup,
                                     const struct cgroup_io_device *device) {
  char value[192];
  int length = snprintf(value, sizeof(value), "%" PRIu32 ":%" PRIu32,
                        device->major, device->minor);

  if (device->read_bps_set)
    length = append_io_limit(value, sizeof(value), length, "rbps",
                             device->read_bps);
  if (device->write_bps_set)
    length = append_io_limit(value, sizeof(value), length, "wbps",
                             device->write_bps);
  if (device->read_iops_set)
    length = append_io_limit(value, sizeof(value), length, "riops",
                             device->read_iops);
  if (device->write_iops_set)
    length = append_io_limit(value, sizeof(value), length, "wiops",
                             device->write_iops);
  if (length < 0 || (size_t)length >= sizeof(value))
    return ERROR_CGROUP_RESOURCES;
  return write_control(cgroup, "io.max", value, (size_t)length);
}

/** Apply normalized block-I/O weights and device throughput limits. */
enum error_code
dp_cgroup_set_io(struct dp_cgroup cgroup,
                 const struct cgroup_resources *resources) {
  const struct cgroup_io_resources *io;
  enum error_code error = ERROR_NONE;
  size_t index;

  if (cgroup.directory < 0 || resources == NULL)
    return ERROR_INVALID_ARGUMENT;
  io = &resources->io;
  if (!valid_io_resources(io))
    return ERROR_CGROUP_CONFIG;
  if (io->weight_set)
    error = set_io_weight(cgroup, "default", io->weight);
  for (index = 0; !error && index < io->device_count; index++) {
    const struct cgroup_io_device *device = &io->devices[index];
    char identity[32];
    int length;

    if (device->weight_set) {
      length = snprintf(identity, sizeof(identity), "%" PRIu32 ":%" PRIu32,
                        device->major, device->minor);
      if (length < 0 || (size_t)length >= sizeof(identity))
        error = ERROR_CGROUP_RESOURCES;
      else
        error = set_io_weight(cgroup, identity, device->weight);
    }
    if (!error && (device->read_bps_set || device->write_bps_set ||
                   device->read_iops_set || device->write_iops_set))
      error = set_io_limits(cgroup, device);
  }
  return error;
}

/** Return whether one cgroup.procs stream contains the requested PID. */
static bool contains_process(int descriptor, pid_t process,
                             enum error_code *error) {
  char buffer[256];
  long value = 0;
  bool digits = false;
  ssize_t size;
  unsigned interruptions = 0;

  while ((size = read(descriptor, buffer, sizeof(buffer))) != 0) {
    ssize_t index;

    if (size < 0) {
      if (errno == EINTR && ++interruptions < 3)
        continue;
      *error = ERROR_CGROUP_VERIFY;
      return false;
    }
    interruptions = 0;
    for (index = 0; index < size; index++) {
      unsigned char character = (unsigned char)buffer[index];

      if (isdigit(character)) {
        if (value > (LONG_MAX - (character - '0')) / 10) {
          *error = ERROR_CGROUP_VERIFY;
          return false;
        }
        value = value * 10 + character - '0';
        digits = true;
      } else if (isspace(character) && digits) {
        if (value == (long)process)
          return true;
        value = 0;
        digits = false;
      } else if (!isspace(character)) {
        *error = ERROR_CGROUP_VERIFY;
        return false;
      }
    }
  }
  return digits && value == (long)process;
}

enum error_code dp_cgroup_join(struct dp_cgroup cgroup, pid_t process) {
  char record[32];
  struct dp_fd_io written;
  enum error_code error = ERROR_NONE;
  int descriptor;
  int length;

  if (cgroup.directory < 0 || process <= 0)
    return ERROR_INVALID_ARGUMENT;
  descriptor = openat(cgroup.directory, CGROUP_PROCESSES,
                      O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor == -1)
    return ERROR_CGROUP_JOIN;
  length = snprintf(record, sizeof(record), "%ld\n", (long)process);
  if (length < 0 || (size_t)length >= sizeof(record))
    error = ERROR_CGROUP_JOIN;
  if (!error) {
    written = dp_write(descriptor, record, (size_t)length);
    if (written.error || written.size != (size_t)length)
      error = ERROR_CGROUP_JOIN;
  }
  if (close(descriptor) == -1 && !error)
    error = ERROR_CGROUP_JOIN;
  if (error)
    return error;
  return dp_cgroup_has_process(cgroup, process);
}

enum error_code dp_cgroup_has_process(struct dp_cgroup cgroup, pid_t process) {
  enum error_code error = ERROR_NONE;
  int descriptor;

  if (cgroup.directory < 0 || process <= 0)
    return ERROR_INVALID_ARGUMENT;
  descriptor = openat(cgroup.directory, CGROUP_PROCESSES,
                      O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor == -1)
    return ERROR_CGROUP_VERIFY;
  if (!contains_process(descriptor, process, &error) && !error)
    error = ERROR_CGROUP_MEMBERSHIP;
  if (close(descriptor) == -1 && !error)
    error = ERROR_CGROUP_VERIFY;
  return error;
}

/** Return monotonic milliseconds for a bounded membership check. */
static long long cgroup_now_ms(void) {
  struct timespec now;

  if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    return -1;
  return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

enum error_code dp_cgroup_wait_process(struct dp_cgroup cgroup, pid_t process,
                                      unsigned timeout_ms) {
  const struct timespec pause = {.tv_nsec = 10 * 1000 * 1000};
  long long start = cgroup_now_ms();
  long long current;
  enum error_code error;

  if (start < 0)
    return ERROR_CGROUP_VERIFY;
  do {
    error = dp_cgroup_has_process(cgroup, process);
    if (error != ERROR_CGROUP_MEMBERSHIP)
      return error;
    current = cgroup_now_ms();
    if (current < 0)
      return ERROR_CGROUP_VERIFY;
    if (current - start >= timeout_ms)
      return ERROR_CGROUP_MEMBERSHIP;
    if (nanosleep(&pause, NULL) == -1 && errno != EINTR)
      return ERROR_CGROUP_VERIFY;
  } while (true);
}

/** Open every existing component before a final cgroup name. */
static struct dp_fd_result open_parent(int root, const char *path,
                                       char name[NAME_MAX + 1]) {
  struct dp_fd_result current = {root, ERROR_NONE};
  const char *cursor = path;

  while (!path_complete(cursor)) {
    char component[NAME_MAX + 1];
    struct dp_fd_result next;

    current.error = next_component(&cursor, component);
    if (current.error) {
      if (current.descriptor != root)
        close(current.descriptor);
      return current;
    }
    if (path_complete(cursor)) {
      memcpy(name, component, strlen(component) + 1);
      return current;
    }
    next.descriptor = openat(current.descriptor, component,
                             O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    next.error = next.descriptor == -1 ? ERROR_CGROUP_REMOVE : ERROR_NONE;
    if (current.descriptor != root)
      close(current.descriptor);
    if (next.error)
      return next;
    current = next;
  }
  current.error = ERROR_CGROUP_CONFIG;
  return current;
}

enum error_code dp_cgroup_remove(const char *root, const char *path) {
  struct dp_fd_result hierarchy;
  struct dp_fd_result parent;
  enum error_code error = ERROR_NONE;
  char name[NAME_MAX + 1];

  if (path == NULL || *path == '\0')
    return ERROR_INVALID_ARGUMENT;
  hierarchy = open_cgroup_root(root);
  if (hierarchy.error)
    return ERROR_CGROUP_REMOVE;
  parent = open_parent(hierarchy.descriptor, path, name);
  if (parent.error) {
    close(hierarchy.descriptor);
    return parent.error;
  }
  if (unlinkat(parent.descriptor, name, AT_REMOVEDIR) == -1 &&
      errno != ENOENT)
    error = ERROR_CGROUP_REMOVE;
  if (parent.descriptor != hierarchy.descriptor)
    close(parent.descriptor);
  if (close(hierarchy.descriptor) == -1 && !error)
    error = ERROR_CGROUP_REMOVE;
  return error;
}

void dp_cgroup_close(struct dp_cgroup cgroup) {
  if (cgroup.directory >= 0)
    close(cgroup.directory);
}
