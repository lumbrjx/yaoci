#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "yaoci/oci_config.h"

static int fail(enum error_code *error, enum error_code code) {
  if (error != NULL) {
    *error = code;
  }
  return -1;
}

int oci_config_load_bundle(const char *bundle, oci_config **config,
                           enum error_code *error) {
  char *parse_error = NULL;
  FILE *stream;
  struct stat stat_buffer;
  int bundle_fd;
  int config_fd;

  if (config == NULL || bundle == NULL) {
    return fail(error, ERROR_INVALID_ARGUMENT);
  }

  *config = NULL;
  if (error != NULL) {
    *error = ERROR_NONE;
  }

  bundle_fd = open(bundle, O_RDONLY);
  if (bundle_fd == -1) {
    return fail(error, ERROR_BUNDLE_OPEN);
  }
  if (fstat(bundle_fd, &stat_buffer) == -1 || !S_ISDIR(stat_buffer.st_mode)) {
    close(bundle_fd);
    return fail(error, ERROR_BUNDLE_NOT_DIRECTORY);
  }

  config_fd = openat(bundle_fd, "config.json", O_RDONLY);
  close(bundle_fd);
  if (config_fd == -1) {
    return fail(error, ERROR_CONFIG_OPEN);
  }
  if (fstat(config_fd, &stat_buffer) == -1 || !S_ISREG(stat_buffer.st_mode)) {
    close(config_fd);
    return fail(error, ERROR_CONFIG_NOT_REGULAR);
  }

  stream = fdopen(config_fd, "r");
  if (stream == NULL) {
    close(config_fd);
    return fail(error, ERROR_CONFIG_STREAM);
  }

  *config = runtime_spec_schema_config_schema_parse_file_stream(stream, NULL,
                                                                &parse_error);
  fclose(stream);
  free(parse_error);
  if (*config == NULL) {
    return fail(error, ERROR_CONFIG_PARSE);
  }

  return 0;
}

int oci_config_validate_linux(const oci_config *config,
                              enum error_code *error) {
  if (error != NULL) {
    *error = ERROR_NONE;
  }

  if (config == NULL) {
    return fail(error, ERROR_CONFIG_MISSING);
  }
  if (config->oci_version == NULL || config->oci_version[0] != '1' ||
      config->oci_version[1] != '.') {
    return fail(error, ERROR_UNSUPPORTED_OCI_VERSION);
  }
  if (config->root == NULL || config->root->path == NULL ||
      config->root->path[0] == '\0') {
    return fail(error, ERROR_ROOT_PATH_REQUIRED);
  }
  if (config->process == NULL) {
    return fail(error, ERROR_PROCESS_REQUIRED);
  }
  if (config->process->args_len == 0U || config->process->args == NULL ||
      config->process->args[0] == NULL || config->process->args[0][0] == '\0') {
    return fail(error, ERROR_PROCESS_ARGS_REQUIRED);
  }
  if (config->process->cwd == NULL || config->process->cwd[0] != '/') {
    return fail(error, ERROR_PROCESS_CWD_NOT_ABSOLUTE);
  }
  if (config->solaris != NULL || config->windows != NULL ||
      config->vm != NULL || config->zos != NULL || config->freebsd != NULL) {
    return fail(error, ERROR_NON_LINUX_CONFIG);
  }

  return 0;
}

void oci_config_free(oci_config *config) {
  if (config != NULL) {
    free_runtime_spec_schema_config_schema(config);
  }
}

const char *oci_config_version(const oci_config *config) {
  return config != NULL ? config->oci_version : NULL;
}

const char *oci_config_rootfs(const oci_config *config) {
  if (config == NULL || config->root == NULL) {
    return NULL;
  }

  return config->root->path;
}
