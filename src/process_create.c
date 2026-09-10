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
  if (settings.user.configured && settings.user.group_count != 0 &&
      settings.user.groups == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (settings.mount_count > PROCESS_MOUNT_MAX ||
      (settings.mount_count != 0 &&
       !(settings.namespaces & DP_NAMESPACE_MOUNT)))
    return ERROR_MOUNT_CONFIG;
  return dp_validate_inherited_fds(request.preserve_fds);
}

struct process_result create_process(struct process_request request) {
  struct process_result result = {
      .terminal_master = -1, .execution_channel = -1};
  struct creation_files files;
  struct child_handoff handoff;
  char child_stack[1024U * 1024U];

  result.error = validate_request(request);
  if (result.error)
    return result;
  files = open_creation_files(request.rootfs, request.settings.terminal);
  if (files.error)
    return (struct process_result){.terminal_master = -1,
                                   .execution_channel = -1,
                                   .error = files.error};
  handoff = spawn_process(request, files, child_stack, sizeof(child_stack));
  if (handoff.error)
    return (struct process_result){.terminal_master = -1,
                                   .execution_channel = -1,
                                   .error = handoff.error};
  return confirm_process(handoff);
}
