#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "logging.h"

int configure_runtime_log(const char *path) {
  int log_fd;

  if (path == NULL || path[0] == '\0') {
    return 0;
  }

  log_fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (log_fd == -1) {
    return -1;
  }
  if (dup2(log_fd, STDERR_FILENO) == -1) {
    close(log_fd);
    return -1;
  }
  close(log_fd);
  return 0;
}

int configure_debug_capture(const char *path, int argc, char *argv[]) {
  FILE *stream;
  int index;

  if (path == NULL || path[0] == '\0') {
    return 0;
  }

  stream = fopen(path, "a");
  if (stream == NULL) {
    return -1;
  }

  fprintf(stream, "yaoci invocation:\n");
  for (index = 0; index < argc; index++) {
    fprintf(stream, "  argv[%d]: %s\n", index, argv[index]);
  }
  fclose(stream);
  return setenv("YAOCI_DEBUG_LOG", path, 1);
}
