#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#include "yaoci/dp.h"

/** Duplicate the child-owned read endpoint used for execution confirmation. */
static struct dp_fd_result open_execution_channel(pid_t process,
                                                  int channel) {
  char path[64];
  int descriptor;

  if (process <= 0 || channel < 0)
    return (struct dp_fd_result){-1, ERROR_INVALID_ARGUMENT};
  if (snprintf(path, sizeof(path), "/proc/%ld/fd/%d", (long)process,
               channel) < 0)
    return (struct dp_fd_result){-1, ERROR_PROCESS_START};
  descriptor = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  return descriptor == -1
             ? (struct dp_fd_result){-1, ERROR_PROCESS_START}
             : (struct dp_fd_result){descriptor, ERROR_NONE};
}

/** Wait until execution reports an error or closes its inherited channel. */
static enum error_code wait_for_execution(int descriptor,
                                          unsigned timeout_ms) {
  struct pollfd event = {.fd = descriptor, .events = POLLIN | POLLHUP};
  struct dp_child_report reported;
  struct dp_fd_io received;
  int result;
  int attempt;

  for (attempt = 0; attempt < 3; attempt++) {
    result = poll(&event, 1, (int)timeout_ms);
    if (result >= 0 || errno != EINTR)
      break;
  }
  if (result == 0)
    return ERROR_PROCESS_TIMEOUT;
  if (result < 0 || (event.revents & (POLLERR | POLLNVAL)) != 0)
    return ERROR_PROCESS_START;
  received = dp_read(descriptor, &reported, sizeof(reported));
  if (received.error)
    return ERROR_PROCESS_START;
  if (received.size == 0)
    return ERROR_NONE;
  if (received.size != sizeof(reported) || reported.error == ERROR_NONE)
    return ERROR_PROCESS_START;
  /* Keep the child's errno, operation and path for the START command. */
  errno = reported.detail.system_errno;
  return dp_record_failure(reported.error, reported.detail.operation,
                           reported.detail.subject);
}

enum error_code dp_resume_process(const struct dp_process_handle *handle,
                                  pid_t process, int execution_channel,
                                  unsigned timeout_ms) {
  struct dp_fd_result channel;
  enum error_code error;

  if (handle == NULL || handle->descriptor < 0)
    return ERROR_INVALID_ARGUMENT;
  channel = open_execution_channel(process, execution_channel);
  if (channel.error)
    return channel.error;
  /*
   * The channel was opened through the numeric PID. A process that has not
   * exited cannot have had its PID reused, so a still-quiet handle proves the
   * descriptor came from the validated process.
   */
  error = dp_wait_handle_exit(handle, 0);
  if (error == ERROR_NONE) {
    dp_close(channel.descriptor);
    return ERROR_PROCESS_NOT_FOUND;
  }
  error = error == ERROR_PROCESS_TIMEOUT ? ERROR_NONE : error;
  if (!error)
    error = dp_signal_handle(handle, SIGCONT);
  if (!error)
    error = wait_for_execution(channel.descriptor, timeout_ms);
  if (dp_close(channel.descriptor) && !error)
    error = ERROR_PROCESS_START;
  return error;
}
