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

/** Return whether optional text requests behavior rather than an empty value. */
static bool configured_text(const char *text) {
  return text != NULL && text[0] != '\0';
}

/** Return the OCI hook array and length for one lifecycle stage. */
static runtime_spec_schema_defs_hook *const *
hook_array(const runtime_spec_schema_config_schema_hooks *hooks,
           enum hook_stage stage, size_t *length) {
  switch (stage) {
  case HOOK_PRESTART:
    *length = hooks->prestart_len;
    return hooks->prestart;
  case HOOK_CREATE_RUNTIME:
    *length = hooks->create_runtime_len;
    return hooks->create_runtime;
  case HOOK_CREATE_CONTAINER:
    *length = hooks->create_container_len;
    return hooks->create_container;
  case HOOK_START_CONTAINER:
    *length = hooks->start_container_len;
    return hooks->start_container;
  case HOOK_POSTSTART:
    *length = hooks->poststart_len;
    return hooks->poststart;
  default:
    *length = hooks->poststop_len;
    return hooks->poststop;
  }
}

/** Return whether every entry is non-NULL "NAME=value" text. */
static bool valid_hook_environment(char *const *env, size_t length) {
  size_t index;

  for (index = 0; index < length; index++) {
    if (env == NULL || env[index] == NULL || strchr(env[index], '=') == NULL ||
        env[index][0] == '=')
      return false;
  }
  return true;
}

/** Validate every lifecycle hook; a malformed hook fails the container. */
static enum error_code validate_hooks(const oci_config *config) {
  enum hook_stage stage;

  if (config->hooks == NULL)
    return ERROR_NONE;
  for (stage = 0; stage < HOOK_STAGE_COUNT; stage++) {
    size_t length;
    runtime_spec_schema_defs_hook *const *list =
        hook_array(config->hooks, stage, &length);
    size_t index;

    if (length > HOOK_MAX || (length != 0 && list == NULL))
      return ERROR_HOOK_CONFIG;
    for (index = 0; index < length; index++) {
      const runtime_spec_schema_defs_hook *hook = list[index];

      if (hook == NULL || hook->path == NULL || hook->path[0] != '/' ||
          (hook->timeout_present && hook->timeout <= 0) ||
          (hook->args_len != 0 &&
           (hook->args == NULL || hook->args[0] == NULL)) ||
          !valid_hook_environment(hook->env, hook->env_len))
        return ERROR_HOOK_CONFIG;
    }
  }
  return ERROR_NONE;
}

struct hooks_settings config_hooks(const oci_config *config) {
  struct hooks_settings result = {0};
  enum hook_stage stage;

  if (config == NULL || config->hooks == NULL)
    return result;
  for (stage = 0; stage < HOOK_STAGE_COUNT; stage++) {
    size_t length;
    runtime_spec_schema_defs_hook *const *list =
        hook_array(config->hooks, stage, &length);
    size_t index;

    if (length > HOOK_MAX)
      length = HOOK_MAX;
    for (index = 0; index < length; index++) {
      result.stages[stage].hooks[index] = (struct hook_settings){
          .path = list[index]->path,
          .args = list[index]->args_len != 0 ? list[index]->args : NULL,
          .env = list[index]->env_len != 0 ? list[index]->env : NULL,
          .timeout = list[index]->timeout_present
                         ? (unsigned)list[index]->timeout
                         : 0};
    }
    result.stages[stage].count = length;
  }
  return result;
}

/** Reject process settings which the execution path does not yet enforce. */
static bool unsupported_process_settings(const oci_config *config) {
  const runtime_spec_schema_config_schema_process *process = config->process;

  return configured_text(process->command_line) ||
         process->console_size != NULL ||
         configured_text(process->apparmor_profile) ||
         configured_text(process->selinux_label) ||
         process->exec_cpu_affinity != NULL ||
         (process->user != NULL && configured_text(process->user->username));
}

/** Reject resource controllers which have no data-plane implementation. */
static bool unsupported_resources(
    const runtime_spec_schema_config_linux_resources *resources) {
  return resources != NULL &&
         ((resources->unified != NULL && resources->unified->len != 0) ||
          resources->hugepage_limits_len != 0 || resources->network != NULL ||
          (resources->rdma != NULL && resources->rdma->len != 0));
}

