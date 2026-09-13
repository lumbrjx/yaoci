#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "yaoci/dp.h"

/** Return an invalid handle suitable for an error result. */
static struct dp_socket empty_socket(void) {
  struct dp_socket socket = {.descriptor = -1};

  return socket;
}

/** Copy a validated filesystem path into a socket address. */
static enum error_code make_address(const char *path,
                                    struct sockaddr_un *address) {
  size_t length;

  if (path == NULL || *path == '\0')
    return ERROR_SOCKET_PATH;
  length = strlen(path);
  if (length >= sizeof(address->sun_path))
    return ERROR_SOCKET_PATH;
  *address = (struct sockaddr_un){0};
  address->sun_family = AF_UNIX;
  memcpy(address->sun_path, path, length + 1);
  return ERROR_NONE;
}

struct dp_socket_result dp_socket_set_nonblocking(struct dp_socket socket,
                                            bool enabled) {
  struct dp_socket_result result = {.socket = socket};
  int flags = fcntl(socket.descriptor, F_GETFL);

  if (flags == -1) {
    result.error = ERROR_SOCKET_FLAGS;
    return result;
  }
  if (enabled)
    flags |= O_NONBLOCK;
  else
    flags &= ~O_NONBLOCK;
  if (fcntl(socket.descriptor, F_SETFL, flags) == -1) {
    result.error = ERROR_SOCKET_FLAGS;
    return result;
  }
  result.socket.nonblocking = enabled;
  return result;
}

/** Open a close-on-exec Unix stream socket with the requested mode. */
static struct dp_socket_result open_socket(bool nonblocking) {
  struct dp_socket_result result = {.socket = empty_socket()};
  struct dp_socket_result configured;

  result.socket.descriptor = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (result.socket.descriptor == -1) {
    result.error = ERROR_SOCKET_CREATE;
    return result;
  }
  configured = dp_socket_set_nonblocking(result.socket, nonblocking);
  if (configured.error) {
    close(result.socket.descriptor);
    result.socket.descriptor = -1;
    result.error = configured.error;
    return result;
  }
  return configured;
}

/** Close a failed socket result and remove any path it owns. */
static struct dp_socket_result fail_socket(struct dp_socket_result result,
                                        enum error_code error) {
  result.error = error;
  dp_socket_close(result.socket);
  result.socket = empty_socket();
  return result;
}

struct dp_socket_result dp_socket_listen(struct dp_socket_options options) {
  struct sockaddr_un address;
  struct dp_socket_result result = open_socket(options.nonblocking);

  if (result.error)
    return result;
  result.error = make_address(options.path, &address);
  if (result.error)
    return fail_socket(result, result.error);
  if (bind(result.socket.descriptor, (struct sockaddr *)&address,
           sizeof(address)) == -1) {
    return fail_socket(result, ERROR_SOCKET_CREATE);
  }
  result.socket.owns_path = true;
  memcpy(result.socket.path, options.path, strlen(options.path) + 1);
  if (chmod(options.path, options.permissions) == -1) {
    return fail_socket(result, ERROR_SOCKET_PERMISSIONS);
  }
  if (listen(result.socket.descriptor, SOMAXCONN) == -1) {
    return fail_socket(result, ERROR_SOCKET_CREATE);
  }
  return result;
}

struct dp_socket_result dp_socket_connect(struct dp_socket_options options) {
  struct sockaddr_un address;
  struct dp_socket_result result = open_socket(false);
  struct dp_socket_result configured;

  if (result.error)
    return result;
  result.error = make_address(options.path, &address);
  if (result.error)
    return fail_socket(result, result.error);
  if (connect(result.socket.descriptor, (struct sockaddr *)&address,
              sizeof(address)) == -1) {
    return fail_socket(result, ERROR_SOCKET_CONNECT);
  }
  configured = dp_socket_set_nonblocking(result.socket, options.nonblocking);
  if (configured.error) {
    return fail_socket(result, configured.error);
  }
  return configured;
}

struct dp_socket_result dp_socket_accept(struct dp_socket listener) {
  struct dp_socket_result result = {.socket = empty_socket()};
  int flags = SOCK_CLOEXEC;

