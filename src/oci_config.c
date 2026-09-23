#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <ocispec/runtime_spec_schema_config_schema.h>

#include "yaoci/oci_config.h"
#include "yaoci/dp.h"

/** Validate a hostname without risking a change to the runtime's UTS state. */
static enum error_code validate_hostname(const oci_config *config) {
  size_t index;

  if (config->hostname == NULL || config->hostname[0] == '\0')
    return ERROR_NONE;
  if (strlen(config->hostname) > HOST_NAME_MAX || config->linux == NULL)
    return ERROR_HOSTNAME_CONFIG;
  if (config->linux->namespaces_len != 0 &&
      config->linux->namespaces == NULL)
    return ERROR_HOSTNAME_CONFIG;
  for (index = 0; index < config->linux->namespaces_len; index++) {
    runtime_spec_schema_defs_linux_namespace_reference *entry =
        config->linux->namespaces[index];

    if (entry != NULL && entry->type != NULL &&
        strcmp(entry->type, "uts") == 0)
      return ERROR_NONE;
  }
  return ERROR_HOSTNAME_CONFIG;
}

/** Require absolute paths without traversal for filesystem restrictions. */
static enum error_code validate_rule_paths(char *const *paths, size_t count) {
  size_t index;

  if (count != 0 && paths == NULL)
    return ERROR_MOUNT_CONFIG;
  for (index = 0; index < count; index++) {
    const char *path = paths[index];
    const char *part;

    if (path == NULL || path[0] != '/' || path[1] == '\0')
      return ERROR_MOUNT_CONFIG;
    part = path + 1;
    while (*part != '\0') {
      const char *end = strchr(part, '/');
      size_t length = end == NULL ? strlen(part) : (size_t)(end - part);

      if (length == 0 || length > NAME_MAX ||
          (length == 1 && part[0] == '.') ||
          (length == 2 && part[0] == '.' && part[1] == '.'))
        return ERROR_MOUNT_CONFIG;
      if (end == NULL)
        break;
      part = end + 1;
      if (*part == '\0')
        return ERROR_MOUNT_CONFIG;
    }
  }
  return ERROR_NONE;
}

/** Validate both OCI path-restriction lists before creating a child. */
static enum error_code validate_path_rules(const oci_config *config) {
  enum error_code error;

  if (config->linux == NULL)
    return ERROR_NONE;
  error = validate_rule_paths(config->linux->masked_paths,
                              config->linux->masked_paths_len);
  if (error)
    return error;
  return validate_rule_paths(config->linux->readonly_paths,
                             config->linux->readonly_paths_len);
}

/** Validate configured limits before any process resources are acquired. */
static enum error_code validate_limits(const oci_config *config) {
  size_t index;

  if (config->process->rlimits_len > PROCESS_LIMIT_MAX ||
      (config->process->rlimits_len != 0 && config->process->rlimits == NULL))
    return ERROR_PROCESS_LIMIT_CONFIG;
  for (index = 0; index < config->process->rlimits_len; index++) {
    runtime_spec_schema_config_schema_process_rlimits_element *entry =
        config->process->rlimits[index];
    struct process_limit limit;
    size_t previous;

    if (entry == NULL || entry->type == NULL || !entry->soft_present ||
        !entry->hard_present)
      return ERROR_PROCESS_LIMIT_CONFIG;
    limit = (struct process_limit){entry->type, entry->soft, entry->hard};
    if (dp_validate_limits(&limit, 1))
      return ERROR_PROCESS_LIMIT_CONFIG;
    for (previous = 0; previous < index; previous++) {
      if (strcmp(entry->type, config->process->rlimits[previous]->type) == 0)
        return ERROR_PROCESS_LIMIT_CONFIG;
    }
  }
  return ERROR_NONE;
}

