#ifndef YAOCI_COMMAND_PARSE_H
#define YAOCI_COMMAND_PARSE_H

#include "commands/commands.h"

/*
 * Parse the complete yaoci command line into request. On failure, error
 * points to a static diagnostic and the function returns -1.
 */
int parse_command_line(int argc, char *argv[], struct command_request *request,
                       const char **error);

#endif /* YAOCI_COMMAND_PARSE_H */
