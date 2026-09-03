#ifndef YAOCI_PARSE_OPTIONS_H
#define YAOCI_PARSE_OPTIONS_H

#include "commands.h"

/** Parse create command arguments. */
int parse_create_options(int argc, char *argv[], struct create_options *options,
                         const char **error);

/** Parse a command that accepts exactly one container ID. */
int parse_container_id(int argc, char *argv[], const char **container_id,
                       const char **error);

/** Parse kill command arguments. */
int parse_kill_options(int argc, char *argv[], struct kill_options *options,
                       const char **error);

/** Parse delete command arguments. */
int parse_delete_options(int argc, char *argv[], struct delete_options *options,
                         const char **error);

#endif /* YAOCI_PARSE_OPTIONS_H */
