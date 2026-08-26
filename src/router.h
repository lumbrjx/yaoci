#include "commands/commands.h"

/** Dispatch an already-parsed command request to its operation. */
int route_command(const struct command_request *request);
