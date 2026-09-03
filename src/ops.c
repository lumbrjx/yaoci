#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ops.h"

#define CHILD_WAIT_TIMEOUT_MS 5000U
#define CHILD_WAIT_POLL_MS 10U
#define CHILD_REAP_TIMEOUT_MS 100U

/** Keep inherited standard streams open when the child executes. */
static enum error_code prepare_standard_io(void) {
  int descriptor;
  int flags;
  int mode;

  for (descriptor = STDIN_FILENO; descriptor <= STDERR_FILENO; descriptor++) {
    flags = fcntl(descriptor, F_GETFD);
    if (flags == -1 && errno == EBADF) {
      mode = descriptor == STDIN_FILENO ? O_RDONLY : O_WRONLY;
      flags = open("/dev/null", mode);
      if (flags == -1)
        return ERROR_PROCESS_IO;
      if (flags != descriptor) {
        if (dup2(flags, descriptor) == -1) {
          close(flags);
          return ERROR_PROCESS_IO;
        }
        close(flags);
      }
      flags = 0;
    }
    if (flags == -1)
      return ERROR_PROCESS_IO;
    if ((flags & FD_CLOEXEC) != 0 &&
        fcntl(descriptor, F_SETFD, flags & ~FD_CLOEXEC) == -1)
      return ERROR_PROCESS_IO;
  }
  return ERROR_NONE;
}

/** Open a close-on-exec channel for child setup errors. */
static enum error_code open_error_channel(int descriptors[2]) {
  if (pipe2(descriptors, O_CLOEXEC) == -1)
    return ERROR_PROCESS_CREATE;
  return ERROR_NONE;
}

/** Report a setup error to the parent and exit without inherited cleanup. */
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

/** Replace inherited groups, then apply the primary GID and UID. */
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

/** Complete child setup, stop for START, and execute the configured program. */
static _Noreturn void run_child(struct process_settings settings, int rootfs,
                                int error_descriptor) {
  char *empty_environment[] = {NULL};
  enum error_code error = prepare_child(rootfs, settings);

  if (error)
    fail_child(error_descriptor, error);
  environ =
      settings.environment == NULL ? empty_environment : settings.environment;
  if (raise(SIGSTOP) != 0)
    fail_child(error_descriptor, ERROR_PROCESS_CREATE);
  execvp(settings.arguments[0], settings.arguments);
  _exit(127);
}

