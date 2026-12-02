#include <stdio.h>
#include <string.h>

#include "cgroup.h"

#define CGROUP_ROOT "/sys/fs/cgroup"
#define CGROUP_EMPTY_TIMEOUT_MS 5000U

/** Return whether text is safe inside a systemd unit name. */
static bool valid_unit_field(const char *text, size_t length) {
  size_t index;

  if (length == 0)
    return false;
  for (index = 0; index < length; index++) {
    char character = text[index];

    if (!(character >= 'a' && character <= 'z') &&
        !(character >= 'A' && character <= 'Z') &&
        !(character >= '0' && character <= '9') && character != '_' &&
        character != '-' && character != '.')
      return false;
  }
  return true;
}

/** Parse slice:prefix:name into the scope identity systemd expects. */
static enum error_code set_systemd_identity(struct cgroup_handle *handle,
                                            const char *path) {
  const char *first = strchr(path, ':');
  const char *second = first != NULL ? strchr(first + 1, ':') : NULL;
  size_t slice_length;
  size_t prefix_length;
  size_t name_length;
  int length;

  if (first == NULL || second == NULL || strchr(second + 1, ':') != NULL)
    return ERROR_CGROUP_CONFIG;
  slice_length = (size_t)(first - path);
  prefix_length = (size_t)(second - first - 1);
  name_length = strlen(second + 1);
  if ((slice_length != 0 && !valid_unit_field(path, slice_length)) ||
      !valid_unit_field(first + 1, prefix_length) ||
      !valid_unit_field(second + 1, name_length))
    return ERROR_CGROUP_CONFIG;
  if (slice_length == 0)
    memcpy(handle->slice, "system.slice", sizeof("system.slice"));
  else {
    if (slice_length >= sizeof(handle->slice) || slice_length < 6 ||
        memcmp(first - 6, ".slice", 6) != 0)
      return ERROR_CGROUP_CONFIG;
    memcpy(handle->slice, path, slice_length);
    handle->slice[slice_length] = '\0';
  }
  length = snprintf(handle->identity.unit, sizeof(handle->identity.unit),
                    "%.*s-%s.scope", (int)prefix_length, first + 1,
                    second + 1);
  return length < 0 || (size_t)length >= sizeof(handle->identity.unit)
             ? ERROR_CGROUP_CONFIG
             : ERROR_NONE;
}

/** Copy a cgroup path into its durable normalized representation. */
static enum error_code set_cgroup_path(struct cgroup_identity *identity,
                                       const char *path) {
  size_t length;

  while (*path == '/')
    path++;
  length = strlen(path);
  while (length > 0 && path[length - 1] == '/')
    length--;
  if (length == 0 || length >= sizeof(identity->path))
    return ERROR_CGROUP_CONFIG;
  memcpy(identity->path, path, length);
  identity->path[length] = '\0';
  return ERROR_NONE;
}

/** Return whether every requested resource has a kernel representation. */
static bool valid_resources(struct cgroup_resources resources) {
  return (!resources.task_limit_set || resources.task_limit >= -1) &&
         (!resources.memory_limit_set || resources.memory_limit >= -1) &&
         (!resources.memory_reservation_set ||
          resources.memory_reservation >= -1) &&
         (!resources.swap_limit_set || resources.swap_limit >= -1) &&
         (!resources.cpu_weight_set ||
          (resources.cpu_weight >= 1 && resources.cpu_weight <= 10000)) &&
         (!resources.cpu_quota_set || resources.cpu_quota == -1 ||
          resources.cpu_quota > 0) &&
         (!resources.cpu_period_set ||
          (resources.cpu_period >= 1000 &&
           resources.cpu_period <= 1000000)) &&
         (!resources.cpu_burst_set || !resources.cpu_quota_set ||
          resources.cpu_quota == -1 ||
          resources.cpu_burst <= (uint64_t)resources.cpu_quota) &&
         (!resources.cpu_idle_set || resources.cpu_idle == 0 ||
          resources.cpu_idle == 1) &&
         (resources.allowed_cpus == NULL || *resources.allowed_cpus != '\0') &&
         (resources.allowed_memory_nodes == NULL ||
          *resources.allowed_memory_nodes != '\0') &&
         resources.io.device_count <= CGROUP_IO_DEVICE_MAX &&
         resources.devices.rule_count <= CGROUP_DEVICE_RULE_MAX &&
         (!resources.io.weight_set ||
          (resources.io.weight >= 1 && resources.io.weight <= 10000));
}

/** Apply resources which must exist before a process joins the cgroup. */
static enum error_code apply_resources(struct cgroup_handle *handle) {
  enum error_code error;

  error = dp_cgroup_set_memory(handle->storage, &handle->resources);
  if (error)
    return error;
  error = dp_cgroup_set_cpu(handle->storage, &handle->resources);
  if (error)
    return error;
  error = dp_cgroup_set_io(handle->storage, &handle->resources);
  if (error)
    return error;
  error = dp_cgroup_set_devices(handle->storage, &handle->resources);
  if (error)
    return error;
  if (!handle->resources.task_limit_set)
    return ERROR_NONE;
  return dp_cgroup_set_task_limit(handle->storage,
                                  handle->resources.task_limit);
}

/** Roll back a filesystem cgroup whose resource setup did not complete. */
static void discard_prepared_cgroup(struct cgroup_handle *handle) {
  dp_cgroup_close(handle->storage);
  handle->storage.directory = -1;
  if (handle->identity.owned)
    dp_cgroup_remove(CGROUP_ROOT, handle->identity.path);
  handle->identity.owned = false;
}

