#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <stddef.h>
#include <stdlib.h>

#include "parse_options.h"

enum create_option {
  CREATE_OPTION_NO_PIVOT = 1,
  CREATE_OPTION_NO_NEW_KEYRING,
  CREATE_OPTION_PIDFD_SOCKET,
  CREATE_OPTION_PRESERVE_FDS,
};

/** Parse the number of additional inherited descriptors to preserve. */
static int parse_preserve_fds(const char *text, unsigned *count) {
  char *end;
  unsigned long value;

  if (text == NULL || text[0] == '\0' || text[0] == '-')
    return -1;
  errno = 0;
  value = strtoul(text, &end, 10);
  if (errno != 0 || *end != '\0' || value > (unsigned long)INT_MAX - 2U)
    return -1;
  *count = (unsigned)value;
  return 0;
}

int parse_create_options(int argc, char *argv[], struct create_options *options,
                         const char **error) {
  static const struct option long_options[] = {
      {"bundle", required_argument, NULL, 'b'},
      {"console-socket", required_argument, NULL, 'c'},
      {"pidfd-socket", required_argument, NULL, CREATE_OPTION_PIDFD_SOCKET},
      {"pid-file", required_argument, NULL, 'p'},
      {"no-pivot", no_argument, NULL, CREATE_OPTION_NO_PIVOT},
      {"no-new-keyring", no_argument, NULL, CREATE_OPTION_NO_NEW_KEYRING},
      {"preserve-fds", required_argument, NULL,
       CREATE_OPTION_PRESERVE_FDS},
      {NULL, 0, NULL, 0},
  };
  int option;

  options->bundle = ".";
  options->container_id = NULL;
  options->console_socket = NULL;
  options->pidfd_socket = NULL;
  options->pid_file = NULL;
  options->preserve_fds = 0;
  opterr = 0;
  optind = 1;
  while ((option = getopt_long(argc, argv, "b:c:p:", long_options, NULL)) !=
         -1) {
    if (option == 'b' || option == 'c' || option == 'p') {
      if (optarg[0] == '\0') {
        if (option == 'b')
          *error = "--bundle requires a path";
        else if (option == 'c')
          *error = "--console-socket requires a path";
        else
          *error = "--pid-file requires a path";
        return -1;
      }
      if (option == 'b')
        options->bundle = optarg;
      else if (option == 'c')
        options->console_socket = optarg;
      else
        options->pid_file = optarg;
    } else if (option == CREATE_OPTION_PIDFD_SOCKET) {
      if (optarg[0] == '\0') {
        *error = "--pidfd-socket requires a path";
        return -1;
      }
      options->pidfd_socket = optarg;
    } else if (option == CREATE_OPTION_PRESERVE_FDS) {
      if (parse_preserve_fds(optarg, &options->preserve_fds) != 0) {
        *error = "--preserve-fds requires a non-negative descriptor count";
        return -1;
      }
    } else if (option == CREATE_OPTION_NO_PIVOT) {
      *error = "--no-pivot is not supported yet";
      return -1;
    } else if (option == CREATE_OPTION_NO_NEW_KEYRING) {
      *error = "--no-new-keyring is not supported yet";
      return -1;
    } else {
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
  static const struct option long_options[] = {
      {"all", no_argument, NULL, 'a'}, {NULL, 0, NULL, 0}};
  int option;

  options->all = false;
  options->container_id = NULL;
  options->signal = NULL;
  opterr = 0;
  optind = 1;
  while ((option = getopt_long(argc, argv, "a", long_options, NULL)) != -1) {
    if (option != 'a') {
      *error = "unknown option";
      return -1;
    }
    options->all = true;
  }
  if (argc - optind != 2 || argv[optind][0] == '\0' ||
      argv[optind + 1][0] == '\0') {
    *error = "expected a container ID and signal";
    return -1;
  }
  options->container_id = argv[optind];
  options->signal = argv[optind + 1];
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