/** Read monotonic time in milliseconds for bounded delivery deadlines. */
static int64_t now_ms(void) {
  struct timespec now;

  if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    return -1;
  return now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/** Wait for a child until completion or a monotonic deadline. */
static int wait_child(pid_t process, int *status, int options,
                      unsigned timeout_ms) {
  const struct timespec pause = {0, CHILD_WAIT_POLL_MS * 1000000};
  int64_t deadline;
  int64_t now;
  int result;

  now = now_ms();
  if (now == -1)
    return -1;
  deadline = now + timeout_ms;
  do {
    result = waitpid(process, status, options | WNOHANG);
    if (result > 0 || (result == -1 && errno != EINTR))
      return result;
    if (result == 0 && timeout_ms == 0)
      return 0;
    if (nanosleep(&pause, NULL) == -1 && errno != EINTR)
      return -1;
    now = now_ms();
    if (now == -1)
      return -1;
  } while (now < deadline);
  errno = ETIMEDOUT;
  return -1;
}

/** Terminate a child and collect its exit status. */
static enum error_code terminate_child(pid_t process) {
  int status;

  if (kill(process, SIGKILL) == -1 && errno != ESRCH)
    return ERROR_PROCESS_CLEANUP;
  if (wait_child(process, &status, 0, CHILD_WAIT_TIMEOUT_MS) == -1) {
    if (errno == ECHILD)
      return ERROR_NONE;
    if (errno == ETIMEDOUT)
      return ERROR_PROCESS_TIMEOUT;
    return ERROR_PROCESS_CLEANUP;
  }
  return ERROR_NONE;
}

/** Reap a terminated child when this invocation still owns it. */
static enum error_code collect_child(pid_t process) {
  int status;

  if (wait_child(process, &status, 0, CHILD_REAP_TIMEOUT_MS) >= 0 ||
      errno == ECHILD)
    return ERROR_NONE;
  if (errno == ETIMEDOUT)
    return ERROR_PROCESS_TIMEOUT;
  return ERROR_PROCESS_CLEANUP;
}

/** Read the process start marker and zombie flag from procfs. */
static enum error_code read_process(pid_t process, uint64_t *started_at,
                                    bool *zombie) {
  char path[64];
  char buffer[4096];
  char *field;
  FILE *stream;
  int index;

  if (snprintf(path, sizeof(path), "/proc/%ld/stat", (long)process) < 0)
    return ERROR_PROCESS_INSPECT;
  stream = fopen(path, "r");
  if (stream == NULL)
    return errno == ENOENT ? ERROR_PROCESS_NOT_FOUND : ERROR_PROCESS_INSPECT;
  if (fgets(buffer, sizeof(buffer), stream) == NULL) {
    fclose(stream);
    return ERROR_PROCESS_INSPECT;
  }
  if (fclose(stream) != 0)
    return ERROR_PROCESS_INSPECT;
  field = strrchr(buffer, ')');
  if (field == NULL || field[1] != ' ')
    return ERROR_PROCESS_INSPECT;
  field += 2;
  *zombie = *field == 'Z';
  for (index = 3; index < 22; index++) {
    field = strchr(field, ' ');
    if (field == NULL)
      return ERROR_PROCESS_INSPECT;
    while (*field == ' ')
      field++;
  }
  errno = 0;
  *started_at = strtoull(field, &field, 10);
  return errno == 0 && *field == ' ' ? ERROR_NONE : ERROR_PROCESS_INSPECT;
}

/** Verify that a child reached the stopped handoff point. */
static enum error_code wait_stopped(pid_t child) {
  int status;

  if (wait_child(child, &status, WUNTRACED, CHILD_WAIT_TIMEOUT_MS) == -1)
    return errno == ETIMEDOUT ? ERROR_PROCESS_TIMEOUT : ERROR_PROCESS_CREATE;
  return WIFSTOPPED(status) ? ERROR_NONE : ERROR_PROCESS_CREATE;
}

/** Resolve supported signal syntax into a POSIX signal number. */
static enum error_code get_signal_number(const char *name, int *number) {
  static const struct {
    const char *name;
    int number;
  } signals[] = {{"HUP", SIGHUP},   {"INT", SIGINT},   {"QUIT", SIGQUIT},
                 {"KILL", SIGKILL}, {"TERM", SIGTERM}, {"USR1", SIGUSR1},
                 {"USR2", SIGUSR2}, {"STOP", SIGSTOP}, {"CONT", SIGCONT}};
  char *end;
  long parsed;
  size_t index;

  if (name == NULL || *name == '\0' || number == NULL)
    return ERROR_SIGNAL_INVALID;
  if (strncmp(name, "SIG", 3) == 0)
    name += 3;
  for (index = 0; index < sizeof(signals) / sizeof(signals[0]); index++) {
    if (strcmp(name, signals[index].name) == 0) {
      *number = signals[index].number;
      return ERROR_NONE;
    }
  }
  errno = 0;
  parsed = strtol(name, &end, 10);
  if (errno != 0 || *end != '\0' || parsed <= 0 || parsed > 64)
    return ERROR_SIGNAL_INVALID;
  *number = parsed;
  return ERROR_NONE;
}

enum error_code check_process(const struct process_identity *process,
                              enum process_status *status) {
  enum error_code error;
  uint64_t started_at;
  bool zombie;

  if (process == NULL || status == NULL || process->id <= 0)
    return ERROR_INVALID_ARGUMENT;
  error = read_process(process->id, &started_at, &zombie);
  if (error == ERROR_PROCESS_NOT_FOUND) {
    *status = PROCESS_GONE;
    return ERROR_NONE;
  }
  if (error)
    return error;
  if (zombie) {
    error = collect_child(process->id);
    if (error)
      return error;
    *status = PROCESS_GONE;
    return ERROR_NONE;
  }
  *status = started_at == process->started_at ? PROCESS_ALIVE : PROCESS_GONE;
  return ERROR_NONE;
}

enum error_code create_process(struct process_settings settings,
                               const char *rootfs,
                               struct process_identity *process) {
  int error_channel[2];
  int root_descriptor;
  enum error_code error;
  bool zombie;
  pid_t child;

  if (settings.arguments == NULL || settings.arguments[0] == NULL ||
      settings.directory == NULL || rootfs == NULL || process == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (settings.user.configured && settings.user.group_count != 0 &&
      settings.user.groups == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (settings.terminal)
    return ERROR_TERMINAL_UNSUPPORTED;
  error = prepare_standard_io();
  if (error)
    return error;
  root_descriptor =
      open(rootfs, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (root_descriptor == -1)
    return ERROR_ROOTFS_ENTER;
  error = open_error_channel(error_channel);
  if (error) {
    close(root_descriptor);
    return error;
  }
  child = fork();
  if (child == -1) {
    close(root_descriptor);
    close(error_channel[0]);
    close(error_channel[1]);
    return ERROR_PROCESS_CREATE;
  }
  if (child == 0) {
    close(error_channel[0]);
    run_child(settings, root_descriptor, error_channel[1]);
  }
  close(root_descriptor);
  close(error_channel[1]);
  error = wait_stopped(child);
  if (error) {
    terminate_child(child);
    return read_child_error(error_channel[0], error);
  }
  close(error_channel[0]);
  process->id = child;
  error = read_process(child, &process->started_at, &zombie);
  if (error) {
    terminate_child(child);
    return error;
  }
  if (zombie) {
    terminate_child(child);
    return ERROR_PROCESS_CREATE;
  }
  return ERROR_NONE;
}

enum error_code start_process(const struct process_identity *process) {
  enum process_status status;
  enum error_code error;

  error = check_process(process, &status);
  if (error)
    return error;
  if (status == PROCESS_GONE)
    return ERROR_PROCESS_NOT_FOUND;
  return kill(process->id, SIGCONT) == 0 ? ERROR_NONE : ERROR_PROCESS_START;
}

enum error_code signal_process(const struct process_identity *process,
                               const char *signal_name) {
  enum process_status status;
  enum error_code error;
  int number;

  error = get_signal_number(signal_name, &number);
  if (error)
    return error;
  error = check_process(process, &status);
  if (error)
    return error;
  if (status == PROCESS_GONE)
    return ERROR_PROCESS_NOT_FOUND;
  return kill(process->id, number) == 0 ? ERROR_NONE : ERROR_PROCESS_SIGNAL;
}

enum error_code terminate_process(const struct process_identity *process) {
  enum process_status status;
  enum error_code error;

  error = check_process(process, &status);
  if (error)
    return error;
  if (status == PROCESS_GONE)
    return collect_child(process->id);
  return terminate_child(process->id);
}
