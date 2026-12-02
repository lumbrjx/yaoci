#include "hooks.h"
#include <limits.h>
#include <string.h>

#include "cgroup.h"
#include "process_kernel.h"
#include "process_resources.h"
#include "process_spawn.h"
#include "yaoci/dp.h"
#include "yaoci/process.h"

/** Validate one process creation request before acquiring resources. */
static enum error_code validate_request(struct process_request request) {
  struct process_settings settings = request.settings;

  if (settings.arguments == NULL || settings.arguments[0] == NULL ||
      settings.directory == NULL || request.rootfs == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (dp_check_kernel_support())
    return ERROR_KERNEL_UNSUPPORTED;
  if (settings.user.configured && settings.user.group_count != 0 &&
      settings.user.groups == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (dp_validate_limits(settings.limits, settings.limit_count))
    return ERROR_PROCESS_LIMIT_CONFIG;
  if (settings.oom_score_adj_configured &&
      dp_validate_oom_score_adj(settings.oom_score_adj))
    return ERROR_PROCESS_OOM_SCORE_CONFIG;
  if (settings.umask_configured && dp_validate_umask(settings.umask_value))
    return ERROR_PROCESS_UMASK_CONFIG;
  if (dp_validate_scheduler(&settings.scheduler))
    return ERROR_PROCESS_SCHEDULER_CONFIG;
  if (dp_validate_io_priority(&settings.io_priority))
    return ERROR_PROCESS_IOPRIO_CONFIG;
  if (dp_validate_capabilities(&settings.capabilities))
    return ERROR_PROCESS_CAPABILITIES_CONFIG;
  if (dp_validate_seccomp(&settings.seccomp))
    return ERROR_SECCOMP_CONFIG;
  /* ID maps belong to a user namespace being created, and it needs both. */
  if (((settings.namespaces & DP_NAMESPACE_USER) != 0) !=
          (settings.uid_map_count != 0) ||
      (settings.uid_map_count != 0) != (settings.gid_map_count != 0))
    return ERROR_NAMESPACE_CONFIG;
  if (request.rootless && !(settings.namespaces & DP_NAMESPACE_USER)) {
    bool joins_user = false;
    size_t index;

    for (index = 0; index < settings.join_count; index++)
      joins_user = joins_user || settings.joins[index].kind == DP_NAMESPACE_USER;
    if (!joins_user)
      return ERROR_NAMESPACE_CONFIG;
  }
  if (dp_validate_namespace_joins(settings.joins, settings.join_count,
                                  settings.namespaces))
    return ERROR_NAMESPACE_CONFIG;
  if (settings.mount_count > PROCESS_MOUNT_MAX ||
      (settings.mount_count != 0 &&
       !(settings.namespaces & DP_NAMESPACE_MOUNT)))
    return ERROR_MOUNT_CONFIG;
  if (settings.root_readonly && !(settings.namespaces & DP_NAMESPACE_MOUNT))
    return ERROR_MOUNT_CONFIG;
  if (dp_validate_sysctls(settings.sysctl_names, settings.sysctl_values,
                          settings.sysctl_count, settings.namespaces))
    return ERROR_SYSCTL_CONFIG;
  if ((settings.masked_path_count != 0 ||
       settings.readonly_path_count != 0) &&
      !(settings.namespaces & DP_NAMESPACE_MOUNT))
    return ERROR_MOUNT_CONFIG;
  if ((settings.masked_path_count != 0 && settings.masked_paths == NULL) ||
      (settings.readonly_path_count != 0 && settings.readonly_paths == NULL))
    return ERROR_MOUNT_CONFIG;
  if (settings.hostname != NULL && settings.hostname[0] != '\0' &&
      (strlen(settings.hostname) > HOST_NAME_MAX ||
       !(settings.namespaces & DP_NAMESPACE_UTS)))
    return ERROR_HOSTNAME_CONFIG;
  return dp_validate_inherited_fds(request.preserve_fds);
}

/** Remove an unpublished cgroup while preserving the creation failure. */
static void discard_cgroup(struct cgroup_handle *cgroup) {
  struct cgroup_identity identity = cgroup->identity;

  close_cgroup(cgroup);
  remove_cgroup(identity);
}

/** Join a confirmed child or roll it and its cgroup back on failure. */
static struct process_result finish_cgroup(struct process_result result,
                                           struct cgroup_handle *cgroup) {
  enum error_code error;

  if (result.error) {
    discard_cgroup(cgroup);
    return result;
  }
  error = join_cgroup(cgroup, result.process.id);
  close_cgroup(cgroup);
  if (!error) {
    result.cgroup = cgroup->identity;
    return result;
  }
  terminate_child_process(result.process.id);
  dp_close_terminal(result.terminal_master);
  remove_cgroup(cgroup->identity);
  result.terminal_master = -1;
  result.error = error;
  return result;
}

struct process_result create_process(struct process_request request) {
  struct process_result result = {
      .terminal_master = -1, .execution_channel = -1};
  struct creation_files files;
  struct child_handoff handoff;
  struct cgroup_handle cgroup;
  char child_stack[1024U * 1024U];

  result.error = validate_request(request);
  if (result.error)
    return result;
  cgroup = prepare_cgroup(request.cgroup);
  if (cgroup.error) {
    result.error = cgroup.error;
    return result;
  }
  files = open_creation_files(request.rootfs, request.settings.terminal,
                              hooks_need_handoff(&request.settings.hooks) ||
                                  (request.settings.namespaces &
                                   DP_NAMESPACE_USER) != 0);
  if (files.error) {
    discard_cgroup(&cgroup);
    return (struct process_result){.terminal_master = -1,
                                   .execution_channel = -1,
                                   .error = files.error};
  }
  handoff = spawn_process(request, files, child_stack, sizeof(child_stack));
  if (handoff.error) {
    discard_cgroup(&cgroup);
    return (struct process_result){.terminal_master = -1,
                                   .execution_channel = -1,
                                   .error = handoff.error};
  }
  return finish_cgroup(confirm_process(request, handoff), &cgroup);
}