/** Borrow all five named capability sets from the parsed configuration. */
static struct process_capabilities config_capabilities(
    const oci_config *config) {
  runtime_spec_schema_config_schema_process_capabilities *source =
      config->process->capabilities;
  struct process_capabilities result = {0};

  if (source == NULL)
    return result;
  result.configured = true;
  result.bounding = (struct capability_list){source->bounding,
                                              source->bounding_len};
  result.permitted = (struct capability_list){source->permitted,
                                               source->permitted_len};
  result.effective = (struct capability_list){source->effective,
                                               source->effective_len};
  result.inheritable = (struct capability_list){source->inheritable,
                                                 source->inheritable_len};
  result.ambient = (struct capability_list){source->ambient,
                                             source->ambient_len};
  return result;
}

/** Borrow and flatten the configured syscall policy into process settings. */
static struct seccomp_settings config_seccomp(const oci_config *config) {
  struct seccomp_settings result = {0};
  runtime_spec_schema_config_linux_seccomp *source;
  size_t rule_index;

  if (config->linux == NULL || config->linux->seccomp == NULL)
    return result;
  source = config->linux->seccomp;
  result.configured = true;
  result.default_action = source->default_action;
  result.default_errno = source->default_errno_ret;
  result.default_errno_present = source->default_errno_ret_present;
  result.architectures = source->architectures;
  result.architecture_count = source->architectures_len;
  result.flags = source->flags;
  result.flag_count = source->flags_len;
  result.listener_path = source->listener_path;
  result.listener_metadata = source->listener_metadata;
  result.rule_count = source->syscalls_len;
  if (result.rule_count > PROCESS_SECCOMP_RULE_MAX) {
    result.oversized = true;
    result.rule_count = PROCESS_SECCOMP_RULE_MAX;
  }
  for (rule_index = 0; rule_index < result.rule_count; rule_index++) {
    runtime_spec_schema_defs_linux_syscall *source_rule =
        source->syscalls != NULL ? source->syscalls[rule_index] : NULL;
    struct seccomp_rule *rule = &result.rules[rule_index];
    size_t argument_index;

    if (source_rule == NULL)
      continue;
    rule->names = source_rule->names;
    rule->name_count = source_rule->names_len;
    rule->action = source_rule->action;
    rule->errno_value = source_rule->errno_ret;
    rule->errno_present = source_rule->errno_ret_present;
    rule->argument_count = source_rule->args_len;
    if (rule->argument_count > PROCESS_SECCOMP_ARGUMENT_MAX) {
      result.oversized = true;
      rule->argument_count = PROCESS_SECCOMP_ARGUMENT_MAX;
    }
    for (argument_index = 0; argument_index < rule->argument_count;
         argument_index++) {
      runtime_spec_schema_defs_linux_syscall_arg *argument =
          source_rule->args != NULL ? source_rule->args[argument_index] : NULL;

      if (argument != NULL)
        rule->arguments[argument_index] =
            (struct seccomp_argument){argument->op, argument->index,
                                      argument->value, argument->value_two,
                                      argument->index_present,
                                      argument->value_present,
                                      argument->value_two_present};
    }
  }
  return result;
}

enum error_code load_config(const char *bundle, oci_config **config) {
  char *parse_error = NULL;
  struct dp_stream_result input;
  enum error_code close_error;

  if (config == NULL || bundle == NULL) {
    return ERROR_INVALID_ARGUMENT;
  }

  *config = NULL;

  input = dp_open_config(bundle);
  if (input.error)
    return input.error;
  *config = runtime_spec_schema_config_schema_parse_file_stream(input.stream, NULL,
                                                                &parse_error);
  close_error = dp_close_config(input.stream);
  free(parse_error);
  if (*config == NULL)
    return ERROR_CONFIG_PARSE;
  if (close_error) {
    free_config(*config);
    *config = NULL;
    return close_error;
  }
  return ERROR_NONE;
}

enum error_code validate_config(const oci_config *config) {
  enum error_code error;
  struct process_capabilities capabilities;
  struct seccomp_settings seccomp;
  size_t index;

