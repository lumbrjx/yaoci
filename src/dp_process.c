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

/**
 * Copy the current process. fork() returns twice: the child's PID in the
 * parent and 0 in the child.
 */
struct dp_pid_result dp_fork(void) {
  pid_t pid = fork();

  return pid == -1 ? (struct dp_pid_result){-1, ERROR_PROCESS_CREATE}
                   : (struct dp_pid_result){pid, ERROR_NONE};
}

/**
 * Like fork, but the child starts in entry(argument) on the given stack,
 * and flags such as CLONE_NEWPID create namespaces for it at birth.
 * stack_top is the end of the stack buffer, because the stack grows down.
 */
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

/** Wait for a pidfd to become readable, which means its process exited. */
static enum error_code poll_exit(int descriptor, unsigned timeout_ms) {
  struct pollfd event = {.fd = descriptor, .events = POLLIN};
  int result = -1;
  int attempt;

  for (attempt = 0; attempt < 3; attempt++) {
    result = poll(&event, 1, (int)timeout_ms);
    if (result >= 0 || errno != EINTR)
      break;
  }
  if (result == 0)
    return ERROR_PROCESS_TIMEOUT;
  return result < 0 ? ERROR_PROCESS_CLEANUP : ERROR_NONE;
}

enum error_code dp_wait_process_exit(pid_t process, unsigned timeout_ms) {
  struct dp_fd_result handle = dp_open_pidfd(process);
  enum error_code error;

  if (handle.error == ERROR_PROCESS_NOT_FOUND)
    return ERROR_NONE;
  if (handle.error)
    return handle.error;
  error = poll_exit(handle.descriptor, timeout_ms);
  close(handle.descriptor);
  return error;
}

struct dp_process_handle dp_open_process(pid_t process, uint64_t started_at) {
  struct dp_process_handle handle = {-1, DP_PROCESS_GONE, ERROR_NONE};
  struct dp_fd_result opened = dp_open_pidfd(process);
  struct dp_process_info observed;

  if (opened.error == ERROR_PROCESS_NOT_FOUND)
    return handle;
  if (opened.error) {
    handle.error = opened.error;
    return handle;
  }
  /* The start time is read while the pidfd is held. */
  observed = dp_inspect_process(process);
  if (observed.error == ERROR_PROCESS_NOT_FOUND ||
      (!observed.error && observed.started_at != started_at)) {
    close(opened.descriptor);
    return handle;
  }
  if (observed.error) {
    close(opened.descriptor);
    handle.error = observed.error;
    return handle;
  }
  handle.descriptor = opened.descriptor;
  handle.state = observed.zombie ? DP_PROCESS_ZOMBIE : DP_PROCESS_ALIVE;
  return handle;
}

void dp_close_process(struct dp_process_handle *handle) {
  if (handle == NULL)
    return;
  if (handle->descriptor >= 0)
    close(handle->descriptor);
  handle->descriptor = -1;
  handle->state = DP_PROCESS_GONE;
}

enum error_code dp_signal_handle(const struct dp_process_handle *handle,
                                 int signal) {
  int attempt;

  if (handle == NULL || handle->descriptor < 0 || signal <= 0)
    return ERROR_INVALID_ARGUMENT;
  for (attempt = 0; attempt < 3; attempt++) {
    if (pidfd_send_signal(handle->descriptor, signal, NULL, 0) == 0)
      return ERROR_NONE;
    if (errno == ESRCH)
      return ERROR_PROCESS_NOT_FOUND;
    if (errno != EINTR)
      break;
  }
  return ERROR_PROCESS_SIGNAL;
}

enum error_code dp_wait_handle_exit(const struct dp_process_handle *handle,
                                    unsigned timeout_ms) {
  if (handle == NULL || handle->descriptor < 0)
    return ERROR_INVALID_ARGUMENT;
  return poll_exit(handle->descriptor, timeout_ms);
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