/** Return whether any resource limit or device rule is configured. */
static bool resources_configured(const struct cgroup_resources *resources) {
  return resources->task_limit_set || resources->memory_limit_set ||
         resources->memory_reservation_set || resources->swap_limit_set ||
         resources->cpu_weight_set || resources->cpu_quota_set ||
         resources->cpu_period_set || resources->cpu_burst_set ||
         resources->cpu_idle_set || resources->allowed_cpus != NULL ||
         resources->allowed_memory_nodes != NULL || resources->io.weight_set ||
         resources->io.device_count != 0 || resources->devices.rule_count != 0;
}

/** Run without a cgroup: nothing is owned and later steps become no-ops. */
static void skip_cgroup(struct cgroup_handle *handle) {
  memset(handle->identity.path, 0, sizeof(handle->identity.path));
  memset(handle->identity.unit, 0, sizeof(handle->identity.unit));
  handle->identity.owned = false;
  handle->storage.directory = -1;
  handle->error = ERROR_NONE;
}

struct cgroup_handle prepare_cgroup(struct cgroup_settings settings) {
  struct cgroup_handle handle = {
      .resources = settings.resources, .storage = {.directory = -1}};

  handle.identity.manager = settings.manager;
  if (!valid_resources(settings.resources) ||
      (settings.path == NULL && resources_configured(&settings.resources))) {
    handle.error = ERROR_CGROUP_CONFIG;
    return handle;
  }
  if (settings.path == NULL)
    return handle;
  if (settings.manager == CGROUP_MANAGER_SYSTEMD) {
    handle.error = set_systemd_identity(&handle, settings.path);
    /* A scope needs the system bus, which a rootless runtime cannot use. */
    if (!handle.error && settings.rootless &&
        !resources_configured(&settings.resources))
      skip_cgroup(&handle);
    return handle;
  }
  handle.error = set_cgroup_path(&handle.identity, settings.path);
  if (handle.error)
    return handle;
  handle.storage = dp_cgroup_prepare(CGROUP_ROOT, handle.identity.path);
  handle.error = handle.storage.error;
  /* Without delegation a rootless user cannot make one; limits would be lost. */
  if (handle.error && settings.rootless &&
      !resources_configured(&settings.resources)) {
    skip_cgroup(&handle);
    return handle;
  }
  handle.identity.owned = handle.storage.created;
  if (!handle.error)
    handle.error = apply_resources(&handle);
  if (handle.error && handle.storage.directory >= 0)
    discard_prepared_cgroup(&handle);
  return handle;
}

enum error_code join_cgroup(struct cgroup_handle *handle, pid_t process) {
  struct dp_systemd_scope scope;

  if (handle == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (handle->identity.path[0] == '\0' && handle->identity.unit[0] == '\0')
    return ERROR_NONE;
  if (handle->identity.manager == CGROUP_MANAGER_SYSTEMD) {
    scope = dp_systemd_scope_start(handle->identity.unit, handle->slice, process,
                                   &handle->resources);
    handle->identity.owned = scope.created;
    if (scope.error)
      return scope.error;
    if (strlen(scope.path) >= sizeof(handle->identity.path))
      return ERROR_CGROUP_SCOPE_PATH;
    memcpy(handle->identity.path, scope.path, strlen(scope.path) + 1);
    handle->storage = dp_cgroup_open(CGROUP_ROOT, handle->identity.path);
    if (handle->storage.error)
      return ERROR_CGROUP_OPEN;
    handle->error = dp_cgroup_set_cpu(handle->storage, &handle->resources);
    if (handle->error)
      return handle->error;
    handle->error = dp_cgroup_set_io(handle->storage, &handle->resources);
    if (handle->error)
      return handle->error;
    handle->error =
        dp_cgroup_set_devices(handle->storage, &handle->resources);
    if (handle->error)
      return handle->error;
    return dp_cgroup_wait_process(handle->storage, process, 500);
  }
  return dp_cgroup_join(handle->storage, process);
}

void close_cgroup(struct cgroup_handle *handle) {
  if (handle == NULL)
    return;
  dp_cgroup_close(handle->storage);
  handle->storage.directory = -1;
}

enum error_code remove_cgroup(struct cgroup_identity cgroup) {
  enum error_code error;

  if (!cgroup.owned)
    return ERROR_NONE;
  if (cgroup.manager == CGROUP_MANAGER_SYSTEMD)
    return cgroup.unit[0] == '\0' ? ERROR_CGROUP_CONFIG
                                  : dp_systemd_scope_stop(cgroup.unit);
  if (cgroup.path[0] == '\0')
    return ERROR_CGROUP_CONFIG;
  error = dp_cgroup_wait_empty(CGROUP_ROOT, cgroup.path,
                               CGROUP_EMPTY_TIMEOUT_MS);
  return error ? error : dp_cgroup_remove_tree(CGROUP_ROOT, cgroup.path);
}

enum error_code signal_cgroup(struct cgroup_identity cgroup, int signal) {
  if (!cgroup.owned || cgroup.path[0] == '\0')
    return ERROR_CGROUP_NOT_OWNED;
  if (cgroup.manager != CGROUP_MANAGER_FILESYSTEM &&
      cgroup.manager != CGROUP_MANAGER_SYSTEMD)
    return ERROR_CGROUP_MANAGER;
  return dp_cgroup_signal_tree(CGROUP_ROOT, cgroup.path, signal);
}