/** Map an OCI namespace type to its policy bit, or zero when unknown. */
static unsigned namespace_kind(const char *type) {
  static const struct {
    const char *name;
    unsigned kind;
  } kinds[] = {{"mount", DP_NAMESPACE_MOUNT}, {"uts", DP_NAMESPACE_UTS},
               {"ipc", DP_NAMESPACE_IPC},     {"network", DP_NAMESPACE_NETWORK},
               {"cgroup", DP_NAMESPACE_CGROUP}, {"time", DP_NAMESPACE_TIME},
               {"pid", DP_NAMESPACE_PID},     {"user", DP_NAMESPACE_USER}};
  size_t index;

  if (type == NULL)
    return 0;
  for (index = 0; index < sizeof(kinds) / sizeof(kinds[0]); index++) {
    if (strcmp(type, kinds[index].name) == 0)
      return kinds[index].kind;
  }
  return 0;
}

/** Return whether an existing namespace of this kind can be joined. */
static bool joinable_namespace(unsigned kind) {
  return kind == DP_NAMESPACE_NETWORK || kind == DP_NAMESPACE_IPC ||
         kind == DP_NAMESPACE_UTS || kind == DP_NAMESPACE_CGROUP ||
         kind == DP_NAMESPACE_PID || kind == DP_NAMESPACE_USER;
}

/**
 * Reject unknown kinds, duplicates, and paths for namespaces that cannot be
 * joined yet (mount, user, time). Opening the paths is left to CREATE.
 */
static bool unsupported_namespaces(const runtime_spec_schema_config_linux *linux) {
  unsigned seen = 0;
  size_t index;

  if (linux->namespaces_len != 0 && linux->namespaces == NULL)
    return true;
  if (linux->namespaces_len > PROCESS_NAMESPACE_JOIN_MAX)
    return true;
  for (index = 0; index < linux->namespaces_len; index++) {
    runtime_spec_schema_defs_linux_namespace_reference *entry =
        linux->namespaces[index];
    unsigned kind = entry == NULL ? 0 : namespace_kind(entry->type);

    if (kind == 0 || (seen & kind) ||
        (configured_text(entry->path) && !joinable_namespace(kind)))
      return true;
    seen |= kind;
  }
  return false;
}

/** Return whether the range [start, start + size) fits in 32-bit IDs. */
static bool id_range_fits(uint32_t start, uint32_t size) {
  return size != 0 && (uint64_t)start + size <= 0xFFFFFFFFULL;
}

/** Return whether two ID ranges share any value. */
static bool id_ranges_overlap(uint32_t first, uint32_t first_size,
                              uint32_t second, uint32_t second_size) {
  return (uint64_t)first < (uint64_t)second + second_size &&
         (uint64_t)second < (uint64_t)first + first_size;
}

/** Return whether the mappings are bounded, disjoint and map container ID 0. */
static bool valid_id_maps(runtime_spec_schema_defs_id_mapping *const *maps,
                          size_t count) {
  bool maps_root = false;
  size_t index;
  size_t other;

  if (count == 0 || count > PROCESS_ID_MAP_MAX || maps == NULL)
    return false;
  for (index = 0; index < count; index++) {
    const runtime_spec_schema_defs_id_mapping *map = maps[index];

    if (map == NULL || !id_range_fits(map->container_id, map->size) ||
        !id_range_fits(map->host_id, map->size))
      return false;
    if (map->container_id == 0)
      maps_root = true;
    for (other = 0; other < index; other++) {
      if (id_ranges_overlap(map->container_id, map->size,
                            maps[other]->container_id, maps[other]->size) ||
          id_ranges_overlap(map->host_id, map->size, maps[other]->host_id,
                            maps[other]->size))
        return false;
    }
  }
  return maps_root;
}

/** Return whether one container ID falls inside any mapping. */
static bool id_is_mapped(runtime_spec_schema_defs_id_mapping *const *maps,
                         size_t count, uint32_t id) {
  size_t index;

  for (index = 0; index < count; index++) {
    if (id >= maps[index]->container_id &&
        (uint64_t)id < (uint64_t)maps[index]->container_id + maps[index]->size)
      return true;
  }
  return false;
}

