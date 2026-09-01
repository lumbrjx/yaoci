#include <stdio.h>

#include "commands/commands.h"
#include "router.h"
#include "yaoci/runtime.h"

/** Print the command-line usage summary. */
static void print_usage(const char *program) {
  printf("Usage: %s <command> [options] <container-id>\n", program);
  puts("\nOCI runtime commands:");
  puts("  create [--bundle PATH] <container-id>  Create a container from a "
       "bundle.");
  puts("  start <container-id>                   Start a created container.");
  puts("  state <container-id>                   Write container state as "
       "JSON.");
  puts(
      "  kill <container-id> <signal>           Send a signal to a container.");
  puts("  delete [--force] <container-id>        Delete a stopped container.");
  puts("  version                                Print runtime version "
       "information.");
}

int route_command(const struct command_request *request) {
  switch (request->command) {
  case COMMAND_HELP:
    print_usage(request->program);
    return 0;
  case COMMAND_VERSION:
    puts(yaoci_version());
    return 0;
  case COMMAND_CREATE:
    return create_command(&request->global, &request->options.create);
  case COMMAND_START:
    return start_command(&request->global, &request->options.start);
  case COMMAND_STATE:
    return state_command(&request->global, &request->options.state);
  case COMMAND_KILL:
    return kill_command(&request->global, &request->options.kill);
  case COMMAND_DELETE:
    return delete_command(&request->global, &request->options.delete);
  case COMMAND_UNKNOWN:
    return 2;
  }

  return 2;
}
