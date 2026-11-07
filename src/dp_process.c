#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/pidfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "yaoci/dp.h"

#define DP_WAIT_POLL_MS 10U

struct signal_request {
  pid_t process;
  int signal;
};

/** Attempt one signal delivery. */
static struct dp_attempt signal_attempt(void *context) {
  struct signal_request *request = context;

  if (kill(request->process, request->signal) == 0)
    return (struct dp_attempt){ERROR_NONE, false};
  return (struct dp_attempt){errno == ESRCH ? ERROR_PROCESS_NOT_FOUND
                                            : ERROR_PROCESS_SIGNAL,
                             errno == EINTR};
}

struct dp_pid_result dp_fork(void) {
  pid_t pid = fork();

  return pid == -1 ? (struct dp_pid_result){-1, ERROR_PROCESS_CREATE}
                   : (struct dp_pid_result){pid, ERROR_NONE};
}

struct dp_pid_result dp_clone(dp_child_entry entry, void *argument,
                              void *stack_top, int flags) {
  pid_t pid;

  if (entry == NULL || argument == NULL || stack_top == NULL)
    return (struct dp_pid_result){-1, ERROR_INVALID_ARGUMENT};
  pid = clone(entry, stack_top, flags, argument);
  return pid == -1 ? (struct dp_pid_result){-1, ERROR_PROCESS_CREATE}
                   : (struct dp_pid_result){pid, ERROR_NONE};
}

struct dp_fd_result dp_open_pidfd(int64_t process) {
  struct dp_fd_result result = {-1, ERROR_NONE};

  if (process <= 0 || process > INT_MAX) {
    result.error = ERROR_INVALID_ARGUMENT;
    return result;
  }
  result.descriptor = pidfd_open((pid_t)process, 0);
  if (result.descriptor == -1)
    result.error = errno == ESRCH ? ERROR_PROCESS_NOT_FOUND
                                  : ERROR_PROCESS_DESCRIPTOR;
  return result;
}

enum error_code dp_wait_process_exit(pid_t process, unsigned timeout_ms) {
  struct dp_fd_result handle = dp_open_pidfd(process);
  struct pollfd event;
  int result = -1;
  int attempt;

  if (handle.error == ERROR_PROCESS_NOT_FOUND)
    return ERROR_NONE;
  if (handle.error)
    return handle.error;
  event = (struct pollfd){.fd = handle.descriptor, .events = POLLIN};
  for (attempt = 0; attempt < 3; attempt++) {
    result = poll(&event, 1, (int)timeout_ms);
    if (result >= 0 || errno != EINTR)
      break;
  }
  close(handle.descriptor);
  if (result == 0)
    return ERROR_PROCESS_TIMEOUT;
  return result < 0 ? ERROR_PROCESS_CLEANUP : ERROR_NONE;
}

enum error_code dp_signal(pid_t process, int signal) {
  struct signal_request request = {process, signal};

  if (process <= 0 || signal <= 0)
    return ERROR_INVALID_ARGUMENT;
  return dp_run(signal_attempt, &request, (struct dp_policy){3, 100});
}

/** Observe one child event without blocking. */
static struct dp_wait_result observe_child(pid_t process,
                                           bool include_stopped) {
  struct dp_wait_result result = {DP_WAIT_FAILED, false, ERROR_NONE};
  int options = WNOHANG | (include_stopped ? WUNTRACED : 0);
  int status;
  int attempt;
  pid_t waited;

  if (process <= 0) {
    result.error = ERROR_INVALID_ARGUMENT;
    return result;
  }
  for (attempt = 0; attempt < 3; attempt++) {
    waited = waitpid(process, &status, options);
    if (waited > 0) {
      result.state = DP_WAIT_EVENT;
      result.stopped = WIFSTOPPED(status);
      return result;
    }
    if (waited == 0) {
      result.state = DP_WAIT_PENDING;
      return result;
    }
    if (errno == ECHILD) {
      result.state = DP_WAIT_NO_CHILD;
      return result;
    }
    if (errno != EINTR)
      break;
  }
  result.error = ERROR_PROCESS_CLEANUP;
  return result;
}

/** Return monotonic milliseconds, or -1 when the clock is unavailable. */
static long long monotonic_ms(void) {
  struct timespec now;

  if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    return -1;
  return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/** Pause between child observations without leaking interrupted sleeps. */
static enum error_code pause_ms(unsigned milliseconds) {
  struct timespec remaining = {(time_t)(milliseconds / 1000),
                               (long)(milliseconds % 1000) * 1000000};
  int attempt;

  for (attempt = 0; attempt < 3; attempt++) {
    if (nanosleep(&remaining, &remaining) == 0)
      return ERROR_NONE;
    if (errno != EINTR)
      return ERROR_PROCESS_INSPECT;
  }
  return ERROR_PROCESS_TIMEOUT;
}

struct dp_wait_result dp_wait(pid_t process, bool include_stopped,
                              unsigned timeout_ms) {
  struct dp_wait_result result;
  long long now = monotonic_ms();
  long long deadline;

  if (now == -1)
    return (struct dp_wait_result){DP_WAIT_FAILED, false,
                                   ERROR_PROCESS_INSPECT};
  deadline = now + timeout_ms;
  do {
    result = observe_child(process, include_stopped);
    if (result.state != DP_WAIT_PENDING || timeout_ms == 0)
      return result;
    if (pause_ms(DP_WAIT_POLL_MS) != ERROR_NONE)
      return (struct dp_wait_result){DP_WAIT_FAILED, false,
                                     ERROR_PROCESS_INSPECT};
    now = monotonic_ms();
    if (now == -1)
      return (struct dp_wait_result){DP_WAIT_FAILED, false,
                                     ERROR_PROCESS_INSPECT};
  } while (now < deadline);
  return (struct dp_wait_result){DP_WAIT_TIMEOUT, false,
                                 ERROR_PROCESS_TIMEOUT};
}

struct dp_child_report dp_wait_child_ready(int descriptor,
                                           unsigned timeout_ms) {
  struct pollfd event = {.fd = descriptor, .events = POLLIN | POLLHUP};
  struct dp_child_report reported;
  struct dp_fd_io received;
  int result = -1;
  int attempt;

  if (descriptor < 0)
    return (struct dp_child_report){.error = ERROR_INVALID_ARGUMENT};
  for (attempt = 0; attempt < 3; attempt++) {
    result = poll(&event, 1, (int)timeout_ms);
    if (result >= 0 || errno != EINTR)
      break;
  }
  if (result == 0)
    return (struct dp_child_report){.error = ERROR_PROCESS_TIMEOUT};
  if (result < 0 || (event.revents & (POLLERR | POLLNVAL)) != 0)
    return (struct dp_child_report){.error = ERROR_PROCESS_CREATE};
  received = dp_read(descriptor, &reported, sizeof(reported));
  if (received.error || received.size != sizeof(reported))
    return (struct dp_child_report){.error = ERROR_PROCESS_CREATE};
  return reported;
}
