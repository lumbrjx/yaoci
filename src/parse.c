#include <getopt.h>
#include <stddef.h>
#include <string.h>

#include "parse.h"

#define DEFAULT_STATE_ROOT "/run/yaoci"

static int parse_create_options(int argc, char *argv[],
                                struct create_options *options,
                                const char **error) {
  static const struct option long_options[] = {
      {"bundle", required_argument, NULL, 'b'},
      {"console-socket", required_argument, NULL, 1},
      {"pidfd-socket", required_argument, NULL, 1},
      {"pid-file", required_argument, NULL, 1},
      {"no-pivot", no_argument, NULL, 1},
      {"no-new-keyring", no_argument, NULL, 1},
      {"preserve-fds", required_argument, NULL, 1},
      {NULL, 0, NULL, 0},
  };
  int option;

  options->bundle = ".";
  options->container_id = NULL;
  opterr = 0;
  optind = 1;

  while ((option = getopt_long(argc, argv, "b:", long_options, NULL)) != -1) {
    switch (option) {
    case 'b':
      if (optarg[0] == '\0') {
        *error = "--bundle requires a path";
        return -1;
      }
      options->bundle = optarg;
      break;
    case 1:
      break;
    default:
      *error = "unknown option";
      return -1;
    }
  }

  if (argc - optind != 1 || argv[optind][0] == '\0') {
    *error = "expected one container ID";
    return -1;
  }

  options->container_id = argv[optind];
  return 0;
}

static int parse_container_id(int argc, char *argv[], const char **container_id,
                              const char **error) {
  if (argc != 2 || argv[1][0] == '\0') {
    *error = "expected one container ID";
    return -1;
  }

  *container_id = argv[1];
  return 0;
}

static int parse_kill_options(int argc, char *argv[],
                              struct kill_options *options,
                              const char **error) {
  if (argc != 3 || argv[1][0] == '\0' || argv[2][0] == '\0') {
    *error = "expected a container ID and signal";
    return -1;
  }

  options->container_id = argv[1];
  options->signal = argv[2];
  return 0;
}

static int parse_delete_options(int argc, char *argv[],
                                struct delete_options *options,
                                const char **error) {
  static const struct option long_options[] = {
      {"force", no_argument, NULL, 'f'},
      {NULL, 0, NULL, 0},
  };
  int option;

  options->force = false;
  options->container_id = NULL;
  opterr = 0;
  optind = 1;

  while ((option = getopt_long(argc, argv, "f", long_options, NULL)) != -1) {
    if (option != 'f') {
      *error = "unknown option";
      return -1;
    }
    options->force = true;
  }

  if (argc - optind != 1 || argv[optind][0] == '\0') {
    *error = "expected one container ID";
    return -1;
  }

  options->container_id = argv[optind];
  return 0;
}

static enum command command_from_name(const char *name) {
  if (strcmp(name, "create") == 0)
    return COMMAND_CREATE;
  if (strcmp(name, "start") == 0)
    return COMMAND_START;
  if (strcmp(name, "state") == 0)
    return COMMAND_STATE;
  if (strcmp(name, "kill") == 0)
    return COMMAND_KILL;
  if (strcmp(name, "delete") == 0)
    return COMMAND_DELETE;
  if (strcmp(name, "version") == 0)
    return COMMAND_VERSION;
  return COMMAND_UNKNOWN;
}

static int parse_global_value(int argc, char *argv[], int *index,
                              const char *option, const char **destination,
                              const char **error) {
  const char *argument = argv[*index];
  size_t option_length = strlen(option);

  if (strcmp(argument, option) == 0) {
    if (*index + 1 >= argc || argv[*index + 1][0] == '\0') {
      *error = "global option requires a value";
      return -1;
    }
    *destination = argv[*index + 1];
    *index += 2;
    return 1;
  }
  if (strncmp(argument, option, option_length) == 0 &&
      argument[option_length] == '=' && argument[option_length + 1] != '\0') {
    *destination = argument + option_length + 1;
    *index += 1;
    return 1;
  }
  return 0;
}

static int parse_one_global_option(int argc, char *argv[], int *index,
                                   struct global_options *options,
                                   const char **error) {
  const char *argument = argv[*index];
  int parsed;

  if (strcmp(argument, "--debug") == 0) {
    options->debug = true;
    *index += 1;
    return 0;
  }
  if (strcmp(argument, "--systemd-cgroup") == 0) {
    options->systemd_cgroup = true;
    *index += 1;
    return 0;
  }

  parsed =
      parse_global_value(argc, argv, index, "--log", &options->log_path, error);
  if (parsed != 0)
    return parsed < 0 ? -1 : 0;
  parsed = parse_global_value(argc, argv, index, "--log-format",
                              &options->log_format, error);
  if (parsed != 0)
    return parsed < 0 ? -1 : 0;
  parsed =
      parse_global_value(argc, argv, index, "--root", &options->root, error);
  if (parsed != 0)
    return parsed < 0 ? -1 : 0;
  parsed = parse_global_value(argc, argv, index, "--rootless",
                              &options->rootless, error);
  if (parsed != 0)
    return parsed < 0 ? -1 : 0;
  parsed = parse_global_value(argc, argv, index, "--yaoci-debug-log",
                              &options->debug_log_path, error);
  if (parsed != 0)
    return parsed < 0 ? -1 : 0;

  *error = "unknown global option";
  return -1;
}

static int parse_global_options(int argc, char *argv[],
                                struct global_options *options,
                                int *command_index, const char **error) {
  int index = 1;

  while (index < argc && argv[index][0] == '-') {
    if (parse_one_global_option(argc, argv, &index, options, error) != 0) {
      return -1;
    }
  }

  *command_index = index;
  return 0;
}

int parse_command_line(int argc, char *argv[], struct command_request *request,
                       const char **error) {
  int command_index;
  if (argc < 1 || argv == NULL || request == NULL || error == NULL) {
    return -1;
  }

  memset(request, 0, sizeof(*request));
  request->program = argv[0];
  request->global.root = DEFAULT_STATE_ROOT;
  request->command = COMMAND_UNKNOWN;
  *error = NULL;

  if (argc == 1 || strcmp(argv[1], "--help") == 0 ||
      strcmp(argv[1], "-h") == 0) {
    request->command = COMMAND_HELP;
    return 0;
  }
  if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
    request->command = COMMAND_VERSION;
    if (argc == 2)
      return 0;
    *error = "version accepts no arguments";
    return -1;
  }

  if (parse_global_options(argc, argv, &request->global, &command_index,
                           error) != 0) {
    return -1;
  }
  if (command_index == argc) {
    *error = "expected a command";
    return -1;
  }

  request->command = command_from_name(argv[command_index]);
  switch (request->command) {
  case COMMAND_CREATE:
    return parse_create_options(argc - command_index, argv + command_index,
                                &request->options.create, error);
  case COMMAND_START:
    return parse_container_id(argc - command_index, argv + command_index,
                              &request->options.start.container_id, error);
  case COMMAND_STATE:
    return parse_container_id(argc - command_index, argv + command_index,
                              &request->options.state.container_id, error);
  case COMMAND_KILL:
    return parse_kill_options(argc - command_index, argv + command_index,
                              &request->options.kill, error);
  case COMMAND_DELETE:
    return parse_delete_options(argc - command_index, argv + command_index,
                                &request->options.delete, error);
  case COMMAND_VERSION:
  case COMMAND_HELP:
    return 0;
  case COMMAND_UNKNOWN:
    *error = "unknown command";
    return -1;
  }

  *error = "unknown command";
  return -1;
}
