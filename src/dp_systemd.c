#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

#define SYSTEMD_DESTINATION "org.freedesktop.systemd1"
#define SYSTEMD_MANAGER_PATH "/org/freedesktop/systemd1"
#define SYSTEMD_MANAGER_INTERFACE "org.freedesktop.systemd1.Manager"
#define SYSTEMD_SCOPE_INTERFACE "org.freedesktop.systemd1.Scope"
#define DBUS_PROPERTIES_INTERFACE "org.freedesktop.DBus.Properties"
#define SYSTEMD_CALL_TIMEOUT_US (2ULL * 1000ULL * 1000ULL)

/** One systemd job completion observed before or after its method reply. */
struct job_watch {
  const char *unit;
  char job[PATH_MAX];
  char result[32];
  bool received;
};

/** Record the completion signal for the unit whose job we requested. */
static int record_job(sd_bus_message *message, void *context,
                      sd_bus_error *unused) {
  struct job_watch *watch = context;
  const char *job;
  const char *unit;
  const char *result;
  uint32_t id;
  int status;

  (void)unused;
  status = sd_bus_message_read(message, "uoss", &id, &job, &unit, &result);
  if (status <= 0)
    return status < 0 ? status : -EINVAL;
  if (strcmp(unit, watch->unit) != 0)
    return 0;
  if (strlen(job) >= sizeof(watch->job) ||
      strlen(result) >= sizeof(watch->result))
    return -ENAMETOOLONG;
  memcpy(watch->job, job, strlen(job) + 1);
  memcpy(watch->result, result, strlen(result) + 1);
  watch->received = true;
  return 0;
}

/** Subscribe before requesting a job so fast completions are not missed. */
static int watch_jobs(sd_bus *bus, sd_bus_slot **slot,
                      struct job_watch *watch) {
  return sd_bus_match_signal(bus, slot, SYSTEMD_DESTINATION,
                             SYSTEMD_MANAGER_PATH, SYSTEMD_MANAGER_INTERFACE,
                             "JobRemoved", record_job, watch);
}

