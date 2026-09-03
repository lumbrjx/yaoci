#include <string.h>

#include "parse.h"
#include "parse_global.h"
#include "parse_options.h"

#define DEFAULT_STATE_ROOT "/run/yaoci"

/** Resolve a command name into the internal command identifier. */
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

/** Parse arguments belonging to the selected command. */
static int parse_command_options(int argc, char *argv[], int command_index,
                                 struct command_request *request,
                                 const char **error) {
  int count = argc - command_index;
  char **arguments = argv + command_index;

  switch (request->command) {
  case COMMAND_CREATE:
    return parse_create_options(count, arguments, &request->options.create,
                                error);
  case COMMAND_START:
    return parse_container_id(count, arguments,
                              &request->options.start.container_id, error);
  case COMMAND_STATE:
    return parse_container_id(count, arguments,
                              &request->options.state.container_id, error);
  case COMMAND_KILL:
    return parse_kill_options(count, arguments, &request->options.kill, error);
  case COMMAND_DELETE:
    return parse_delete_options(count, arguments, &request->options.delete,
                                error);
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

int parse_command_line(int argc, char *argv[], struct command_request *request,
                       const char **error) {
  int command_index;

  if (argc < 1 || argv == NULL || request == NULL || error == NULL)
    return -1;
  memset(request, 0, sizeof(*request));
  request->program = argv[0];
  request->global.root = DEFAULT_STATE_ROOT;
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
                           error) != 0)
    return -1;
  if (command_index == argc) {
    *error = "expected a command";
    return -1;
  }
  request->command = command_from_name(argv[command_index]);
  return parse_command_options(argc, argv, command_index, request, error);
}