  if (config == NULL) {
    return ERROR_CONFIG_MISSING;
  }
  if (config->oci_version == NULL || config->oci_version[0] != '1' ||
      config->oci_version[1] != '.') {
    return ERROR_UNSUPPORTED_OCI_VERSION;
  }
  if (config->root == NULL || config->root->path == NULL ||
      config->root->path[0] == '\0') {
    return ERROR_ROOT_PATH_REQUIRED;
  }
  if (config->process == NULL) {
    return ERROR_PROCESS_REQUIRED;
  }
  if (config->process->args_len == 0U || config->process->args == NULL ||
      config->process->args[0] == NULL || config->process->args[0][0] == '\0') {
    return ERROR_PROCESS_ARGS_REQUIRED;
  }
  if (config->process->cwd == NULL || config->process->cwd[0] != '/') {
    return ERROR_PROCESS_CWD_NOT_ABSOLUTE;
  }
  if (config->solaris != NULL || config->windows != NULL ||
      config->vm != NULL || config->zos != NULL || config->freebsd != NULL) {
    return ERROR_NON_LINUX_CONFIG;
  }
  if (config->mounts_len > PROCESS_MOUNT_MAX ||
      (config->mounts_len != 0 && config->mounts == NULL))
    return ERROR_MOUNT_CONFIG;
  for (index = 0; index < config->mounts_len; index++) {
    runtime_spec_schema_defs_mount *mount = config->mounts[index];

    if (mount == NULL || mount->destination == NULL ||
        mount->destination[0] != '/' || mount->type == NULL ||
        mount->type[0] == '\0' ||
        (mount->options_len != 0 && mount->options == NULL))
      return ERROR_MOUNT_CONFIG;
  }
  error = validate_hostname(config);
  if (error)
    return error;
  error = validate_limits(config);
  if (error)
    return error;
  capabilities = config_capabilities(config);
  error = dp_validate_capabilities(&capabilities);
  if (error)
    return error;
  seccomp = config_seccomp(config);
  error = dp_validate_seccomp(&seccomp);
  if (error)
    return error;
  return validate_path_rules(config);
}

void free_config(oci_config *config) {
  if (config != NULL)
    free_runtime_spec_schema_config_schema(config);
}

const char *config_version(const oci_config *config) {
  return config != NULL ? config->oci_version : NULL;
}

const char *config_rootfs(const oci_config *config) {
  if (config == NULL || config->root == NULL) {
    return NULL;
  }

  return config->root->path;
}

enum error_code resolve_rootfs(const char *bundle, const oci_config *config,
                               char path[PATH_MAX]) {
  struct dp_path_result resolved;
  const char *configured_path;

  if (bundle == NULL || config == NULL || path == NULL)
    return ERROR_INVALID_ARGUMENT;
  configured_path = config_rootfs(config);
  if (configured_path == NULL || *configured_path == '\0')
    return ERROR_ROOT_PATH_REQUIRED;
  resolved = dp_resolve_root(bundle, configured_path);
  if (!resolved.error)
    memcpy(path, resolved.path, sizeof(resolved.path));
  return resolved.error;
}

struct process_settings config_process(const oci_config *config) {
  struct process_settings settings = {0};