/**
 * ID mappings belong to exactly one created user namespace, must map root,
 * and must cover every identity the process will use.
 */
static bool unsupported_id_maps(const oci_config *config) {
  const runtime_spec_schema_config_linux *linux = config->linux;
  const runtime_spec_schema_config_schema_process_user *user = NULL;
  bool created = false;
  size_t index;

  for (index = 0; index < linux->namespaces_len; index++) {
    const runtime_spec_schema_defs_linux_namespace_reference *entry =
        linux->namespaces[index];

    if (entry != NULL && namespace_kind(entry->type) == DP_NAMESPACE_USER &&
        !configured_text(entry->path))
      created = true;
  }
  if (!created)
    return linux->uid_mappings_len != 0 || linux->gid_mappings_len != 0;
  if (!valid_id_maps(linux->uid_mappings, linux->uid_mappings_len) ||
      !valid_id_maps(linux->gid_mappings, linux->gid_mappings_len))
    return true;
  if (config->process != NULL)
    user = config->process->user;
  if (user == NULL)
    return false;
  if (!id_is_mapped(linux->uid_mappings, linux->uid_mappings_len, user->uid) ||
      !id_is_mapped(linux->gid_mappings, linux->gid_mappings_len, user->gid))
    return true;
  for (index = 0; index < user->additional_gids_len; index++) {
    if (!id_is_mapped(linux->gid_mappings, linux->gid_mappings_len,
                      user->additional_gids[index]))
      return true;
  }
  return false;
}

/** Reject recognized Linux settings which would otherwise be silently ignored. */
static bool unsupported_linux_settings(const oci_config *config) {
  const runtime_spec_schema_config_linux *linux = config->linux;

  if (linux == NULL)
    return false;
  return (linux->net_devices != NULL && linux->net_devices->len != 0) ||
         unsupported_namespaces(linux) || unsupported_id_maps(config) ||
         configured_text(linux->rootfs_propagation) ||
         configured_text(linux->mount_label) || linux->intel_rdt != NULL ||
         linux->memory_policy != NULL || linux->personality != NULL ||
         linux->time_offsets != NULL || unsupported_resources(linux->resources);
}

/** Fail closed for known OCI features not represented by process settings. */
static enum error_code validate_supported_settings(const oci_config *config) {
  size_t index;

  if (configured_text(config->domainname) ||
      unsupported_process_settings(config) || unsupported_linux_settings(config))
    return ERROR_UNSUPPORTED_OCI_CONFIG;
  for (index = 0; index < config->mounts_len; index++) {
    runtime_spec_schema_defs_mount *mount = config->mounts[index];

    if (mount != NULL &&
        (mount->uid_mappings_len != 0 || mount->gid_mappings_len != 0))
      return ERROR_UNSUPPORTED_OCI_CONFIG;
  }
  return ERROR_NONE;
}

/** Return whether a path is absolute and contains no traversal components. */
static bool valid_container_path(const char *path) {
  const char *part;

  if (path == NULL || path[0] != '/' || path[1] == '\0')
    return false;
  part = path + 1;
  while (*part != '\0') {
    const char *end = strchr(part, '/');
    size_t length = end == NULL ? strlen(part) : (size_t)(end - part);

    if (length == 0 || length > NAME_MAX ||
        (length == 1 && part[0] == '.') ||
        (length == 2 && part[0] == '.' && part[1] == '.'))
      return false;
    if (end == NULL)
      break;
    part = end + 1;
    if (*part == '\0')
      return false;
  }
  return true;
}

/** Require absolute paths without traversal for filesystem restrictions. */
static enum error_code validate_rule_paths(char *const *paths, size_t count) {
  size_t index;

  if (count != 0 && paths == NULL)
    return ERROR_MOUNT_CONFIG;
  for (index = 0; index < count; index++) {
    if (!valid_container_path(paths[index]))
      return ERROR_MOUNT_CONFIG;
  }
  return ERROR_NONE;
}

