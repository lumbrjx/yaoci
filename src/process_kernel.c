#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "process_kernel.h"

#define CHILD_WAIT_TIMEOUT_MS 5000U
#define CHILD_WAIT_POLL_MS 10U
#define CHILD_REAP_TIMEOUT_MS 100U

/** Read monotonic time in milliseconds for bounded wait deadlines. */
static int64_t now_ms(void) {
  struct timespec now;

  if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    return -1;
  return now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/** Wait for a child event until a monotonic deadline. */
static int wait_child(pid_t process, int *status, int options,
                      unsigned timeout_ms) {
  const struct timespec pause = {0, CHILD_WAIT_POLL_MS * 1000000};
  int64_t now = now_ms();
  int64_t deadline;
  int result;

  if (now == -1)
    return -1;
  deadline = now + timeout_ms;
  do {
    result = waitpid(process, status, options | WNOHANG);
    if (result > 0 || (result == -1 && errno != EINTR))
      return result;
    if (result == 0 && timeout_ms == 0)
      return 0;
    if (nanosleep(&pause, NULL) == -1 && errno != EINTR)
      return -1;
    now = now_ms();
    if (now == -1)
      return -1;
  } while (now < deadline);
  errno = ETIMEDOUT;
  return -1;
}

struct process_observation observe_process(pid_t process) {
  struct process_observation result = {0};
  char path[64];
  char buffer[4096];
  char *field;
  FILE *stream;
  int index;

  result.identity.id = process;
  if (snprintf(path, sizeof(path), "/proc/%ld/stat", (long)process) < 0) {
    result.error = ERROR_PROCESS_INSPECT;
    return result;
  }
  stream = fopen(path, "r");
  if (stream == NULL) {
    result.error = errno == ENOENT ? ERROR_PROCESS_NOT_FOUND
                                   : ERROR_PROCESS_INSPECT;
    return result;
  }
  if (fgets(buffer, sizeof(buffer), stream) == NULL) {
    fclose(stream);
    result.error = ERROR_PROCESS_INSPECT;
    return result;
  }
  if (fclose(stream) != 0) {
    result.error = ERROR_PROCESS_INSPECT;
    return result;
  }
  field = strrchr(buffer, ')');
  if (field == NULL || field[1] != ' ') {
    result.error = ERROR_PROCESS_INSPECT;
    return result;
  }
  field += 2;
  result.zombie = *field == 'Z';
  for (index = 3; index < 22; index++) {
    field = strchr(field, ' ');
    if (field == NULL) {
      result.error = ERROR_PROCESS_INSPECT;
      return result;
    }
    while (*field == ' ')
      field++;
  }
  errno = 0;
  result.identity.started_at = strtoull(field, &field, 10);
  if (errno != 0 || *field != ' ')
    result.error = ERROR_PROCESS_INSPECT;
  return result;
}

enum error_code wait_process_stopped(pid_t process) {
  int status;

  if (wait_child(process, &status, WUNTRACED, CHILD_WAIT_TIMEOUT_MS) == -1)
    return errno == ETIMEDOUT ? ERROR_PROCESS_TIMEOUT : ERROR_PROCESS_CREATE;
  return WIFSTOPPED(status) ? ERROR_NONE : ERROR_PROCESS_CREATE;
}

enum error_code terminate_child_process(pid_t process) {
  int status;

  if (kill(process, SIGKILL) == -1 && errno != ESRCH)
    return ERROR_PROCESS_CLEANUP;
  if (wait_child(process, &status, 0, CHILD_WAIT_TIMEOUT_MS) == -1) {
    if (errno == ECHILD)
      return ERROR_NONE;
    return errno == ETIMEDOUT ? ERROR_PROCESS_TIMEOUT : ERROR_PROCESS_CLEANUP;
  }
  return ERROR_NONE;
}

enum error_code collect_child_process(pid_t process) {
  int status;

  if (wait_child(process, &status, 0, CHILD_REAP_TIMEOUT_MS) >= 0 ||
      errno == ECHILD)
    return ERROR_NONE;
  return errno == ETIMEDOUT ? ERROR_PROCESS_TIMEOUT : ERROR_PROCESS_CLEANUP;
}
