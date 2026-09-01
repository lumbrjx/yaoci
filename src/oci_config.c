#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ocispec/runtime_spec_schema_config_schema.h>

#include "yaoci/oci_config.h"

enum error_code load_oci_config(const char *bundle, oci_config **config) {
  char *parse_error = NULL;
  FILE *stream;
  struct stat stat_buffer;
  int bundle_fd;
  int config_fd;

  if (config == NULL || bundle == NULL) {
    return ERROR_INVALID_ARGUMENT;
  }

  *config = NULL;

  bundle_fd = open(bundle, O_RDONLY);
  if (bundle_fd == -1) {
    return ERROR_BUNDLE_OPEN;
  }
  if (fstat(bundle_fd, &stat_buffer) == -1 || !S_ISDIR(stat_buffer.st_mode)) {
    close(bundle_fd);
    return ERROR_BUNDLE_NOT_DIRECTORY;
  }

  config_fd = openat(bundle_fd, "config.json", O_RDONLY);
  close(bundle_fd);
  if (config_fd == -1) {
    return ERROR_CONFIG_OPEN;
  }
  if (fstat(config_fd, &stat_buffer) == -1 || !S_ISREG(stat_buffer.st_mode)) {
    close(config_fd);
    return ERROR_CONFIG_NOT_REGULAR;
  }

  stream = fdopen(config_fd, "r");
  if (stream == NULL) {
    close(config_fd);
    return ERROR_CONFIG_STREAM;
  }

  *config = runtime_spec_schema_config_schema_parse_file_stream(stream, NULL,
                                                                &parse_error);
  fclose(stream);
  free(parse_error);
  if (*config == NULL) {
    return ERROR_CONFIG_PARSE;
  }

  return ERROR_NONE;
}

enum error_code validate_oci_config(const oci_config *config) {
  if (config == NULL) {
    return ERROR_CONFIG_MISSING;
  }
  if (config->oci_version == NULL || config->oci_version[0] != '1' ||
      config->oci_version[1] != '.') {
    return ERROR_UNSUPPORTED_OCI_VERSION;
  }
  if (config->root == NULL || config->root->path == NULL ||
      config->root->path[0] == '\0') {
    return ERROR_ROOT_PATH_REQUIRED;
  }
  if (config->process == NULL) {
    return ERROR_PROCESS_REQUIRED;
  }
  if (config->process->args_len == 0U || config->process->args == NULL ||
      config->process->args[0] == NULL || config->process->args[0][0] == '\0') {
    return ERROR_PROCESS_ARGS_REQUIRED;
  }
  if (config->process->cwd == NULL || config->process->cwd[0] != '/') {
    return ERROR_PROCESS_CWD_NOT_ABSOLUTE;
  }
  if (config->solaris != NULL || config->windows != NULL ||
      config->vm != NULL || config->zos != NULL || config->freebsd != NULL) {
    return ERROR_NON_LINUX_CONFIG;
  }

  return ERROR_NONE;
}

void free_oci_config(oci_config *config) {
  if (config != NULL)
    free_runtime_spec_schema_config_schema(config);
}

const char *oci_version(const oci_config *config) {
  return config != NULL ? config->oci_version : NULL;
}

const char *oci_rootfs(const oci_config *config) {
  if (config == NULL || config->root == NULL) {
    return NULL;
  }

  return config->root->path;
}

char *const *oci_args(const oci_config *config) {
  if (config == NULL || config->process == NULL)
    return NULL;
  return config->process->args;
}

enum error_code make_oci_json(const oci_config *config, char **json) {
  char *generate_error = NULL;

  if (config == NULL || json == NULL)
    return ERROR_INVALID_ARGUMENT;
  *json = runtime_spec_schema_config_schema_generate_json(
      config, NULL, &generate_error);
  free(generate_error);
  return *json == NULL ? ERROR_CONFIG_CAPTURE : ERROR_NONE;
}

void free_oci_json(char *json) {
  free(json);
}
