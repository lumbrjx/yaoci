#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "logging.h"

static const char *debug_capture_path;

/** Redirect runtime diagnostics to path when requested. */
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

/** Record the invocation and retain the configured capture path. */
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
  if (fclose(stream) != 0) {
    return -1;
  }
  debug_capture_path = path;
  return 0;
}

void log_command_error(const char *command, enum error_code error) {
  fprintf(stderr, "yaoci: %s: %s\n", command, error_message(error));
}

enum error_code capture_config(const oci_config *config) {
  enum error_code error;
  char *json;
  FILE *stream;

  if (debug_capture_path == NULL)
    return ERROR_NONE;
  error = make_oci_json(config, &json);
  if (error)
    return error;
  stream = fopen(debug_capture_path, "a");
  if (stream == NULL) {
    free_oci_json(json);
    return ERROR_CONFIG_CAPTURE;
  }
  fprintf(stream, "OCI configuration:\n%s\n", json);
  free_oci_json(json);
  return fclose(stream) == 0 ? ERROR_NONE : ERROR_CONFIG_CAPTURE;
}
