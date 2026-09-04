#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#define CHILD_STACK_SIZE (1024U * 1024U)
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

#include "namespace_manager.h"
#include "ops.h"
#include "process_kernel.h"
#include "pty_manager.h"

/** Descriptors acquired before forking a container process. */
struct creation_files {
  int rootfs;
  int errors[2];
  int terminal_master;
  int terminal_slave;
  enum error_code error;
};

/** Child PID and the parent's endpoint for setup errors. */
struct child_handoff {
  pid_t child;
  int error_channel;
  int terminal_master;
  enum error_code error;
};

/** Inputs copied into a clone child before it enters its new namespace. */
struct clone_child {
  struct process_request request;
  struct creation_files files;
};

/** Keep inherited standard streams open when the child executes. */
static enum error_code prepare_standard_io(void) {
  int descriptor;

  for (descriptor = STDIN_FILENO; descriptor <= STDERR_FILENO; descriptor++) {
    int flags = fcntl(descriptor, F_GETFD);
    int mode;
    int opened;

    if (flags == -1 && errno != EBADF)
      return ERROR_PROCESS_IO;
    if (flags == -1) {
      mode = descriptor == STDIN_FILENO ? O_RDONLY : O_WRONLY;
      opened = open("/dev/null", mode);
      if (opened == -1)
        return ERROR_PROCESS_IO;
      if (opened != descriptor && dup2(opened, descriptor) == -1) {
        close(opened);
        return ERROR_PROCESS_IO;
      }
      if (opened != descriptor)
        close(opened);
      flags = 0;
    }
    if ((flags & FD_CLOEXEC) != 0 &&
        fcntl(descriptor, F_SETFD, flags & ~FD_CLOEXEC) == -1)
      return ERROR_PROCESS_IO;
  }
  return ERROR_NONE;
}

/** Report a child setup error and exit without inherited cleanup. */
static _Noreturn void fail_child(int descriptor, enum error_code error) {
  const char *data = (const char *)&error;
  size_t written = 0;

  while (written < sizeof(error)) {
    ssize_t result = write(descriptor, data + written, sizeof(error) - written);
    if (result == -1 && errno == EINTR)
      continue;
    if (result <= 0)
      break;
    written += (size_t)result;
  }
  _exit(EXIT_FAILURE);
}

/** Read a child setup error or retain the parent's fallback error. */
static enum error_code read_child_error(int descriptor,
                                        enum error_code fallback) {
  enum error_code error;
  ssize_t result;

  do {
    result = read(descriptor, &error, sizeof(error));
  } while (result == -1 && errno == EINTR);
  close(descriptor);
  return result == (ssize_t)sizeof(error) ? error : fallback;
}

/** Enter rootfs and release the last descriptor to the host filesystem. */
static enum error_code enter_rootfs(int descriptor) {
  if (fchdir(descriptor) == -1 || chroot(".") == -1 || chdir("/") == -1) {
    close(descriptor);
    return ERROR_ROOTFS_ENTER;
  }
  return close(descriptor) == 0 ? ERROR_NONE : ERROR_ROOTFS_ENTER;
}

/** Apply configured supplementary groups, GID, and UID. */
static enum error_code apply_user(struct user_settings user) {
  if (!user.configured)
    return ERROR_NONE;
  if (setgroups(user.group_count, user.groups) == -1)
    return ERROR_PROCESS_GROUPS;
  if (setgid(user.gid) == -1)
    return ERROR_PROCESS_GID;
  return setuid(user.uid) == 0 ? ERROR_NONE : ERROR_PROCESS_UID;
}

/** Apply settings that must take effect inside the container rootfs. */
static enum error_code prepare_child(int rootfs,
                                     struct process_settings settings) {
  enum error_code error = enter_rootfs(rootfs);

  if (error)
    return error;
  if (chdir(settings.directory) == -1)
    return ERROR_PROCESS_CWD;
  return apply_user(settings.user);
}

/** Attach the PTY slave to the child standard streams. */
static enum error_code attach_terminal(int slave) {
  int descriptor;

  if (setsid() == -1 || ioctl(slave, TIOCSCTTY, 0) == -1)
    return ERROR_PROCESS_IO;
  for (descriptor = STDIN_FILENO; descriptor <= STDERR_FILENO; descriptor++) {
    if (dup2(slave, descriptor) == -1)
      return ERROR_PROCESS_IO;
  }
  if (slave > STDERR_FILENO && close(slave) == -1)
    return ERROR_PROCESS_IO;
  return ERROR_NONE;
}

/** Complete child setup, stop for start, and execute the program. */
static _Noreturn void run_child(struct process_settings settings, int rootfs,
                                int error_descriptor, int terminal_master,
                                int terminal_slave) {
  char *empty_environment[] = {NULL};
  enum error_code error;

  if (terminal_master >= 0)
    close(terminal_master);
  error = enter_namespaces(settings.namespaces);
  if (error)
    fail_child(error_descriptor, error);
  if (settings.terminal)
    error = attach_terminal(terminal_slave);
  else
    error = prepare_child(rootfs, settings);
  if (!error)
    error = settings.terminal ? prepare_child(rootfs, settings) : ERROR_NONE;

  if (error)
    fail_child(error_descriptor, error);
  environ =
      settings.environment == NULL ? empty_environment : settings.environment;
  if (raise(SIGSTOP) != 0)
    fail_child(error_descriptor, ERROR_PROCESS_CREATE);
  execvp(settings.arguments[0], settings.arguments);
  _exit(127);
}