  if (listener.nonblocking)
    flags |= SOCK_NONBLOCK;
  result.socket.descriptor = accept4(listener.descriptor, NULL, NULL, flags);
  if (result.socket.descriptor == -1) {
    result.error = ERROR_SOCKET_ACCEPT;
    return result;
  }
  result.socket.nonblocking = listener.nonblocking;
  return result;
}

struct dp_socket_io dp_socket_read(struct dp_socket socket, void *data,
                             size_t capacity) {
  struct dp_socket_io result = {0};
  ssize_t size;

  if (data == NULL && capacity != 0) {
    result.error = ERROR_INVALID_ARGUMENT;
    return result;
  }
  size = recv(socket.descriptor, data, capacity, 0);
  if (size == -1)
    result.error = ERROR_SOCKET_IO;
  else
    result.size = (size_t)size;
  return result;
}

struct dp_socket_io dp_socket_write(struct dp_socket socket, const void *data,
                              size_t size) {
  struct dp_socket_io result = {0};
  ssize_t written;

  if (data == NULL && size != 0) {
    result.error = ERROR_INVALID_ARGUMENT;
    return result;
  }
  written = send(socket.descriptor, data, size, MSG_NOSIGNAL);
  if (written == -1)
    result.error = ERROR_SOCKET_IO;
  else
    result.size = (size_t)written;
  return result;
}

enum error_code dp_socket_send_fd(struct dp_socket socket, int descriptor,
                                  const char *name) {
  size_t name_size;
  struct iovec payload;
  union {
    struct cmsghdr alignment;
    char bytes[CMSG_SPACE(sizeof(descriptor))];
  } control = {0};
  struct msghdr message = {0};
  struct cmsghdr *header;

  if (descriptor < 0 || name == NULL || *name == '\0')
    return ERROR_INVALID_ARGUMENT;
  name_size = strlen(name);
  if (name_size > DP_DESCRIPTOR_NAME_MAX)
    return ERROR_INVALID_ARGUMENT;
  payload = (struct iovec){(void *)name, name_size};
  message.msg_iov = &payload;
  message.msg_iovlen = 1;
  message.msg_control = control.bytes;
  message.msg_controllen = sizeof(control.bytes);
  header = CMSG_FIRSTHDR(&message);
  header->cmsg_level = SOL_SOCKET;
  header->cmsg_type = SCM_RIGHTS;
  header->cmsg_len = CMSG_LEN(sizeof(descriptor));
  memcpy(CMSG_DATA(header), &descriptor, sizeof(descriptor));
  return sendmsg(socket.descriptor, &message, MSG_NOSIGNAL) ==
                 (ssize_t)name_size
             ? ERROR_NONE
             : ERROR_SOCKET_DESCRIPTOR;
}

struct dp_descriptor_result dp_socket_receive_fd(struct dp_socket socket) {
  struct dp_descriptor_result result = {.descriptor = -1};
  struct iovec payload = {result.name, DP_DESCRIPTOR_NAME_MAX};
  union {
    struct cmsghdr alignment;
    char bytes[CMSG_SPACE(sizeof(result.descriptor))];
  } control = {0};
  struct msghdr message = {0};
  struct cmsghdr *header;
  ssize_t received;

  message.msg_iov = &payload;
  message.msg_iovlen = 1;
  message.msg_control = control.bytes;
  message.msg_controllen = sizeof(control.bytes);
  received = recvmsg(socket.descriptor, &message, MSG_CMSG_CLOEXEC);
  if (received <= 0 || (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0) {
    result.error = ERROR_SOCKET_DESCRIPTOR;
    return result;
  }
  header = CMSG_FIRSTHDR(&message);
  if (header == NULL || header->cmsg_level != SOL_SOCKET ||
      header->cmsg_type != SCM_RIGHTS ||
      header->cmsg_len != CMSG_LEN(sizeof(result.descriptor))) {
    result.error = ERROR_SOCKET_DESCRIPTOR;
    return result;
  }
  memcpy(&result.descriptor, CMSG_DATA(header), sizeof(result.descriptor));
  result.name[received] = '\0';
  return result;
}

enum error_code dp_socket_close(struct dp_socket socket) {
  enum error_code error = ERROR_NONE;

  if (socket.descriptor >= 0 && close(socket.descriptor) == -1)
    error = ERROR_SOCKET_CLOSE;
  if (socket.owns_path && unlink(socket.path) == -1 && errno != ENOENT)
    error = ERROR_SOCKET_CLOSE;
  return error;
}