  if (config == NULL || config->process == NULL)
    return settings;
  settings.arguments = config->process->args;
  settings.environment = config->process->env;
  settings.directory = config->process->cwd;
  settings.hostname = config->hostname;
  settings.terminal = config->process->terminal;
  settings.no_new_privileges = config->process->no_new_privileges;
  settings.capabilities = config_capabilities(config);
  settings.seccomp = config_seccomp(config);
  settings.limit_count = config->process->rlimits_len;
  if (settings.limit_count > PROCESS_LIMIT_MAX)
    settings.limit_count = PROCESS_LIMIT_MAX;
  for (size_t index = 0; index < settings.limit_count; index++) {
    runtime_spec_schema_config_schema_process_rlimits_element *entry =
        config->process->rlimits[index];

    settings.limits[index] =
        (struct process_limit){entry->type, entry->soft, entry->hard};
  }
  if (config->linux != NULL) {
    size_t index;

    for (index = 0; index < config->linux->namespaces_len; index++) {
      const char *type = config->linux->namespaces[index]->type;

      if (strcmp(type, "mount") == 0)
        settings.namespaces |= DP_NAMESPACE_MOUNT;
      else if (strcmp(type, "uts") == 0)
        settings.namespaces |= DP_NAMESPACE_UTS;
      else if (strcmp(type, "ipc") == 0)
        settings.namespaces |= DP_NAMESPACE_IPC;
      else if (strcmp(type, "network") == 0)
        settings.namespaces |= DP_NAMESPACE_NETWORK;
      else if (strcmp(type, "cgroup") == 0)
        settings.namespaces |= DP_NAMESPACE_CGROUP;
      else if (strcmp(type, "time") == 0)
        settings.namespaces |= DP_NAMESPACE_TIME;
      else if (strcmp(type, "pid") == 0)
        settings.namespaces |= DP_NAMESPACE_PID;
      else if (strcmp(type, "user") == 0)
        settings.namespaces |= DP_NAMESPACE_USER;
    }
    settings.masked_paths = config->linux->masked_paths;
    settings.masked_path_count = config->linux->masked_paths_len;
    settings.readonly_paths = config->linux->readonly_paths;
    settings.readonly_path_count = config->linux->readonly_paths_len;
  }
  settings.mount_count = config->mounts_len;
  if (settings.mount_count > PROCESS_MOUNT_MAX)
    settings.mount_count = PROCESS_MOUNT_MAX;
  for (size_t index = 0; index < settings.mount_count; index++) {
    runtime_spec_schema_defs_mount *mount = config->mounts[index];

    settings.mounts[index].source = mount->source;
    settings.mounts[index].destination = mount->destination;
    settings.mounts[index].filesystem = mount->type;
    settings.mounts[index].options = mount->options;
    settings.mounts[index].option_count = mount->options_len;
  }
  if (config->process->user != NULL) {
    settings.user.uid = config->process->user->uid;
    settings.user.gid = config->process->user->gid;
    settings.user.groups = config->process->user->additional_gids;
    settings.user.group_count = config->process->user->additional_gids_len;
    settings.user.configured = true;
  }
  return settings;
}

/** Return whether a systemd path contains its three required fields. */
static bool valid_systemd_cgroup_path(const char *path) {
  unsigned separators = 0;

  while (*path != '\0') {
    if (*path == ':')
      separators++;
    path++;
  }
  return separators == 2;
}

/** Return whether a memory object requests a cgroup-v2 limit. */
static bool has_memory_limits(
    const runtime_spec_schema_config_linux_resources_memory *memory) {
  return memory != NULL &&
         (memory->limit_present || memory->reservation_present ||
          memory->swap_present);
}

/** Validate memory values and reject unsupported legacy controls. */
static enum error_code validate_memory(
    const runtime_spec_schema_config_linux_resources_memory *memory) {
  if (memory == NULL)
    return ERROR_NONE;
  if ((memory->limit_present && memory->limit < -1) ||
      (memory->reservation_present && memory->reservation < -1) ||
      (memory->swap_present && memory->swap < -1))
    return ERROR_CGROUP_CONFIG;
  if (memory->swap_present && memory->swap != -1 &&
      (!memory->limit_present ||
       (memory->limit >= 0 && memory->swap < memory->limit)))
    return ERROR_CGROUP_CONFIG;
  if (memory->kernel_present || memory->kernel_tcp_present ||
      memory->swappiness_present ||
      (memory->disable_oom_killer_present && memory->disable_oom_killer) ||
      (memory->use_hierarchy_present && !memory->use_hierarchy) ||
      (memory->check_before_update_present && memory->check_before_update))
    return ERROR_CGROUP_CONFIG;
  return ERROR_NONE;
}

