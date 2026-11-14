#include <signal.h>

#include "process_kernel.h"
#include "yaoci/dp.h"

#define CHILD_WAIT_TIMEOUT_MS 5000U
#define CHILD_REAP_TIMEOUT_MS 100U

struct process_observation observe_process(pid_t process) {
  struct process_observation result = {0};
  struct dp_process_info observed = dp_inspect_process(process);

  result.identity.id = process;
  result.identity.started_at = observed.started_at;
  result.zombie = observed.zombie;
  result.error = observed.error;
  return result;
}

enum error_code wait_process_stopped(pid_t process) {
  struct dp_wait_result waited =
      dp_wait(process, true, CHILD_WAIT_TIMEOUT_MS);

  if (waited.state == DP_WAIT_TIMEOUT)
    return ERROR_PROCESS_TIMEOUT;
  return waited.state == DP_WAIT_EVENT && waited.stopped ? ERROR_NONE
                                                         : ERROR_PROCESS_CREATE;
}

enum error_code terminate_child_process(pid_t process) {
  enum error_code error = dp_signal(process, SIGKILL);
  struct dp_wait_result waited;

  if (error && error != ERROR_PROCESS_NOT_FOUND)
    return ERROR_PROCESS_CLEANUP;
  waited = dp_wait(process, false, CHILD_WAIT_TIMEOUT_MS);
  if (waited.state == DP_WAIT_EVENT)
    return ERROR_NONE;
  if (waited.state == DP_WAIT_NO_CHILD)
    return dp_wait_process_exit(process, CHILD_WAIT_TIMEOUT_MS);
  return waited.state == DP_WAIT_TIMEOUT ? ERROR_PROCESS_TIMEOUT
                                         : ERROR_PROCESS_CLEANUP;
}

enum error_code terminate_verified_process(
    const struct dp_process_handle *handle, pid_t process) {
  enum error_code error = dp_signal_handle(handle, SIGKILL);
  struct dp_wait_result waited;

  if (error && error != ERROR_PROCESS_NOT_FOUND)
    return ERROR_PROCESS_CLEANUP;
  waited = dp_wait(process, false, CHILD_WAIT_TIMEOUT_MS);
  if (waited.state == DP_WAIT_EVENT)
    return ERROR_NONE;
  if (waited.state == DP_WAIT_NO_CHILD)
    return dp_wait_handle_exit(handle, CHILD_WAIT_TIMEOUT_MS);
  return waited.state == DP_WAIT_TIMEOUT ? ERROR_PROCESS_TIMEOUT
                                         : ERROR_PROCESS_CLEANUP;
}

enum error_code collect_child_process(pid_t process) {
  struct dp_wait_result waited =
      dp_wait(process, false, CHILD_REAP_TIMEOUT_MS);

  if (waited.state == DP_WAIT_EVENT || waited.state == DP_WAIT_NO_CHILD)
    return ERROR_NONE;
  return waited.state == DP_WAIT_TIMEOUT ? ERROR_PROCESS_TIMEOUT
                                         : ERROR_PROCESS_CLEANUP;
}
