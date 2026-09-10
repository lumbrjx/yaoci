#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "yaoci/dp.h"

struct root_request {
  const char *path;
  int descriptor;
};

struct pipe_request {
  int descriptors[2];
};

/** Attempt to open a rootfs directory. */
static struct dp_attempt open_root_attempt(void *context) {
  struct root_request *request = context;
  int descriptor = open(request->path, O_RDONLY | O_DIRECTORY | O_CLOEXEC |
                        O_NOFOLLOW);

  if (descriptor >= 0) {
    request->descriptor = descriptor;
    return (struct dp_attempt){ERROR_NONE, false};
  }
  return (struct dp_attempt){ERROR_ROOTFS_ENTER, errno == EINTR};
}

struct dp_fd_result dp_open_root(const char *path) {
  struct dp_fd_result result = {-1, ERROR_NONE};
  struct root_request request = {path, -1};
  if (path == NULL)
    return (struct dp_fd_result){-1, ERROR_INVALID_ARGUMENT};
  result.error = dp_run(open_root_attempt, &request,
                        (struct dp_policy){3, 100});
  result.descriptor = request.descriptor;
  return result;
}

struct dp_fd_result dp_reopen_root(int current, const char *path) {
  struct dp_fd_result reopened;
  struct stat before;
  struct stat after;

  if (current < 0 || path == NULL)
    return (struct dp_fd_result){-1, ERROR_INVALID_ARGUMENT};
  reopened = dp_open_root(path);
  if (reopened.error)
    return reopened;
  if (fstat(current, &before) == -1 ||
      fstat(reopened.descriptor, &after) == -1 ||
      before.st_dev != after.st_dev || before.st_ino != after.st_ino) {
    close(reopened.descriptor);
    return (struct dp_fd_result){-1, ERROR_ROOTFS_ENTER};
  }
  if (close(current) == -1) {
    close(reopened.descriptor);
    return (struct dp_fd_result){-1, ERROR_ROOTFS_ENTER};
  }
  return reopened;
}

/** Attempt to create a close-on-exec error pipe. */
static struct dp_attempt make_pipe_attempt(void *context) {
  struct pipe_request *request = context;

  if (pipe2(request->descriptors, O_CLOEXEC) == 0)
    return (struct dp_attempt){ERROR_NONE, false};
  return (struct dp_attempt){ERROR_PROCESS_CREATE, errno == EINTR};
}

struct dp_pipe_result dp_make_pipe(void) {
  struct dp_pipe_result result = {-1, -1, ERROR_NONE};
  struct pipe_request request = {{-1, -1}};

  result.error = dp_run(make_pipe_attempt, &request,
                        (struct dp_policy){3, 100});
  result.read_end = request.descriptors[0];
  result.write_end = request.descriptors[1];
  return result;
}

enum error_code dp_close(int descriptor) {
  return descriptor >= 0 && close(descriptor) == -1 ? ERROR_PROCESS_CLEANUP
                                                    : ERROR_NONE;
}

struct dp_fd_io dp_read(int descriptor, void *data, size_t size) {
  struct dp_fd_io result = {0, ERROR_NONE};
  unsigned interruptions = 0;

  if (descriptor < 0 || (data == NULL && size != 0))
    return (struct dp_fd_io){0, ERROR_INVALID_ARGUMENT};
  while (result.size < size) {
    ssize_t received =
        read(descriptor, (char *)data + result.size, size - result.size);

    if (received > 0) {
      result.size += (size_t)received;
      interruptions = 0;
    } else if (received == 0) {
      break;
    } else if (errno != EINTR || ++interruptions == 3) {
      result.error = ERROR_PROCESS_IO;
      break;
    }
  }
  return result;
}

struct dp_fd_io dp_write(int descriptor, const void *data, size_t size) {
  struct dp_fd_io result = {0, ERROR_NONE};
  unsigned interruptions = 0;

  if (descriptor < 0 || (data == NULL && size != 0))
    return (struct dp_fd_io){0, ERROR_INVALID_ARGUMENT};
  while (result.size < size) {
    ssize_t sent =
        write(descriptor, (const char *)data + result.size, size - result.size);

    if (sent > 0) {
      result.size += (size_t)sent;
      interruptions = 0;
    } else if (sent == -1 && errno == EINTR && ++interruptions < 3) {
      continue;
    } else {
      result.error = ERROR_PROCESS_IO;
      break;
    }
  }
  return result;
}
