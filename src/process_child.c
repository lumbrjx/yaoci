#include "process_child.h"
#include "yaoci/dp.h"

/** Apply configured supplementary groups, GID, and UID. */
static enum error_code apply_user(struct user_settings user) {
  if (!user.configured)
    return ERROR_NONE;
  return dp_set_user(user.uid, user.gid, user.groups, user.group_count);
}

/** Apply the filesystem and identity settings required before execution. */
static enum error_code apply_process_settings(
    int rootfs, struct process_settings settings) {
  enum error_code error = dp_enter_root(rootfs, settings.directory);

  if (error)
    return error;
  return apply_user(settings.user);
}

void run_process_child(struct process_settings settings,
                       struct creation_files files) {
  enum error_code error;

  dp_close(files.terminal_master);
  error = dp_enter_namespaces(settings.namespaces);
  if (error)
    dp_abort_child(files.errors[1], error);
  if (settings.terminal)
    error = dp_attach_terminal(files.terminal_slave);
  if (!error)
    error = apply_process_settings(files.rootfs, settings);
  if (error)
    dp_abort_child(files.errors[1], error);
  error = dp_suspend_self();
  if (!error)
    error = dp_execute(settings.arguments, settings.environment);
  dp_abort_child(files.errors[1], error);
}
