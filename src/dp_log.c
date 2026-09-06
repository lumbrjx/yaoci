#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "yaoci/dp.h"

struct open_log_request {
  const char *path;
  int descriptor;
};

struct redirect_request {
  int source;
};

/** Attempt to open one append-only log destination. */
static struct dp_attempt open_log_attempt(void *context) {
  struct open_log_request *request = context;

  request->descriptor = open(request->path, O_WRONLY | O_CREAT | O_APPEND |
                                                O_CLOEXEC | O_NOFOLLOW,
                             0644);
  if (request->descriptor >= 0)
    return (struct dp_attempt){ERROR_NONE, false};
  return (struct dp_attempt){ERROR_OUTPUT, errno == EINTR};
}

/** Open a log destination using the standard bounded delivery policy. */
static struct dp_fd_result open_log(const char *path) {
  struct open_log_request request = {path, -1};
  enum error_code error;

  error = dp_run(open_log_attempt, &request, (struct dp_policy){3, 100});
  return (struct dp_fd_result){request.descriptor, error};
}

/** Attempt to replace standard error with an opened log destination. */
static struct dp_attempt redirect_attempt(void *context) {
  struct redirect_request *request = context;

  if (dup2(request->source, STDERR_FILENO) >= 0)
    return (struct dp_attempt){ERROR_NONE, false};
  return (struct dp_attempt){ERROR_OUTPUT, errno == EINTR};
}

enum error_code dp_redirect_errors(const char *path) {
  struct dp_fd_result log;
  struct redirect_request request;
  enum error_code error;

  if (path == NULL || *path == '\0')
    return ERROR_INVALID_ARGUMENT;
  log = open_log(path);
  if (log.error)
    return log.error;
  request.source = log.descriptor;
  error = dp_run(redirect_attempt, &request, (struct dp_policy){3, 100});
  close(log.descriptor);
  return error;
}

/** Deliver every fragment to an already-opened log destination. */
static enum error_code write_fragments(int descriptor,
                                       const struct dp_text *fragments,
                                       size_t count) {
  size_t index;

  for (index = 0; index < count; index++) {
    struct dp_fd_io written =
        dp_write(descriptor, fragments[index].data, fragments[index].size);

    if (written.error)
      return ERROR_OUTPUT;
  }
  return ERROR_NONE;
}

enum error_code dp_write_text(enum dp_output output,
                              const struct dp_text *fragments,
                              size_t fragment_count) {
  int descriptor;

  if (fragments == NULL && fragment_count != 0)
    return ERROR_INVALID_ARGUMENT;
  if (output == DP_OUTPUT_STANDARD)
    descriptor = STDOUT_FILENO;
  else if (output == DP_OUTPUT_ERROR)
    descriptor = STDERR_FILENO;
  else
    return ERROR_INVALID_ARGUMENT;
  return write_fragments(descriptor, fragments, fragment_count);
}

enum error_code dp_append_text(const char *path,
                               const struct dp_text *fragments,
                               size_t fragment_count) {
  struct dp_fd_result log;
  enum error_code error;

  if (path == NULL || *path == '\0' ||
      (fragments == NULL && fragment_count != 0))
    return ERROR_INVALID_ARGUMENT;
  log = open_log(path);
  if (log.error)
    return log.error;
  error = write_fragments(log.descriptor, fragments, fragment_count);
  if (close(log.descriptor) == -1 && !error)
    error = ERROR_OUTPUT;
  return error;
}
