#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <systemd/sd-bus.h>

#include "yaoci/dp.h"

#define SYSTEMD_DESTINATION "org.freedesktop.systemd1"
#define SYSTEMD_MANAGER_PATH "/org/freedesktop/systemd1"
#define SYSTEMD_MANAGER_INTERFACE "org.freedesktop.systemd1.Manager"
#define SYSTEMD_UNIT_INTERFACE "org.freedesktop.systemd1.Unit"
#define DBUS_PROPERTIES_INTERFACE "org.freedesktop.DBus.Properties"
#define SYSTEMD_CALL_TIMEOUT_US (2ULL * 1000ULL * 1000ULL)
#define SYSTEMD_WAIT_ATTEMPTS 40
#define SYSTEMD_WAIT_US (50ULL * 1000ULL)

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
                                   pid_t process) {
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
  for (index = 0; result >= 0 && index < sizeof(accounting) / sizeof(*accounting);
       index++)
    result = append_boolean_property(message, accounting[index], true);
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  return result;
}

/** Ask systemd to create one transient scope around a process. */
static enum error_code start_scope(sd_bus *bus, const char *unit,
                                   const char *slice, pid_t process) {
  sd_bus_error bus_error = SD_BUS_ERROR_NULL;
  sd_bus_message *message = NULL;
  sd_bus_message *reply = NULL;
  enum error_code error = ERROR_NONE;
  int result;

  result = sd_bus_message_new_method_call(
      bus, &message, SYSTEMD_DESTINATION, SYSTEMD_MANAGER_PATH,
      SYSTEMD_MANAGER_INTERFACE, "StartTransientUnit");
  if (result >= 0)
    result = sd_bus_message_append(message, "ss", unit, "fail");
  if (result >= 0)
    result = append_scope_properties(message, slice, process);
  if (result >= 0)
    result = sd_bus_message_open_container(message, 'a', "(sa(sv))");
  if (result >= 0)
    result = sd_bus_message_close_container(message);
  if (result >= 0)
    result = sd_bus_call(bus, message, SYSTEMD_CALL_TIMEOUT_US, &bus_error,
                         &reply);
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
    error = ERROR_CGROUP_VERIFY;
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
                              &reply, "ss", SYSTEMD_UNIT_INTERFACE, property);
  if (result >= 0)
    result = sd_bus_message_enter_container(reply, 'v', "s");
  if (result >= 0)
    result = sd_bus_message_read(reply, "s", &borrowed);
  if (result < 0 || borrowed == NULL || strlen(borrowed) >= capacity)
    error = ERROR_CGROUP_VERIFY;
  else
    memcpy(value, borrowed, strlen(borrowed) + 1);
  sd_bus_message_unref(reply);
  sd_bus_error_free(&bus_error);
  return error;
}

/** Wait for systemd to publish the scope's resolved cgroup path. */
static enum error_code wait_for_scope(sd_bus *bus, const char *unit,
                                      char path[PATH_MAX]) {
  unsigned attempt;

  for (attempt = 0; attempt < SYSTEMD_WAIT_ATTEMPTS; attempt++) {
    char object[PATH_MAX];
    char control_group[PATH_MAX];

    if (!get_unit(bus, unit, object, sizeof(object)) &&
        !get_string_property(bus, object, "ControlGroup", control_group,
                             sizeof(control_group)) &&
        control_group[0] != '\0') {
      const char *normalized = control_group;

      while (*normalized == '/')
        normalized++;
      if (*normalized != '\0' && strlen(normalized) < PATH_MAX) {
        memcpy(path, normalized, strlen(normalized) + 1);
        return ERROR_NONE;
      }
    }
    if (sd_bus_wait(bus, SYSTEMD_WAIT_US) < 0 || sd_bus_process(bus, NULL) < 0)
      return ERROR_CGROUP_MANAGER;
  }
  return ERROR_CGROUP_VERIFY;
}

struct dp_systemd_scope dp_systemd_scope_start(const char *unit,
                                               const char *slice,
                                               pid_t process) {
  struct dp_systemd_scope result = {0};
  sd_bus *bus = NULL;

  if (unit == NULL || *unit == '\0' || slice == NULL || *slice == '\0' ||
      process <= 0 || (uint64_t)process > UINT32_MAX) {
    result.error = ERROR_INVALID_ARGUMENT;
    return result;
  }
  if (sd_bus_open_system(&bus) < 0) {
    result.error = ERROR_CGROUP_MANAGER;
    return result;
  }
  result.error = start_scope(bus, unit, slice, process);
  if (!result.error) {
    result.created = true;
    result.error = wait_for_scope(bus, unit, result.path);
  }
  sd_bus_unref(bus);
  return result;
}

/** Issue StopUnit and accept an already-collected scope as success. */
static enum error_code stop_scope(sd_bus *bus, const char *unit) {
  sd_bus_error bus_error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  enum error_code error = ERROR_NONE;
  int result;

  result = sd_bus_call_method(bus, SYSTEMD_DESTINATION, SYSTEMD_MANAGER_PATH,
                              SYSTEMD_MANAGER_INTERFACE, "StopUnit", &bus_error,
                              &reply, "ss", unit, "replace");
  if (result < 0 &&
      !sd_bus_error_has_name(&bus_error,
                             "org.freedesktop.systemd1.NoSuchUnit"))
    error = ERROR_CGROUP_REMOVE;
  sd_bus_message_unref(reply);
  sd_bus_error_free(&bus_error);
  return error;
}

/** Wait until a stopped scope becomes inactive or is collected. */
static enum error_code wait_for_stop(sd_bus *bus, const char *unit) {
  unsigned attempt;

  for (attempt = 0; attempt < SYSTEMD_WAIT_ATTEMPTS; attempt++) {
    char object[PATH_MAX];
    char state[32];

    if (get_unit(bus, unit, object, sizeof(object)))
      return ERROR_NONE;
    if (!get_string_property(bus, object, "ActiveState", state,
                             sizeof(state)) &&
        (strcmp(state, "inactive") == 0 || strcmp(state, "failed") == 0))
      return ERROR_NONE;
    if (sd_bus_wait(bus, SYSTEMD_WAIT_US) < 0 || sd_bus_process(bus, NULL) < 0)
      return ERROR_CGROUP_MANAGER;
  }
  return ERROR_CGROUP_REMOVE;
}

enum error_code dp_systemd_scope_stop(const char *unit) {
  sd_bus *bus = NULL;
  enum error_code error;

  if (unit == NULL || *unit == '\0')
    return ERROR_INVALID_ARGUMENT;
  if (sd_bus_open_system(&bus) < 0)
    return ERROR_CGROUP_MANAGER;
  error = stop_scope(bus, unit);
  if (!error)
    error = wait_for_stop(bus, unit);
  sd_bus_unref(bus);
  return error;
}