/** Start the child setup callback used by clone(). */
static int run_cloned_child(void *argument) {
  struct clone_child *child = argument;

  close(child->files.errors[0]);
  run_child(child->request.settings, child->files.rootfs,
            child->files.errors[1], child->files.terminal_master,
            child->files.terminal_slave);
}

/** Validate one process creation request before acquiring resources. */
static enum error_code validate_request(struct process_request request) {
  struct process_settings settings = request.settings;

  if (settings.arguments == NULL || settings.arguments[0] == NULL ||
      settings.directory == NULL || request.rootfs == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (settings.user.configured && settings.user.group_count != 0 &&
      settings.user.groups == NULL)
    return ERROR_INVALID_ARGUMENT;
  return ERROR_NONE;
}

/** Open the configured rootfs directory for the child. */
static int open_rootfs(const char *path) {
  return open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}

/** Open the close-on-exec channel used to report child setup errors. */
static enum error_code open_error_pipe(int descriptors[2]) {
  return pipe2(descriptors, O_CLOEXEC) == -1 ? ERROR_PROCESS_CREATE
                                             : ERROR_NONE;
}

/** Add a PTY pair to the resources needed by a terminal child. */
static enum error_code open_terminal(struct creation_files *files) {
  struct pty_pair pair = pty_open();

  if (pair.error)
    return pair.error;
  files->terminal_master = pair.master;
  files->terminal_slave = pair.slave;
  return ERROR_NONE;
}

/** Close every resource acquired before forking. */
static void close_creation_files(struct creation_files files) {
  close(files.rootfs);
  close(files.errors[0]);
  close(files.errors[1]);
  pty_close(files.terminal_master);
  pty_close(files.terminal_slave);
}

/** Acquire standard I/O, rootfs, error reporting, and optional terminal. */
static struct creation_files open_creation_files(const char *rootfs,
                                                 bool terminal) {
  struct creation_files files = {-1, {-1, -1}, -1, -1, ERROR_NONE};

  files.error = prepare_standard_io();
  if (files.error)
    return files;
  files.rootfs = open_rootfs(rootfs);
  if (files.rootfs == -1) {
    files.error = ERROR_ROOTFS_ENTER;
    return files;
  }
  files.error = open_error_pipe(files.errors);
  if (files.error) {
    close_creation_files(files);
    return files;
  }
  if (terminal)
    files.error = open_terminal(&files);
  if (files.error)
    close_creation_files(files);
  return files;
}

/** Fork the child and return the parent's error endpoint. */
static struct child_handoff launch_process(struct process_request request,
                                           struct creation_files files,
                                           char *stack, size_t stack_size) {
  struct child_handoff handoff = {-1, -1, -1, ERROR_NONE};
  struct clone_child child = {request, files};

  if (request.settings.namespaces & PROCESS_NAMESPACE_PID) {
    handoff.child = clone(
        run_cloned_child, stack + stack_size,
        namespace_clone_flags(request.settings.namespaces) | SIGCHLD, &child);
  } else {
    handoff.child = fork();
  }
  if (handoff.child == -1) {
    close_creation_files(files);
    handoff.error = ERROR_PROCESS_CREATE;
    return handoff;
  }
  if (handoff.child == 0 &&
      !(request.settings.namespaces & PROCESS_NAMESPACE_PID)) {
    close(files.errors[0]);
    run_child(request.settings, files.rootfs, files.errors[1],
              files.terminal_master, files.terminal_slave);
  }
  close(files.rootfs);
  close(files.errors[1]);
  pty_close(files.terminal_slave);
  handoff.error_channel = files.errors[0];
  handoff.terminal_master = files.terminal_master;
  return handoff;
}

/** Confirm the stopped child and return its stable identity. */
static struct process_result confirm_process(struct child_handoff handoff) {
  struct process_result result = {.terminal_master = handoff.terminal_master};
  struct process_observation observed;

  result.error = wait_process_stopped(handoff.child);
  if (result.error) {
    terminate_child_process(handoff.child);
    pty_close(handoff.terminal_master);
    result.error = read_child_error(handoff.error_channel, result.error);
    return result;
  }
  close(handoff.error_channel);
  observed = observe_process(handoff.child);
  result.process = observed.identity;
  result.error = observed.error;
  if (result.error || observed.zombie) {
    terminate_child_process(handoff.child);
    pty_close(handoff.terminal_master);
    if (!result.error)
      result.error = ERROR_PROCESS_CREATE;
  }
  return result;
}

struct process_result create_process(struct process_request request) {
  struct process_result result = {0};
  struct creation_files files;
  struct child_handoff handoff;
  char child_stack[CHILD_STACK_SIZE];

  result.error = validate_request(request);
  if (result.error)
    return result;
  files = open_creation_files(request.rootfs, request.settings.terminal);
  if (files.error) {
    result.error = files.error;
    return result;
  }
  handoff = launch_process(request, files, child_stack, sizeof(child_stack));
  if (handoff.error) {
    result.error = handoff.error;
    return result;
  }
  return confirm_process(handoff);
}
