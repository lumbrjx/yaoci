#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "yaoci/dp.h"

struct bundle_request {
  const char *path;
  int descriptor;
};

struct config_request {
  int bundle;
  int descriptor;
};

struct metadata_request {
  int descriptor;
  struct stat metadata;
  enum error_code failure;
};

struct root_metadata_request {
  const char *path;
  struct stat metadata;
};

/** Return the config-open error appropriate for a failed bundle lookup. */
static enum error_code bundle_open_error(void) {
  return errno == ENOTDIR ? ERROR_BUNDLE_NOT_DIRECTORY : ERROR_BUNDLE_OPEN;
}

/** Attempt to open one bundle directory. */
static struct dp_attempt open_bundle_attempt(void *context) {
  struct bundle_request *request = context;

  request->descriptor = open(request->path, O_RDONLY | O_DIRECTORY | O_CLOEXEC |
                                                O_NOFOLLOW);
  if (request->descriptor >= 0)
    return (struct dp_attempt){ERROR_NONE, false};
  return (struct dp_attempt){bundle_open_error(), errno == EINTR};
}

/** Open a bundle directory without following its final symbolic link. */
static struct dp_fd_result open_bundle(const char *path) {
  struct bundle_request request = {path, -1};
  enum error_code error =
      dp_run(open_bundle_attempt, &request, (struct dp_policy){3, 100});

  return (struct dp_fd_result){request.descriptor, error};
}

/** Attempt to inspect one opened configuration descriptor. */
static struct dp_attempt inspect_config_attempt(void *context) {
  struct metadata_request *request = context;

  if (fstat(request->descriptor, &request->metadata) == 0)
    return (struct dp_attempt){ERROR_NONE, false};
  return (struct dp_attempt){request->failure, errno == EINTR};
}

/** Verify that an opened configuration descriptor names a regular file. */
static enum error_code check_config(int descriptor) {
  struct metadata_request request = {
      descriptor, {0}, ERROR_CONFIG_OPEN};
  enum error_code error =
      dp_run(inspect_config_attempt, &request, (struct dp_policy){3, 100});

  if (error)
    return error;
  return S_ISREG(request.metadata.st_mode) ? ERROR_NONE
                                           : ERROR_CONFIG_NOT_REGULAR;
}

/** Attempt to open config.json below one bundle descriptor. */
static struct dp_attempt open_config_attempt(void *context) {
  struct config_request *request = context;

  request->descriptor = openat(request->bundle, "config.json",
                               O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (request->descriptor >= 0)
    return (struct dp_attempt){ERROR_NONE, false};
  return (struct dp_attempt){ERROR_CONFIG_OPEN, errno == EINTR};
}

/** Open config.json relative to a trusted bundle descriptor. */
static struct dp_fd_result open_config_file(int bundle) {
  struct config_request request = {bundle, -1};
  enum error_code error =
      dp_run(open_config_attempt, &request, (struct dp_policy){3, 100});

  if (error)
    return (struct dp_fd_result){-1, ERROR_CONFIG_OPEN};
  error = check_config(request.descriptor);
  if (error) {
    close(request.descriptor);
    request.descriptor = -1;
  }
  return (struct dp_fd_result){request.descriptor, error};
}

struct dp_stream_result dp_open_config(const char *bundle) {
  struct dp_stream_result result = {NULL, ERROR_NONE};
  struct dp_fd_result directory;
  struct dp_fd_result file;

  if (bundle == NULL)
    return (struct dp_stream_result){NULL, ERROR_INVALID_ARGUMENT};
  directory = open_bundle(bundle);
  if (directory.error)
    return (struct dp_stream_result){NULL, directory.error};
  file = open_config_file(directory.descriptor);
  close(directory.descriptor);
  if (file.error)
    return (struct dp_stream_result){NULL, file.error};
  result.stream = fdopen(file.descriptor, "r");
  if (result.stream == NULL) {
    close(file.descriptor);
    result.error = ERROR_CONFIG_STREAM;
  }
  return result;
}

enum error_code dp_close_config(FILE *stream) {
  if (stream == NULL)
    return ERROR_INVALID_ARGUMENT;
  return fclose(stream) == 0 ? ERROR_NONE : ERROR_CONFIG_STREAM;
}

/** Return whether path is the bundle itself or one of its descendants. */
static bool inside_bundle(const char *bundle, const char *path) {
  size_t length = strlen(bundle);

  if (strcmp(bundle, "/") == 0)
    return *path == '/';
  return strncmp(bundle, path, length) == 0 &&
         (path[length] == '\0' || path[length] == '/');
}

/** Build an absolute root candidate without allocating memory. */
static enum error_code make_root_candidate(const char *bundle,
                                           const char *configured,
                                           char candidate[PATH_MAX]) {
  int length;

  if (*configured == '/')
    length = snprintf(candidate, PATH_MAX, "%s", configured);
  else
    length = snprintf(candidate, PATH_MAX, "%s/%s", bundle, configured);
  return length < 0 || length >= PATH_MAX ? ERROR_ROOTFS_RESOLVE : ERROR_NONE;
}

/** Attempt to inspect one resolved root path. */
static struct dp_attempt inspect_root_attempt(void *context) {
  struct root_metadata_request *request = context;

  if (stat(request->path, &request->metadata) == 0)
    return (struct dp_attempt){ERROR_NONE, false};
  return (struct dp_attempt){ERROR_ROOTFS_RESOLVE, errno == EINTR};
}

/** Verify that a resolved root path names a directory. */
static enum error_code check_root_directory(const char *path) {
  struct root_metadata_request request = {path, {0}};
  enum error_code error =
      dp_run(inspect_root_attempt, &request, (struct dp_policy){3, 100});

  if (error)
    return error;
  return S_ISDIR(request.metadata.st_mode) ? ERROR_NONE
                                           : ERROR_ROOTFS_NOT_DIRECTORY;
}

struct dp_path_result dp_canonical_path(const char *path) {
  struct dp_path_result result = {{0}, ERROR_NONE};

  if (path == NULL)
    return (struct dp_path_result){{0}, ERROR_INVALID_ARGUMENT};
  if (realpath(path, result.path) == NULL)
    result.error = ERROR_BUNDLE_OPEN;
  return result;
}

struct dp_path_result dp_resolve_root(const char *bundle,
                                      const char *configured_path) {
  struct dp_path_result result = {{0}, ERROR_NONE};
  char bundle_path[PATH_MAX];
  char candidate[PATH_MAX];

  if (bundle == NULL || configured_path == NULL || *configured_path == '\0')
    return (struct dp_path_result){{0}, ERROR_INVALID_ARGUMENT};
  if (realpath(bundle, bundle_path) == NULL)
    result.error = ERROR_ROOTFS_RESOLVE;
  if (!result.error)
    result.error = make_root_candidate(bundle_path, configured_path, candidate);
  if (!result.error && realpath(candidate, result.path) == NULL)
    result.error = ERROR_ROOTFS_RESOLVE;
  if (!result.error && *configured_path != '/' &&
      !inside_bundle(bundle_path, result.path))
    result.error = ERROR_ROOTFS_OUTSIDE_BUNDLE;
  if (!result.error)
    result.error = check_root_directory(result.path);
  return result;
}
