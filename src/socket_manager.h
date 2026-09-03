#ifndef YAOCI_SOCKET_MANAGER_H
#define YAOCI_SOCKET_MANAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "yaoci/errors.h"

#define LOCAL_SOCKET_PATH_MAX 108

/** Socket creation policy expressed without raw descriptor flags. */
struct socket_options {
  const char *path;
  mode_t permissions;
  bool nonblocking;
};

/** Stack-owned Unix socket and any filesystem path it owns. */
struct local_socket {
  int descriptor;
  char path[LOCAL_SOCKET_PATH_MAX];
  bool owns_path;
  bool nonblocking;
};

/** Socket creation or connection outcome. */
struct socket_result {
  struct local_socket socket;
  enum error_code error;
};

/** Result of one socket read or write operation. */
struct socket_io {
  size_t size;
  enum error_code error;
};

/** Result of receiving an open descriptor from another process. */
struct descriptor_result {
  int descriptor;
  enum error_code error;
};

/** Create, bind, protect, and listen on a Unix socket. */
struct socket_result socket_listen(struct socket_options options);

/** Connect to an existing Unix socket. */
struct socket_result socket_connect(struct socket_options options);

/** Accept one connection using the listener's descriptor policy. */
struct socket_result socket_accept(struct local_socket listener);

/** Change whether socket operations return immediately when not ready. */
struct socket_result socket_set_nonblocking(struct local_socket socket,
                                            bool enabled);

/** Read once and report both the byte count and any error. */
struct socket_io socket_read(struct local_socket socket, void *data,
                             size_t capacity);

/** Write once and report both the byte count and any error. */
struct socket_io socket_write(struct local_socket socket, const void *data,
                              size_t size);

/** Transfer an open descriptor over a connected Unix socket. */
enum error_code socket_send_descriptor(struct local_socket socket,
                                       int descriptor);

/** Receive an open descriptor sent over a connected Unix socket. */
struct descriptor_result socket_receive_descriptor(struct local_socket socket);

/** Close a socket and remove the path created by a listener. */
enum error_code socket_close(struct local_socket socket);

#endif /* YAOCI_SOCKET_MANAGER_H */
