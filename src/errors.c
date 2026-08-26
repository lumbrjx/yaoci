#include "yaoci/errors.h"

const char *error_message(enum error_code code) {
  switch (code) {
  case ERROR_NONE:
    return "no error";
  case ERROR_INVALID_ARGUMENT:
    return "invalid argument";
  case ERROR_BUNDLE_OPEN:
    return "cannot open bundle";
  case ERROR_BUNDLE_NOT_DIRECTORY:
    return "bundle is not a directory";
  case ERROR_CONFIG_OPEN:
    return "cannot open config.json";
  case ERROR_CONFIG_NOT_REGULAR:
    return "config.json is not a regular file";
  case ERROR_CONFIG_STREAM:
    return "cannot open config.json stream";
  case ERROR_CONFIG_PARSE:
    return "cannot parse config.json";
  case ERROR_CONFIG_MISSING:
    return "OCI configuration is missing";
  case ERROR_UNSUPPORTED_OCI_VERSION:
    return "unsupported OCI version";
  case ERROR_ROOT_PATH_REQUIRED:
    return "root.path is required";
  case ERROR_PROCESS_REQUIRED:
    return "process is required";
  case ERROR_PROCESS_ARGS_REQUIRED:
    return "process.args must contain an executable";
  case ERROR_PROCESS_CWD_NOT_ABSOLUTE:
    return "process.cwd must be an absolute path";
  case ERROR_NON_LINUX_CONFIG:
    return "non-Linux OCI configuration is unsupported";
  }

  return "unknown error";
}
