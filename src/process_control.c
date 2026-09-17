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

struct process_check check_process(struct process_identity process) {
  struct process_check result = {PROCESS_GONE, ERROR_NONE};
  struct process_observation observed;

  if (process.id <= 0) {
    result.error = ERROR_INVALID_ARGUMENT;
    return result;
  }
  observed = observe_process(process.id);
  if (observed.error == ERROR_PROCESS_NOT_FOUND)
    return result;
  if (observed.error) {
    result.error = observed.error;
    return result;
  }
  if (observed.zombie) {
    result.error = collect_child_process(process.id);
    return result;
  }
  if (observed.identity.started_at == process.started_at)
    result.status = PROCESS_ALIVE;
  return result;
}

enum error_code start_process(struct process_identity process,
                              int execution_channel) {
  struct process_check check = check_process(process);

  if (check.error)
    return check.error;
  if (check.status == PROCESS_GONE)
    return ERROR_PROCESS_NOT_FOUND;
  return dp_resume_process(process.id, execution_channel, 5000U);
}

enum error_code signal_process(struct process_identity process,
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
  return dp_signal(process.id, number);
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

enum error_code terminate_process(struct process_identity process) {
  struct process_check check = check_process(process);

  if (check.error)
    return check.error;
  if (check.status == PROCESS_GONE)
    return collect_child_process(process.id);
  return terminate_child_process(process.id);
}