/** Translate OCI's combined memory-plus-swap limit for cgroup v2. */
static int64_t swap_limit(
    const runtime_spec_schema_config_linux_resources_memory *memory) {
  if (memory->swap == -1 || !memory->limit_present || memory->limit == -1)
    return memory->swap;
  return memory->swap - memory->limit;
}

/** Return whether a CPU or NUMA list uses the kernel's range syntax. */
static bool valid_cpu_list(const char *list) {
  const char *cursor = list;

  if (list == NULL || *list == '\0')
    return true;
  while (*cursor != '\0') {
    if (*cursor < '0' || *cursor > '9')
      return false;
    while (*cursor >= '0' && *cursor <= '9')
      cursor++;
    if (*cursor == '-') {
      cursor++;
      if (*cursor < '0' || *cursor > '9')
        return false;
      while (*cursor >= '0' && *cursor <= '9')
        cursor++;
    }
    if (*cursor == '\0')
      return true;
    if (*cursor != ',' || cursor[1] == '\0')
      return false;
    cursor++;
  }
  return true;
}

/** Return whether an OCI CPU object requests any cgroup-v2 control. */
static bool has_cpu_controls(
    const runtime_spec_schema_config_linux_resources_cpu *cpu) {
  return cpu != NULL &&
         ((cpu->shares_present && cpu->shares != 0) || cpu->quota_present ||
          cpu->period_present || cpu->burst_present || cpu->idle_present ||
          (cpu->cpus != NULL && *cpu->cpus != '\0') ||
          (cpu->mems != NULL && *cpu->mems != '\0'));
}

/** Validate CPU controls which have a direct cgroup-v2 representation. */
static enum error_code validate_cpu(
    const runtime_spec_schema_config_linux_resources_cpu *cpu) {
  if (cpu == NULL)
    return ERROR_NONE;
  if (cpu->realtime_period_present || cpu->realtime_runtime_present)
    return ERROR_CGROUP_CONFIG;
  if (cpu->quota_present && (cpu->quota == 0 || cpu->quota < -1))
    return ERROR_CGROUP_CONFIG;
  if (cpu->period_present && (cpu->period < 1000 || cpu->period > 1000000))
    return ERROR_CGROUP_CONFIG;
  if (cpu->burst_present && cpu->quota_present && cpu->quota > 0 &&
      cpu->burst > (uint64_t)cpu->quota)
    return ERROR_CGROUP_CONFIG;
  if (cpu->idle_present && cpu->idle != 0 && cpu->idle != 1)
    return ERROR_CGROUP_CONFIG;
  if (!valid_cpu_list(cpu->cpus) || !valid_cpu_list(cpu->mems))
    return ERROR_CGROUP_CONFIG;
  return ERROR_NONE;
}

/** Map OCI CPU shares onto cgroup-v2's logarithmic CPU weight scale. */
static uint64_t cpu_weight(uint64_t shares) {
  double logarithm;
  double exponent;

  if (shares <= 2)
    return 1;
  if (shares >= 262144)
    return 10000;
  logarithm = log2((double)shares);
  exponent = (logarithm * logarithm + 125.0 * logarithm) / 612.0 -
             7.0 / 34.0;
  return (uint64_t)ceil(pow(10.0, exponent));
}

/** Translate OCI resource fields into backend-independent cgroup settings. */
static struct cgroup_resources config_cgroup_resources(const oci_config *config) {
  struct cgroup_resources result = {0};
  runtime_spec_schema_config_linux_resources *resources;
  runtime_spec_schema_config_linux_resources_memory *memory;
  runtime_spec_schema_config_linux_resources_cpu *cpu;

