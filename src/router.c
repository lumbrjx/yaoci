#include "cmd.h"
#include "output.h"
#include "router.h"

/**
 * Run the cmd_* function for the parsed command and return its exit code.
 *
 * Flow: CREATE 2/9. Next: cmd_create (src/cmd_create.c).
 */
int route_command(const struct command_request *request) {
  switch (request->command) {
  case COMMAND_HELP:
    return print_usage(request->program) ? 125 : 0;
  case COMMAND_VERSION:
    return print_version() ? 125 : 0;
  case COMMAND_CREATE:
    return cmd_create(&request->global, &request->options.create);
  case COMMAND_START:
    return cmd_start(&request->global, &request->options.start);
  case COMMAND_STATE:
    return cmd_state(&request->global, &request->options.state);
  case COMMAND_KILL:
    return cmd_kill(&request->global, &request->options.kill);
  case COMMAND_DELETE:
    return cmd_delete(&request->global, &request->options.delete);
  case COMMAND_UNKNOWN:
    return 2;
  }

  return 2;
}
