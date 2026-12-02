#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cgroup.h"
#include "process_kernel.h"
#include "yaoci/dp.h"
#include "yaoci/process.h"

/** Resolve supported signal syntax into a POSIX signal number. */
static enum error_code signal_number(const char *name, int *number) {
  static const struct {
    const char *name;
    int number;
  } signals[] = {{"HUP", SIGHUP},   {"INT", SIGINT},   {"QUIT", SIGQUIT},
                 {"KILL", SIGKILL}, {"TERM", SIGTERM}, {"USR1", SIGUSR1},
                 {"USR2", SIGUSR2}, {"STOP", SIGSTOP}, {"CONT", SIGCONT}};
  char *end;
  long parsed;
  size_t index;

  if (name == NULL || *name == '\0' || number == NULL)
    return ERROR_SIGNAL_INVALID;
  if (strncmp(name, "SIG", 3) == 0)
    name += 3;
  for (index = 0; index < sizeof(signals) / sizeof(signals[0]); index++) {
    if (strcmp(name, signals[index].name) == 0) {
      *number = signals[index].number;
      return ERROR_NONE;
    }
  }
  errno = 0;
  parsed = strtol(name, &end, 10);
  if (errno != 0 || *end != '\0' || parsed <= 0 || parsed > 64)
    return ERROR_SIGNAL_INVALID;
  *number = (int)parsed;
  return ERROR_NONE;
}

/**
 * Open a handle to the persisted process. A zombie is collected when it is a
 * child, and then reported as gone, matching the previous behavior.
 */
static enum error_code open_identity(struct process_identity process,
                                     struct dp_process_handle *handle) {
  enum error_code error = ERROR_NONE;

  if (process.id <= 0)
    return ERROR_INVALID_ARGUMENT;
  *handle = dp_open_process(process.id, process.started_at);
  if (handle->error)
    return handle->error;
  if (handle->state == DP_PROCESS_ZOMBIE) {
    dp_close_process(handle);
    error = collect_child_process(process.id);
  }
  return error;
}

struct process_check check_process(struct process_identity process) {
  struct process_check result = {PROCESS_GONE, ERROR_NONE};
  struct dp_process_handle handle;

  result.error = open_identity(process, &handle);
  if (!result.error && handle.state == DP_PROCESS_ALIVE)
    result.status = PROCESS_ALIVE;
  dp_close_process(&handle);
  return result;
}

enum error_code start_process(struct process_identity process,
                              int execution_channel) {
  return start_process_within(process, execution_channel, 5000U);
}

enum error_code start_process_within(struct process_identity process,
                                     int execution_channel,
                                     unsigned timeout_ms) {
  struct dp_process_handle handle;
  enum error_code error = open_identity(process, &handle);

  if (error)
    return error;
  if (handle.state != DP_PROCESS_ALIVE)
    return ERROR_PROCESS_NOT_FOUND;
  error = dp_resume_process(&handle, process.id, execution_channel, timeout_ms);
  dp_close_process(&handle);
  return error;
}

enum error_code signal_process(struct process_identity process,
                               const char *signal_name) {
  struct dp_process_handle handle;
  enum error_code error;
  int number;

  error = signal_number(signal_name, &number);
  if (error)
    return error;
  error = open_identity(process, &handle);
  if (error)
    return error;
  if (handle.state != DP_PROCESS_ALIVE)
    return ERROR_PROCESS_NOT_FOUND;
  error = dp_signal_handle(&handle, number);
  dp_close_process(&handle);
  return error;
}

enum error_code signal_processes(struct process_identity process,
                                 struct cgroup_identity cgroup,
                                 const char *signal_name) {
  struct process_check check;
  enum error_code error;
  int number;

  error = signal_number(signal_name, &number);
  if (error)
    return error;
  check = check_process(process);
  if (check.error)
    return check.error;
  if (check.status == PROCESS_GONE)
    return ERROR_PROCESS_NOT_FOUND;
  return signal_cgroup(cgroup, number);
}

enum error_code verify_cleanup_provable(struct process_identity process) {
  struct dp_process_handle handle;
  enum error_code error = open_identity(process, &handle);
  bool owns = false;

  if (error || handle.state != DP_PROCESS_ALIVE) {
    dp_close_process(&handle);
    return error;
  }
  error = dp_process_owns_pid_namespace(&handle, &owns);
  dp_close_process(&handle);
  if (error)
    return error;
  return owns ? ERROR_NONE : ERROR_CLEANUP_UNPROVABLE;
}

enum error_code terminate_process(struct process_identity process) {
  struct dp_process_handle handle;
  enum error_code error = open_identity(process, &handle);

  if (error)
    return error;
  if (handle.state != DP_PROCESS_ALIVE)
    return collect_child_process(process.id);
  error = terminate_verified_process(&handle, process.id);
  dp_close_process(&handle);
  return error;
}
