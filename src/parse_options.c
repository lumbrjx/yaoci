#include <getopt.h>
#include <stddef.h>

#include "parse_options.h"

int parse_create_options(int argc, char *argv[], struct create_options *options,
                         const char **error) {
  static const struct option long_options[] = {
      {"bundle", required_argument, NULL, 'b'},
      {"console-socket", required_argument, NULL, 'c'},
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
  while ((option = getopt_long(argc, argv, "b:c:", long_options, NULL)) != -1) {
    if (option == 'b' || option == 'c') {
      if (optarg[0] == '\0') {
        *error = option == 'b' ? "--bundle requires a path"
                               : "--console-socket requires a path";
        return -1;
      }
      if (option == 'b')
        options->bundle = optarg;
      else
        options->console_socket = optarg;
    } else if (option != 1) {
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

int parse_container_id(int argc, char *argv[], const char **container_id,
                       const char **error) {
  if (argc != 2 || argv[1][0] == '\0') {
    *error = "expected one container ID";
    return -1;
  }
  *container_id = argv[1];
  return 0;
}

int parse_kill_options(int argc, char *argv[], struct kill_options *options,
                       const char **error) {
  if (argc != 3 || argv[1][0] == '\0' || argv[2][0] == '\0') {
    *error = "expected a container ID and signal";
    return -1;
  }
  options->container_id = argv[1];
  options->signal = argv[2];
  return 0;
}

int parse_delete_options(int argc, char *argv[], struct delete_options *options,
                         const char **error) {
  static const struct option long_options[] = {
      {"force", no_argument, NULL, 'f'}, {NULL, 0, NULL, 0}};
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