/** Read a monotonic deadline in microseconds. */
static long long now_us(void) {
  struct timespec now;

  if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    return -1;
  return (long long)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/** Connect to the system manager with bounded method-call delivery. */
static enum error_code open_manager_bus(sd_bus **bus) {
  if (sd_bus_open_system(bus) < 0)
    return ERROR_CGROUP_MANAGER;
  if (sd_bus_set_method_call_timeout(*bus, SYSTEMD_CALL_TIMEOUT_US) < 0) {
    sd_bus_unref(*bus);
    *bus = NULL;
    return ERROR_CGROUP_MANAGER;
  }
  return ERROR_NONE;
}

/** Confirm the exact requested job completed successfully by its deadline. */
static enum error_code wait_for_job(sd_bus *bus, struct job_watch *watch,
                                    const char *job, enum error_code failure) {
  long long start = now_us();
  long long current;
  long long remaining;
  int result;

  if (start < 0)
    return ERROR_CGROUP_MANAGER;
  while (!watch->received || strcmp(watch->job, job) != 0) {
    current = now_us();
    if (current < 0)
      return ERROR_CGROUP_MANAGER;
    remaining = start + SYSTEMD_CALL_TIMEOUT_US - current;
    if (remaining <= 0)
      return failure;
    result = sd_bus_process(bus, NULL);
    if (result < 0)
      return ERROR_CGROUP_MANAGER;
    if (result > 0)
      continue;
    if (sd_bus_wait(bus, (uint64_t)remaining) < 0)
      return ERROR_CGROUP_MANAGER;
  }
  return strcmp(watch->result, "done") == 0 ? ERROR_NONE : failure;
}

/** Append a named string property to a transient-unit request. */
static int append_string_property(sd_bus_message *message, const char *name,
                                  const char *value) {
  int result;

  result = sd_bus_message_open_container(message, 'r', "sv");
  if (result >= 0)
    result = sd_bus_message_append(message, "s", name);
  if (result >= 0)
    result = sd_bus_message_open_container(message, 'v', "s");
  if (result >= 0)
    result = sd_bus_message_append(message, "s", value);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  return result;
}

/** Append a named boolean property to a transient-unit request. */
static int append_boolean_property(sd_bus_message *message, const char *name,
                                   bool value) {
  int result;

  result = sd_bus_message_open_container(message, 'r', "sv");
  if (result >= 0)
    result = sd_bus_message_append(message, "s", name);
  if (result >= 0)
    result = sd_bus_message_open_container(message, 'v', "b");
  if (result >= 0)
    result = sd_bus_message_append(message, "b", value);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  return result;
}

/** Append a named unsigned 64-bit property to a transient unit request. */
static int append_unsigned_property(sd_bus_message *message, const char *name,
                                    uint64_t value) {
  int result;

  result = sd_bus_message_open_container(message, 'r', "sv");
  if (result >= 0)
    result = sd_bus_message_append(message, "s", name);
  if (result >= 0)
    result = sd_bus_message_open_container(message, 'v', "t");
  if (result >= 0)
    result = sd_bus_message_append(message, "t", value);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  return result;
}

/** Append cgroup controls translated into systemd scope properties. */
static int append_resources(sd_bus_message *message,
                            const struct cgroup_resources *resources) {
  int result = 0;

  if (resources == NULL)
    return 0;
  if (resources->cpu_weight_set)
    result = append_unsigned_property(message, "CPUWeight",
                                      resources->cpu_weight);
  if (result >= 0 && resources->io.weight_set)
    result = append_unsigned_property(message, "IOWeight",
                                      resources->io.weight);
  if (result >= 0 && resources->memory_reservation_set)
    result = append_unsigned_property(
        message, "MemoryLow",
        resources->memory_reservation == -1
            ? UINT64_MAX
            : (uint64_t)resources->memory_reservation);
  if (result >= 0 && resources->memory_limit_set)
    result = append_unsigned_property(
        message, "MemoryMax",
        resources->memory_limit == -1 ? UINT64_MAX
                                       : (uint64_t)resources->memory_limit);
  if (result >= 0 && resources->swap_limit_set)
    result = append_unsigned_property(
        message, "MemorySwapMax",
        resources->swap_limit == -1 ? UINT64_MAX
                                     : (uint64_t)resources->swap_limit);
  if (result >= 0 && resources->task_limit_set)
    result = append_unsigned_property(
        message, "TasksMax",
        resources->task_limit == -1 ? UINT64_MAX
                                     : (uint64_t)resources->task_limit);
  return result;
}

/** Append the initial process list to a transient scope request. */
static int append_process_property(sd_bus_message *message, pid_t process) {
  int result;

  result = sd_bus_message_open_container(message, 'r', "sv");
  if (result >= 0)
    result = sd_bus_message_append(message, "s", "PIDs");
  if (result >= 0)
    result = sd_bus_message_open_container(message, 'v', "au");
  if (result >= 0)
    result = sd_bus_message_open_container(message, 'a', "u");
  if (result >= 0)
    result = sd_bus_message_append(message, "u", (uint32_t)process);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  return result;
}

/** Build all properties required for a delegated container scope. */
static int append_scope_properties(sd_bus_message *message, const char *slice,
                                   pid_t process,
                                   const struct cgroup_resources *resources) {
  static const char *const accounting[] = {
      "CPUAccounting", "IOAccounting", "MemoryAccounting", "TasksAccounting"};
  size_t index;
  int result;

  result = sd_bus_message_open_container(message, 'a', "(sv)");
  if (result >= 0)
    result = append_string_property(message, "Description", "YAOCI container");
  if (result >= 0)
    result = append_string_property(message, "Slice", slice);
  if (result >= 0)
    result = append_process_property(message, process);
  if (result >= 0)
    result = append_boolean_property(message, "Delegate", true);
  if (result >= 0)
    result = append_boolean_property(message, "DefaultDependencies", false);
  if (result >= 0)
    result = append_string_property(message, "CollectMode", "inactive-or-failed");
  if (result >= 0)
    result = append_resources(message, resources);
  for (index = 0; result >= 0 && index < sizeof(accounting) / sizeof(*accounting);
       index++)
    result = append_boolean_property(message, accounting[index], true);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  return result;
}

/** Ask systemd to create one transient scope around a process. */
static enum error_code start_scope(sd_bus *bus, const char *unit,
                                   const char *slice, pid_t process,
                                   const struct cgroup_resources *resources,
                                   char job[PATH_MAX], bool *created) {
  sd_bus_error bus_error = SD_BUS_ERROR_NULL;
  sd_bus_message *message = NULL;
  sd_bus_message *reply = NULL;
  enum error_code error = ERROR_NONE;
  const char *borrowed = NULL;
  int result;

  result = sd_bus_message_new_method_call(
      bus, &message, SYSTEMD_DESTINATION, SYSTEMD_MANAGER_PATH,
      SYSTEMD_MANAGER_INTERFACE, "StartTransientUnit");
  if (result >= 0)
    result = sd_bus_message_append(message, "ss", unit, "fail");
  if (result >= 0)
    result = append_scope_properties(message, slice, process, resources);
  if (result >= 0)
    result = sd_bus_message_open_container(message, 'a', "(sa(sv))");
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  if (result >= 0)
    result = sd_bus_call(bus, message, SYSTEMD_CALL_TIMEOUT_US, &bus_error,
                         &reply);
  if (result >= 0)
    *created = true;
  if (result >= 0)
    result = sd_bus_message_read(reply, "o", &borrowed);
  if (result > 0 && borrowed != NULL && strlen(borrowed) < PATH_MAX)
    memcpy(job, borrowed, strlen(borrowed) + 1);
  else
    result = -EINVAL;
  if (result < 0)
    error = ERROR_CGROUP_CREATE;
  sd_bus_message_unref(reply);
  sd_bus_message_unref(message);
  sd_bus_error_free(&bus_error);
  return error;
}

/** Resolve the object path of an existing systemd unit. */
static enum error_code get_unit(sd_bus *bus, const char *unit, char *path,
                                size_t capacity) {
  sd_bus_error bus_error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  const char *borrowed = NULL;
  enum error_code error = ERROR_NONE;
  int result;

  result = sd_bus_call_method(bus, SYSTEMD_DESTINATION, SYSTEMD_MANAGER_PATH,
                              SYSTEMD_MANAGER_INTERFACE, "GetUnit", &bus_error,
                              &reply, "s", unit);
  if (result >= 0)
    result = sd_bus_message_read(reply, "o", &borrowed);
  if (result < 0 || borrowed == NULL || strlen(borrowed) >= capacity)
    error = ERROR_CGROUP_SCOPE_PATH;
  else
    memcpy(path, borrowed, strlen(borrowed) + 1);
  sd_bus_message_unref(reply);
  sd_bus_error_free(&bus_error);
  return error;
}

/** Read one string property without exposing sd-bus-owned storage. */
static enum error_code get_string_property(sd_bus *bus, const char *object,
                                           const char *property, char *value,
                                           size_t capacity) {
  sd_bus_error bus_error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  const char *borrowed = NULL;
  enum error_code error = ERROR_NONE;
  int result;

  result = sd_bus_call_method(bus, SYSTEMD_DESTINATION, object,
                              DBUS_PROPERTIES_INTERFACE, "Get", &bus_error,
                              &reply, "ss", SYSTEMD_SCOPE_INTERFACE, property);
  if (result >= 0)
    result = sd_bus_message_enter_container(reply, 'v', "s");
  if (result >= 0)
    result = sd_bus_message_read(reply, "s", &borrowed);
  if (result < 0 || borrowed == NULL || strlen(borrowed) >= capacity)
    error = ERROR_CGROUP_SCOPE_PATH;
  else
    memcpy(value, borrowed, strlen(borrowed) + 1);
  sd_bus_message_unref(reply);
  sd_bus_error_free(&bus_error);
  return error;
}

/** Resolve the scope's cgroup after its start job has completed. */
static enum error_code resolve_scope(sd_bus *bus, const char *unit,
                                     char path[PATH_MAX]) {
  char object[PATH_MAX];
  char control_group[PATH_MAX];
  const char *normalized;
  enum error_code error;

  error = get_unit(bus, unit, object, sizeof(object));
  if (error)
    return error;
  error = get_string_property(bus, object, "ControlGroup", control_group,
                              sizeof(control_group));
  if (error)
    return error;
  normalized = control_group;
  while (*normalized == '/')
    normalized++;
  if (*normalized == '\0')
    return ERROR_CGROUP_SCOPE_PATH;
  memcpy(path, normalized, strlen(normalized) + 1);
  return ERROR_NONE;
}

struct dp_systemd_scope dp_systemd_scope_start(const char *unit,
                                               const char *slice,
                                               pid_t process,
                                               const struct cgroup_resources *resources) {
  struct dp_systemd_scope result = {0};
  struct job_watch watch = {.unit = unit};
  sd_bus_slot *slot = NULL;
  sd_bus *bus = NULL;
  char job[PATH_MAX];

  if (unit == NULL || *unit == '\0' || slice == NULL || *slice == '\0' ||
      process <= 0 || (uint64_t)process > UINT32_MAX ||
      (resources != NULL && resources->task_limit_set &&
       resources->task_limit < -1) ||
      (resources != NULL && resources->memory_limit_set &&
       resources->memory_limit < -1) ||
      (resources != NULL && resources->memory_reservation_set &&
       resources->memory_reservation < -1) ||
      (resources != NULL && resources->swap_limit_set &&
       resources->swap_limit < -1)) {
    result.error = ERROR_INVALID_ARGUMENT;
    return result;
  }
  result.error = open_manager_bus(&bus);
  if (result.error)
    return result;
  if (watch_jobs(bus, &slot, &watch) < 0) {
    result.error = ERROR_CGROUP_MANAGER;
    sd_bus_unref(bus);
    return result;
  }
  result.error = start_scope(bus, unit, slice, process, resources, job,
                             &result.created);
  if (!result.error) {
    result.error = wait_for_job(bus, &watch, job, ERROR_CGROUP_JOB);
    if (!result.error)
      result.error = resolve_scope(bus, unit, result.path);
  }
  sd_bus_slot_unref(slot);
  sd_bus_unref(bus);
  return result;
}

/** Issue StopUnit and accept an already-collected scope as success. */
static enum error_code stop_scope(sd_bus *bus, const char *unit,
                                  char job[PATH_MAX]) {
  sd_bus_error bus_error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  const char *borrowed = NULL;
  enum error_code error = ERROR_NONE;
  int result;

  result = sd_bus_call_method(bus, SYSTEMD_DESTINATION, SYSTEMD_MANAGER_PATH,
                              SYSTEMD_MANAGER_INTERFACE, "StopUnit", &bus_error,
                              &reply, "ss", unit, "replace");
  if (result < 0 &&
      sd_bus_error_has_name(&bus_error,
                            "org.freedesktop.systemd1.NoSuchUnit"))
    job[0] = '\0';
  else if (result < 0)
    error = ERROR_CGROUP_REMOVE;
  else {
    result = sd_bus_message_read(reply, "o", &borrowed);
    if (result <= 0 || borrowed == NULL || strlen(borrowed) >= PATH_MAX)
      error = ERROR_CGROUP_REMOVE;
    else
      memcpy(job, borrowed, strlen(borrowed) + 1);
  }
  sd_bus_message_unref(reply);
  sd_bus_error_free(&bus_error);
  return error;
}

enum error_code dp_systemd_scope_stop(const char *unit) {
  struct job_watch watch = {.unit = unit};
  sd_bus_slot *slot = NULL;
  sd_bus *bus = NULL;
  enum error_code error;
  char job[PATH_MAX];

  if (unit == NULL || *unit == '\0')
    return ERROR_INVALID_ARGUMENT;
  error = open_manager_bus(&bus);
  if (error)
    return error;
  if (watch_jobs(bus, &slot, &watch) < 0) {
    sd_bus_unref(bus);
    return ERROR_CGROUP_MANAGER;
  }
  error = stop_scope(bus, unit, job);
  if (!error && job[0] != '\0')
    error = wait_for_job(bus, &watch, job, ERROR_CGROUP_REMOVE);
  sd_bus_slot_unref(slot);
  sd_bus_unref(bus);
  return error;
}