  if (config == NULL || config->linux == NULL ||
      config->linux->resources == NULL)
    return result;
  resources = config->linux->resources;
  if (resources->pids != NULL) {
    result.task_limit = resources->pids->limit;
    result.task_limit_set = resources->pids->limit_present;
  }
  memory = resources->memory;
  if (memory != NULL) {
    result.memory_limit = memory->limit;
    result.memory_limit_set = memory->limit_present;
    result.memory_reservation = memory->reservation;
    result.memory_reservation_set = memory->reservation_present;
    result.swap_limit = memory->swap_present ? swap_limit(memory) : 0;
    result.swap_limit_set = memory->swap_present;
  }
  cpu = resources->cpu;
  if (cpu == NULL)
    return result;
  result.cpu_weight = cpu_weight(cpu->shares);
  result.cpu_weight_set = cpu->shares_present && cpu->shares != 0;
  result.cpu_quota = cpu->quota;
  result.cpu_quota_set = cpu->quota_present;
  result.cpu_period = cpu->period;
  result.cpu_period_set = cpu->period_present;
  result.cpu_burst = cpu->burst;
  result.cpu_burst_set = cpu->burst_present;
  result.cpu_idle = cpu->idle;
  result.cpu_idle_set = cpu->idle_present;
  result.allowed_cpus =
      cpu->cpus != NULL && *cpu->cpus != '\0' ? cpu->cpus : NULL;
  result.allowed_memory_nodes =
      cpu->mems != NULL && *cpu->mems != '\0' ? cpu->mems : NULL;
  return result;
}

enum error_code validate_cgroup_config(const oci_config *config,
                                       enum cgroup_manager manager) {
  const char *path;
  runtime_spec_schema_config_linux_resources_pids *pids;
  runtime_spec_schema_config_linux_resources_memory *memory;
  runtime_spec_schema_config_linux_resources_cpu *cpu;

  if (config == NULL || (manager != CGROUP_MANAGER_FILESYSTEM &&
                         manager != CGROUP_MANAGER_SYSTEMD))
    return ERROR_INVALID_ARGUMENT;
  path = config->linux != NULL ? config->linux->cgroups_path : NULL;
  pids = config->linux != NULL && config->linux->resources != NULL
             ? config->linux->resources->pids
             : NULL;
  memory = config->linux != NULL && config->linux->resources != NULL
               ? config->linux->resources->memory
               : NULL;
  cpu = config->linux != NULL && config->linux->resources != NULL
            ? config->linux->resources->cpu
            : NULL;
  if (validate_memory(memory) || validate_cpu(cpu))
    return ERROR_CGROUP_CONFIG;
  if (pids != NULL &&
      (!pids->limit_present || pids->limit < -1 || path == NULL || *path == '\0'))
    return ERROR_CGROUP_CONFIG;
  if (has_memory_limits(memory) && (path == NULL || *path == '\0'))
    return ERROR_CGROUP_CONFIG;
  if (has_cpu_controls(cpu) && (path == NULL || *path == '\0'))
    return ERROR_CGROUP_CONFIG;
  if (manager == CGROUP_MANAGER_SYSTEMD && path != NULL && *path != '\0' &&
      !valid_systemd_cgroup_path(path))
    return ERROR_CGROUP_CONFIG;
  return ERROR_NONE;
}

struct cgroup_settings config_cgroup(const oci_config *config,
                                     enum cgroup_manager manager) {
  struct cgroup_settings settings = {.manager = manager};

  if (config != NULL && config->linux != NULL &&
      config->linux->cgroups_path != NULL &&
      config->linux->cgroups_path[0] != '\0')
    settings.path = config->linux->cgroups_path;
  settings.resources = config_cgroup_resources(config);
  return settings;
}

enum error_code make_config_json(const oci_config *config, char **json) {
  char *generate_error = NULL;

  if (config == NULL || json == NULL)
    return ERROR_INVALID_ARGUMENT;
  *json = runtime_spec_schema_config_schema_generate_json(
      config, NULL, &generate_error);
  free(generate_error);
  return *json == NULL ? ERROR_CONFIG_CAPTURE : ERROR_NONE;
}

void free_config_json(char *json) {
  free(json);
}
