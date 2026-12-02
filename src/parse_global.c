#include <string.h>

#include "parse_global.h"

/** Parse one global option value in separate or equals form. */
static int parse_value(int argc, char *argv[], int *index, const char *option,
                       const char **destination, const char **error) {
  const char *argument = argv[*index];
  size_t length = strlen(option);

  if (strcmp(argument, option) == 0) {
    if (*index + 1 >= argc || argv[*index + 1][0] == '\0') {
      *error = "global option requires a value";
      return -1;
    }
    *destination = argv[*index + 1];
    *index += 2;
    return 1;
  }
  if (strncmp(argument, option, length) == 0 && argument[length] == '=' &&
      argument[length + 1] != '\0') {
    *destination = argument + length + 1;
    *index += 1;
    return 1;
  }
  return 0;
}

/** Parse one global flag or value option. */
static int parse_global_option(int argc, char *argv[], int *index,
                               struct global_options *options,
                               const char **error) {
  const char *argument = argv[*index];
  int parsed;

  if (strcmp(argument, "--debug") == 0) {
    *error = "--debug is not supported yet";
    return -1;
  }
  if (strcmp(argument, "--systemd-cgroup") == 0) {
    options->systemd_cgroup = true;
    *index += 1;
    return 0;
  }
  parsed = parse_value(argc, argv, index, "--log", &options->log_path, error);
  if (!parsed)
    parsed = parse_value(argc, argv, index, "--log-format",
                         &options->log_format, error);
  if (!parsed)
    parsed = parse_value(argc, argv, index, "--root", &options->root, error);
  if (!parsed)
    parsed = parse_value(argc, argv, index, "--yaoci-debug-log",
                         &options->debug_log_path, error);
  if (!parsed) {
    parsed = parse_value(argc, argv, index, "--rootless", &options->rootless,
                         error);
    if (parsed > 0 && strcmp(options->rootless, "true") != 0 &&
        strcmp(options->rootless, "false") != 0 &&
        strcmp(options->rootless, "auto") != 0) {
      *error = "--rootless must be true, false or auto";
      return -1;
    }
  }
  if (parsed)
    return parsed < 0 ? -1 : 0;
  *error = "unknown global option";
  return -1;
}

int parse_global_options(int argc, char *argv[], struct global_options *options,
                         int *command_index, const char **error) {
  int index = 1;

  while (index < argc && argv[index][0] == '-') {
    if (parse_global_option(argc, argv, &index, options, error) != 0)
      return -1;
  }
  *command_index = index;
  return 0;
}
