#ifndef YAOCI_PARSE_GLOBAL_H
#define YAOCI_PARSE_GLOBAL_H

#include "commands.h"

/** Parse global options and return the command argument index. */
int parse_global_options(int argc, char *argv[], struct global_options *options,
                         int *command_index, const char **error);

#endif /* YAOCI_PARSE_GLOBAL_H */