/** Translate one OCI device-node type into its normalized representation. */
static bool config_node_type(const char *text, enum device_node_type *type) {
  if (text != NULL && (strcmp(text, "c") == 0 || strcmp(text, "u") == 0))
    *type = DEVICE_NODE_CHAR;
  else if (text != NULL && strcmp(text, "b") == 0)
    *type = DEVICE_NODE_BLOCK;
  else if (text != NULL && strcmp(text, "p") == 0)
    *type = DEVICE_NODE_FIFO;
  else
    return false;
  return true;
}

/** Validate custom OCI device nodes before acquiring process resources. */
static enum error_code validate_device_nodes(const oci_config *config) {
  const uint64_t number_max = UINT32_MAX;
  bool mount_namespace = false;
  size_t index;

  if (config->linux == NULL)
    return ERROR_NONE;
  if (config->linux->devices_len > PROCESS_DEVICE_MAX ||
      (config->linux->devices_len != 0 && config->linux->devices == NULL))
    return ERROR_DEVICE_CONFIG;
  for (index = 0; index < config->linux->namespaces_len; index++) {
    runtime_spec_schema_defs_linux_namespace_reference *entry =
        config->linux->namespaces[index];

    if (entry != NULL && entry->type != NULL &&
        strcmp(entry->type, "mount") == 0)
      mount_namespace = true;
  }
  if (config->linux->devices_len != 0 && !mount_namespace)
    return ERROR_DEVICE_CONFIG;
  for (index = 0; index < config->linux->devices_len; index++) {
    runtime_spec_schema_defs_linux_device *device =
        config->linux->devices[index];
    enum device_node_type type;
    size_t previous;

    if (device == NULL || !valid_container_path(device->path) ||
        !config_node_type(device->type, &type) ||
        (device->file_mode_present &&
         (device->file_mode < 0 || (device->file_mode & ~07777) != 0)) ||
        (type != DEVICE_NODE_FIFO &&
         (!device->major_present || !device->minor_present ||
          device->major < 0 || device->minor < 0 ||
          (uint64_t)device->major > number_max ||
          (uint64_t)device->minor > number_max)))
      return ERROR_DEVICE_CONFIG;
    for (previous = 0; previous < index; previous++) {
      if (strcmp(device->path, config->linux->devices[previous]->path) == 0)
        return ERROR_DEVICE_CONFIG;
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
  struct process_settings process;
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
  error = validate_supported_settings(config);
  if (error)
    return error;
  if (config->process->oom_score_adj_present &&
      dp_validate_oom_score_adj(config->process->oom_score_adj))
    return ERROR_PROCESS_OOM_SCORE_CONFIG;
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
  error = validate_path_rules(config);
  if (error)
    return error;
  error = validate_hooks(config);
  if (!error)
    error = validate_device_nodes(config);
  if (error)
    return error;
  process = config_process(config);
  if (process.umask_configured) {
    error = dp_validate_umask(process.umask_value);
    if (error)
      return error;
  }
  error = dp_validate_scheduler(&process.scheduler);
  if (error)
    return error;
  error = dp_validate_io_priority(&process.io_priority);
  if (error)
    return error;
  return dp_validate_sysctls(process.sysctl_names, process.sysctl_values,
                             process.sysctl_count, process.namespaces);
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
  settings.hooks = config_hooks(config);
  settings.terminal = config->process->terminal;
  settings.no_new_privileges = config->process->no_new_privileges;
  settings.root_readonly =
      config->root->readonly_present && config->root->readonly;
  if (config->process->user != NULL && config->process->user->umask_present) {
    settings.umask_value = config->process->user->umask;
    settings.umask_configured = true;
  }
  if (config->process->scheduler != NULL) {
    const runtime_spec_schema_config_schema_process_scheduler *source =
        config->process->scheduler;

    settings.scheduler = (struct scheduler_settings){
        .policy = source->policy,
        .nice = source->nice,
        .nice_present = source->nice_present,
        .priority = source->priority,
        .flags = source->flags,
        .flag_count = source->flags_len,
        .runtime = source->runtime,
        .deadline = source->deadline,
        .period = source->period,
        .configured = true};
  }
  if (config->process->io_priority != NULL)
    settings.io_priority = (struct io_priority_settings){
        .class_name = config->process->io_priority->_class,
        .priority = config->process->io_priority->priority,
        .configured = true};
  settings.oom_score_adj = config->process->oom_score_adj;
  settings.oom_score_adj_configured = config->process->oom_score_adj_present;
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
      const runtime_spec_schema_defs_linux_namespace_reference *entry =
          config->linux->namespaces[index];
      unsigned kind = namespace_kind(entry->type);

      if (configured_text(entry->path) &&
          settings.join_count < PROCESS_NAMESPACE_JOIN_MAX)
        settings.joins[settings.join_count++] =
            (struct namespace_join){kind, entry->path};
      else
        settings.namespaces |= kind;
    }
    settings.uid_map_count = config->linux->uid_mappings_len;
    if (settings.uid_map_count > PROCESS_ID_MAP_MAX)
      settings.uid_map_count = PROCESS_ID_MAP_MAX;
    for (index = 0; index < settings.uid_map_count; index++)
      settings.uid_maps[index] = (struct id_mapping){
          config->linux->uid_mappings[index]->container_id,
          config->linux->uid_mappings[index]->host_id,
          config->linux->uid_mappings[index]->size};
    settings.gid_map_count = config->linux->gid_mappings_len;
    if (settings.gid_map_count > PROCESS_ID_MAP_MAX)
      settings.gid_map_count = PROCESS_ID_MAP_MAX;
    for (index = 0; index < settings.gid_map_count; index++)
      settings.gid_maps[index] = (struct id_mapping){
          config->linux->gid_mappings[index]->container_id,
          config->linux->gid_mappings[index]->host_id,
          config->linux->gid_mappings[index]->size};
    settings.masked_paths = config->linux->masked_paths;
    settings.masked_path_count = config->linux->masked_paths_len;
    settings.readonly_paths = config->linux->readonly_paths;
    settings.readonly_path_count = config->linux->readonly_paths_len;
    if (config->linux->sysctl != NULL) {
      settings.sysctl_names = config->linux->sysctl->keys;
      settings.sysctl_values = config->linux->sysctl->values;
      settings.sysctl_count = config->linux->sysctl->len;
    }
    settings.device_count = config->linux->devices_len;
    if (settings.device_count > PROCESS_DEVICE_MAX)
      settings.device_count = PROCESS_DEVICE_MAX;
    for (index = 0; index < settings.device_count; index++) {
      runtime_spec_schema_defs_linux_device *source =
          config->linux->devices[index];
      struct device_settings *device = &settings.devices[index];

      device->path = source->path;
      device->major = (uint32_t)source->major;
      device->minor = (uint32_t)source->minor;
      device->mode = source->file_mode_present ? (mode_t)source->file_mode
                                               : (mode_t)0666;
      device->uid = source->uid_present ? source->uid : 0;
      device->gid = source->gid_present ? source->gid : 0;
      config_node_type(source->type, &device->type);
    }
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

/** Kinds of cgroup-v2 limits accepted for one block device. */
enum io_limit_kind {
  IO_READ_BPS,
  IO_WRITE_BPS,
  IO_READ_IOPS,
  IO_WRITE_IOPS,
};

/** Map OCI's cgroup-v1 block weight onto cgroup-v2's weight scale. */
static uint64_t io_weight(uint16_t weight) {
  if (weight == 0)
    return 0;
  return 1 + ((uint64_t)weight - 10) * 9999 / 990;
}

/** Return whether a block-device identity is complete and representable. */
static bool valid_io_device(int64_t major, int64_t minor, bool major_present,
                            bool minor_present) {
  return major_present && minor_present && major >= 0 && minor >= 0 &&
         (uint64_t)major <= UINT32_MAX && (uint64_t)minor <= UINT32_MAX;
}

/** Validate per-device block-I/O weights without interpreting OCI in backends. */
static bool valid_io_weights(
    runtime_spec_schema_defs_linux_block_io_device_weight *const *entries,
    size_t count) {
  size_t index;

  if (count > CGROUP_IO_DEVICE_MAX || (count != 0 && entries == NULL))
    return false;
  for (index = 0; index < count; index++) {
    runtime_spec_schema_defs_linux_block_io_device_weight *entry =
        entries[index];
    size_t previous;

    if (entry == NULL ||
        !valid_io_device(entry->major, entry->minor, entry->major_present,
                         entry->minor_present) ||
        !entry->weight_present || entry->leaf_weight_present ||
        (entry->weight != 0 &&
         (entry->weight < 10 || entry->weight > 1000)))
      return false;
    for (previous = 0; previous < index; previous++) {
      if (entries[previous]->major == entry->major &&
          entries[previous]->minor == entry->minor)
        return false;
    }
  }
  return true;
}

/** Validate one OCI block-I/O throttle list. */
static bool valid_io_limits(
    runtime_spec_schema_defs_linux_block_io_device_throttle *const *entries,
    size_t count) {
  size_t index;

  if (count > CGROUP_IO_DEVICE_MAX || (count != 0 && entries == NULL))
    return false;
  for (index = 0; index < count; index++) {
    runtime_spec_schema_defs_linux_block_io_device_throttle *entry =
        entries[index];
    size_t previous;

    if (entry == NULL ||
        !valid_io_device(entry->major, entry->minor, entry->major_present,
                         entry->minor_present) ||
        !entry->rate_present || entry->rate == 0)
      return false;
    for (previous = 0; previous < index; previous++) {
      if (entries[previous]->major == entry->major &&
          entries[previous]->minor == entry->minor)
        return false;
    }
  }
  return true;
}

/** Validate all OCI block-I/O controls supported by cgroup v2. */
static enum error_code validate_block_io(
    const runtime_spec_schema_config_linux_resources_block_io *io) {
  size_t total;

  if (io == NULL)
    return ERROR_NONE;
  if (io->leaf_weight_present ||
      (io->weight_present && io->weight != 0 &&
       (io->weight < 10 || io->weight > 1000)) ||
      !valid_io_weights(io->weight_device, io->weight_device_len) ||
      !valid_io_limits(io->throttle_read_bps_device,
                       io->throttle_read_bps_device_len) ||
      !valid_io_limits(io->throttle_write_bps_device,
                       io->throttle_write_bps_device_len) ||
      !valid_io_limits(io->throttle_read_iops_device,
                       io->throttle_read_iops_device_len) ||
      !valid_io_limits(io->throttle_write_iops_device,
                       io->throttle_write_iops_device_len))
    return ERROR_CGROUP_CONFIG;
  total = io->weight_device_len + io->throttle_read_bps_device_len;
  if (total > CGROUP_IO_DEVICE_MAX)
    return ERROR_CGROUP_CONFIG;
  total += io->throttle_write_bps_device_len;
  if (total > CGROUP_IO_DEVICE_MAX)
    return ERROR_CGROUP_CONFIG;
  total += io->throttle_read_iops_device_len;
  if (total > CGROUP_IO_DEVICE_MAX)
    return ERROR_CGROUP_CONFIG;
  total += io->throttle_write_iops_device_len;
  return total > CGROUP_IO_DEVICE_MAX ? ERROR_CGROUP_CONFIG : ERROR_NONE;
}

/** Return whether an OCI block-I/O object requests a kernel control. */
static bool has_io_controls(
    const runtime_spec_schema_config_linux_resources_block_io *io) {
  return io != NULL &&
         ((io->weight_present && io->weight != 0) ||
          io->weight_device_len != 0 ||
          io->throttle_read_bps_device_len != 0 ||
          io->throttle_write_bps_device_len != 0 ||
          io->throttle_read_iops_device_len != 0 ||
          io->throttle_write_iops_device_len != 0);
}

/** Find or append one normalized device entry in fixed storage. */
static struct cgroup_io_device *io_device(struct cgroup_io_resources *io,
                                          int64_t major, int64_t minor) {
  size_t index;

  for (index = 0; index < io->device_count; index++) {
    if (io->devices[index].major == (uint32_t)major &&
        io->devices[index].minor == (uint32_t)minor)
      return &io->devices[index];
  }
  if (io->device_count >= CGROUP_IO_DEVICE_MAX)
    return NULL;
  io->devices[io->device_count].major = (uint32_t)major;
  io->devices[io->device_count].minor = (uint32_t)minor;
  return &io->devices[io->device_count++];
}

/** Normalize per-device weights into their cgroup-v2 representation. */
static void config_io_weights(
    struct cgroup_io_resources *result,
    runtime_spec_schema_defs_linux_block_io_device_weight *const *entries,
    size_t count) {
  size_t index;

  for (index = 0; index < count; index++) {
    runtime_spec_schema_defs_linux_block_io_device_weight *entry =
        entries[index];
    struct cgroup_io_device *device;

    if (entry->weight == 0)
      continue;
    device = io_device(result, entry->major, entry->minor);
    device->weight = io_weight(entry->weight);
    device->weight_set = true;
  }
}

/** Set one normalized throughput field on a device entry. */
static void set_io_limit(struct cgroup_io_device *device,
                         enum io_limit_kind kind, uint64_t rate) {
  if (kind == IO_READ_BPS) {
    device->read_bps = rate;
    device->read_bps_set = true;
  } else if (kind == IO_WRITE_BPS) {
    device->write_bps = rate;
    device->write_bps_set = true;
  } else if (kind == IO_READ_IOPS) {
    device->read_iops = rate;
    device->read_iops_set = true;
  } else {
    device->write_iops = rate;
    device->write_iops_set = true;
  }
}

/** Merge one OCI throttle list into normalized per-device policies. */
static void config_io_limits(
    struct cgroup_io_resources *result,
    runtime_spec_schema_defs_linux_block_io_device_throttle *const *entries,
    size_t count, enum io_limit_kind kind) {
  size_t index;

  for (index = 0; index < count; index++) {
    runtime_spec_schema_defs_linux_block_io_device_throttle *entry =
        entries[index];
    struct cgroup_io_device *device =
        io_device(result, entry->major, entry->minor);

    set_io_limit(device, kind, entry->rate);
  }
}

/** Normalize all block-I/O settings into one per-device table. */
static void config_block_io(
    struct cgroup_io_resources *result,
    const runtime_spec_schema_config_linux_resources_block_io *io) {
  if (io == NULL)
    return;
  result->weight = io_weight(io->weight);
  result->weight_set = io->weight_present && io->weight != 0;
  config_io_weights(result, io->weight_device, io->weight_device_len);
  config_io_limits(result, io->throttle_read_bps_device,
                   io->throttle_read_bps_device_len, IO_READ_BPS);
  config_io_limits(result, io->throttle_write_bps_device,
                   io->throttle_write_bps_device_len, IO_WRITE_BPS);
  config_io_limits(result, io->throttle_read_iops_device,
                   io->throttle_read_iops_device_len, IO_READ_IOPS);
  config_io_limits(result, io->throttle_write_iops_device,
                   io->throttle_write_iops_device_len, IO_WRITE_IOPS);
}

/** Translate an OCI device type into the backend-independent kind. */
static bool config_device_type(const char *text,
                               enum cgroup_device_type *type) {
  if (text == NULL || *text == '\0' || strcmp(text, "a") == 0)
    *type = CGROUP_DEVICE_ALL;
  else if (strcmp(text, "b") == 0)
    *type = CGROUP_DEVICE_BLOCK;
  else if (strcmp(text, "c") == 0)
    *type = CGROUP_DEVICE_CHAR;
  else
    return false;
  return true;
}

/** Parse a unique combination of OCI read, write, and mknod permissions. */
static bool config_device_access(const char *text, unsigned *access) {
  const char *cursor = text;

  *access = 0;
  if (text == NULL)
    return true;
  while (*cursor != '\0') {
    unsigned permission;

    if (*cursor == 'r')
      permission = CGROUP_DEVICE_READ;
    else if (*cursor == 'w')
      permission = CGROUP_DEVICE_WRITE;
    else if (*cursor == 'm')
      permission = CGROUP_DEVICE_MKNOD;
    else
      return false;
    if ((*access & permission) != 0)
      return false;
    *access |= permission;
    cursor++;
  }
  return true;
}

/** Validate ordered OCI device rules before constructing a kernel policy. */
static enum error_code validate_devices(
    runtime_spec_schema_defs_linux_device_cgroup *const *rules,
    size_t count) {
  const uint64_t device_number_max = 1048575;
  size_t index;

  if (count > CGROUP_DEVICE_RULE_MAX || (count != 0 && rules == NULL))
    return ERROR_CGROUP_CONFIG;
  for (index = 0; index < count; index++) {
    runtime_spec_schema_defs_linux_device_cgroup *rule = rules[index];
    enum cgroup_device_type type;
    unsigned access;

    if (rule == NULL || !config_device_type(rule->type, &type) ||
        !config_device_access(rule->access, &access) ||
        (rule->major_present &&
         (rule->major < 0 || (uint64_t)rule->major > device_number_max)) ||
        (rule->minor_present &&
         (rule->minor < 0 || (uint64_t)rule->minor > device_number_max)))
      return ERROR_CGROUP_CONFIG;
  }
  return ERROR_NONE;
}

/** Return whether at least one OCI rule changes a device permission. */
static bool has_device_controls(
    runtime_spec_schema_defs_linux_device_cgroup *const *rules,
    size_t count) {
  size_t index;

  for (index = 0; index < count; index++) {
    if (rules[index] != NULL && rules[index]->access != NULL &&
        *rules[index]->access != '\0')
      return true;
  }
  return false;
}

/** Normalize ordered OCI device rules into bounded fixed storage. */
static void config_devices(
    struct cgroup_device_policy *result,
    runtime_spec_schema_defs_linux_device_cgroup *const *rules,
    size_t count) {
  size_t index;

  for (index = 0; index < count; index++) {
    runtime_spec_schema_defs_linux_device_cgroup *source = rules[index];
    struct cgroup_device_rule rule = {
        .major = (uint32_t)source->major,
        .minor = (uint32_t)source->minor,
        .major_set = source->major_present,
        .minor_set = source->minor_present,
        .allow = source->allow};

    config_device_type(source->type, &rule.type);
    config_device_access(source->access, &rule.access);
    if (rule.access != 0)
      result->rules[result->rule_count++] = rule;
  }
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
  if (cpu != NULL) {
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
  }
  config_block_io(&result.io, resources->block_io);
  config_devices(&result.devices, resources->devices, resources->devices_len);
  return result;
}

enum error_code validate_cgroup_config(const oci_config *config,
                                       enum cgroup_manager manager) {
  const char *path;
  runtime_spec_schema_config_linux_resources *resources;
  runtime_spec_schema_config_linux_resources_pids *pids;
  runtime_spec_schema_config_linux_resources_memory *memory;
  runtime_spec_schema_config_linux_resources_cpu *cpu;
  runtime_spec_schema_config_linux_resources_block_io *io;

  if (config == NULL || (manager != CGROUP_MANAGER_FILESYSTEM &&
                         manager != CGROUP_MANAGER_SYSTEMD))
    return ERROR_INVALID_ARGUMENT;
  path = config->linux != NULL ? config->linux->cgroups_path : NULL;
  resources = config->linux != NULL ? config->linux->resources : NULL;
  pids = resources != NULL ? resources->pids : NULL;
  memory = resources != NULL ? resources->memory : NULL;
  cpu = resources != NULL ? resources->cpu : NULL;
  io = resources != NULL ? resources->block_io : NULL;
  if (validate_memory(memory) || validate_cpu(cpu) || validate_block_io(io) ||
      validate_devices(resources != NULL ? resources->devices : NULL,
                       resources != NULL ? resources->devices_len : 0))
    return ERROR_CGROUP_CONFIG;
  if (pids != NULL &&
      (!pids->limit_present || pids->limit < -1 || path == NULL || *path == '\0'))
    return ERROR_CGROUP_CONFIG;
  if (has_memory_limits(memory) && (path == NULL || *path == '\0'))
    return ERROR_CGROUP_CONFIG;
  if (has_cpu_controls(cpu) && (path == NULL || *path == '\0'))
    return ERROR_CGROUP_CONFIG;
  if (has_io_controls(io) && (path == NULL || *path == '\0'))
    return ERROR_CGROUP_CONFIG;
  if (resources != NULL &&
      has_device_controls(resources->devices, resources->devices_len) &&
      (path == NULL || *path == '\0'))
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
