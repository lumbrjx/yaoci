#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ocispec/runtime_spec_schema_config_schema.h>

#include "yaoci/oci_config.h"
#include "namespace_manager.h"

enum error_code load_config(const char *bundle, oci_config **config) {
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

enum error_code validate_config(const oci_config *config) {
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

void free_config(oci_config *config) {
  if (config != NULL)
    free_runtime_spec_schema_config_schema(config);
}

const char *config_version(const oci_config *config) {
  return config != NULL ? config->oci_version : NULL;
}

const char *config_rootfs(const oci_config *config) {
  if (config == NULL || config->root == NULL) {
    return NULL;
  }

  return config->root->path;
}

/** Return whether path is the bundle itself or one of its descendants. */
static bool inside_bundle(const char *bundle, const char *path) {
  size_t length = strlen(bundle);

  if (strcmp(bundle, "/") == 0)
    return *path == '/';
  return strncmp(bundle, path, length) == 0 &&
         (path[length] == '\0' || path[length] == '/');
}

enum error_code resolve_rootfs(const char *bundle, const oci_config *config,
                               char path[PATH_MAX]) {
  char bundle_path[PATH_MAX];
  char candidate[PATH_MAX];
  const char *configured_path;
  struct stat metadata;
  int length;

  if (bundle == NULL || config == NULL || path == NULL)
    return ERROR_INVALID_ARGUMENT;
  configured_path = config_rootfs(config);
  if (configured_path == NULL || *configured_path == '\0')
    return ERROR_ROOT_PATH_REQUIRED;
  if (realpath(bundle, bundle_path) == NULL)
    return ERROR_ROOTFS_RESOLVE;
  if (*configured_path == '/') {
    length = snprintf(candidate, sizeof(candidate), "%s", configured_path);
  } else {
    length = snprintf(candidate, sizeof(candidate), "%s/%s", bundle_path,
                      configured_path);
  }
  if (length < 0 || length >= PATH_MAX || realpath(candidate, path) == NULL)
    return ERROR_ROOTFS_RESOLVE;
  if (*configured_path != '/' && !inside_bundle(bundle_path, path))
    return ERROR_ROOTFS_OUTSIDE_BUNDLE;
  if (stat(path, &metadata) == -1)
    return ERROR_ROOTFS_RESOLVE;
  return S_ISDIR(metadata.st_mode) ? ERROR_NONE : ERROR_ROOTFS_NOT_DIRECTORY;
}

struct process_settings config_process(const oci_config *config) {
  struct process_settings settings = {0};

  if (config == NULL || config->process == NULL)
    return settings;
  settings.arguments = config->process->args;
  settings.environment = config->process->env;
  settings.directory = config->process->cwd;
  settings.terminal = config->process->terminal;
  if (config->linux != NULL) {
    size_t index;

    for (index = 0; index < config->linux->namespaces_len; index++) {
      const char *type = config->linux->namespaces[index]->type;

      if (strcmp(type, "mount") == 0)
        settings.namespaces |= PROCESS_NAMESPACE_MOUNT;
      else if (strcmp(type, "uts") == 0)
        settings.namespaces |= PROCESS_NAMESPACE_UTS;
      else if (strcmp(type, "ipc") == 0)
        settings.namespaces |= PROCESS_NAMESPACE_IPC;
      else if (strcmp(type, "network") == 0)
        settings.namespaces |= PROCESS_NAMESPACE_NETWORK;
      else if (strcmp(type, "cgroup") == 0)
        settings.namespaces |= PROCESS_NAMESPACE_CGROUP;
      else if (strcmp(type, "time") == 0)
        settings.namespaces |= PROCESS_NAMESPACE_TIME;
      else if (strcmp(type, "pid") == 0)
        settings.namespaces |= PROCESS_NAMESPACE_PID;
      else if (strcmp(type, "user") == 0)
        settings.namespaces |= PROCESS_NAMESPACE_USER;
    }
  }
  if (config->process->user != NULL) {
    settings.user.uid = config->process->user->uid;
    settings.user.gid = config->process->user->gid;
    settings.user.groups = config->process->user->additional_gids;
    settings.user.group_count = config->process->user->additional_gids_len;
    settings.user.configured = true;
  }
  return settings;
}

enum error_code make_config_json(const oci_config *config, char **json) {
  char *generate_error = NULL;

  if (config == NULL || json == NULL)
    return ERROR_INVALID_ARGUMENT;
  *json = runtime_spec_schema_config_schema_generate_json(
      config, NULL, &generate_error);
  free(generate_error);
  return *json == NULL ? ERROR_CONFIG_CAPTURE : ERROR_NONE;
}

void free_config_json(char *json) {
  free(json);
}
