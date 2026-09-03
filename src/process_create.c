#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>

#include "ops.h"
#include "process_kernel.h"

/** Descriptors acquired before forking a container process. */
struct creation_files {
  int rootfs;
  int errors[2];
  enum error_code error;
};

/** Child PID and the parent's endpoint for setup errors. */
struct child_handoff {
  pid_t child;
  int error_channel;
  enum error_code error;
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

/** Complete child setup, stop for start, and execute the program. */
static _Noreturn void run_child(struct process_settings settings, int rootfs,
                                int error_descriptor) {
  char *empty_environment[] = {NULL};
  enum error_code error = prepare_child(rootfs, settings);

  if (error)
    fail_child(error_descriptor, error);
  environ = settings.environment == NULL ? empty_environment
                                         : settings.environment;
  if (raise(SIGSTOP) != 0)
    fail_child(error_descriptor, ERROR_PROCESS_CREATE);
  execvp(settings.arguments[0], settings.arguments);
  _exit(127);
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
  return settings.terminal ? ERROR_TERMINAL_UNSUPPORTED : ERROR_NONE;
}

/** Acquire the rootfs and child-error channel. */
static struct creation_files open_creation_files(const char *rootfs) {
  struct creation_files files = {-1, {-1, -1}, ERROR_NONE};

  files.error = prepare_standard_io();
  if (files.error)
    return files;
  files.rootfs = open(rootfs, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (files.rootfs == -1) {
    files.error = ERROR_ROOTFS_ENTER;
    return files;
  }
  if (pipe2(files.errors, O_CLOEXEC) == -1) {
    close(files.rootfs);
    files.error = ERROR_PROCESS_CREATE;
  }
  return files;
}

/** Fork the child and return the parent's error endpoint. */
static struct child_handoff launch_process(struct process_request request,
                                           struct creation_files files) {
  struct child_handoff handoff = {-1, -1, ERROR_NONE};

  handoff.child = fork();
  if (handoff.child == -1) {
    close(files.rootfs);
    close(files.errors[0]);
    close(files.errors[1]);
    handoff.error = ERROR_PROCESS_CREATE;
    return handoff;
  }
  if (handoff.child == 0) {
    close(files.errors[0]);
    run_child(request.settings, files.rootfs, files.errors[1]);
  }
  close(files.rootfs);
  close(files.errors[1]);
  handoff.error_channel = files.errors[0];
  return handoff;
}

/** Confirm the stopped child and return its stable identity. */
static struct process_result confirm_process(struct child_handoff handoff) {
  struct process_result result = {0};
  struct process_observation observed;

  result.error = wait_process_stopped(handoff.child);
  if (result.error) {
    terminate_child_process(handoff.child);
    result.error = read_child_error(handoff.error_channel, result.error);
    return result;
  }
  close(handoff.error_channel);
  observed = observe_process(handoff.child);
  result.process = observed.identity;
  result.error = observed.error;
  if (result.error || observed.zombie) {
    terminate_child_process(handoff.child);
    if (!result.error)
      result.error = ERROR_PROCESS_CREATE;
  }
  return result;
}

struct process_result create_process(struct process_request request) {
  struct process_result result = {0};
  struct creation_files files;
  struct child_handoff handoff;

  result.error = validate_request(request);
  if (result.error)
    return result;
  files = open_creation_files(request.rootfs);
  if (files.error) {
    result.error = files.error;
    return result;
  }
  handoff = launch_process(request, files);
  if (handoff.error) {
    result.error = handoff.error;
    return result;
  }
  return confirm_process(handoff);
}
