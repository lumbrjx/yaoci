#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/close_range.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <termios.h>
#include <unistd.h>

#include "yaoci/dp.h"

extern char **environ;

/** Connect one standard descriptor to /dev/null when it is closed. */
static enum error_code open_standard_descriptor(int descriptor) {
  int mode = descriptor == STDIN_FILENO ? O_RDONLY : O_WRONLY;
  int opened = open("/dev/null", mode);

  if (opened == -1)
    return ERROR_PROCESS_IO;
  if (opened != descriptor && dup2(opened, descriptor) == -1) {
    close(opened);
    return ERROR_PROCESS_IO;
  }
  if (opened != descriptor && close(opened) == -1)
    return ERROR_PROCESS_IO;
  return ERROR_NONE;
}

/** Ensure one standard descriptor exists and survives program execution. */
static enum error_code prepare_standard_descriptor(int descriptor) {
  int flags = fcntl(descriptor, F_GETFD);
  enum error_code error;

  if (flags == -1 && errno != EBADF)
    return ERROR_PROCESS_IO;
  if (flags == -1) {
    error = open_standard_descriptor(descriptor);
    if (error)
      return error;
    flags = 0;
  }
  if ((flags & FD_CLOEXEC) != 0 &&
      fcntl(descriptor, F_SETFD, flags & ~FD_CLOEXEC) == -1)
    return ERROR_PROCESS_IO;
  return ERROR_NONE;
}

enum error_code dp_prepare_standard_io(void) {
  int descriptor;

  for (descriptor = STDIN_FILENO; descriptor <= STDERR_FILENO; descriptor++) {
    enum error_code error = prepare_standard_descriptor(descriptor);

    if (error)
      return error;
  }
  return ERROR_NONE;
}

/**
 * Check --preserve-fds N: descriptors 3 .. 3+N-1 must be open now.
 * Rejects when one of them is closed, because the container would be
 * promised a descriptor it never gets.
 */
enum error_code dp_validate_inherited_fds(unsigned count) {
  unsigned index;

  for (index = 0; index < count; index++) {
    if (fcntl(STDERR_FILENO + 1 + (int)index, F_GETFD) == -1)
      return ERROR_PROCESS_FDS;
  }
  return ERROR_NONE;
}

/** Close unrequested descriptors on exec and retain the requested range. */
static enum error_code prepare_execution_fds(unsigned preserve_fds) {
  unsigned index;

  if (close_range(STDERR_FILENO + 1, ~0U, CLOSE_RANGE_CLOEXEC) == -1)
    return dp_record_failure(ERROR_PROCESS_FDS, "close_range", NULL);
  for (index = 0; index < preserve_fds; index++) {
    int descriptor = STDERR_FILENO + 1 + (int)index;
    int flags = fcntl(descriptor, F_GETFD);

    if (flags == -1 || fcntl(descriptor, F_SETFD, flags & ~FD_CLOEXEC) == -1)
      return dp_record_failure(ERROR_PROCESS_FDS, "fcntl", NULL);
  }
  return ERROR_NONE;
}

/**
 * Replace the root with pivot_root(".", "."), then lazily unmount the old root
 * that is stacked beneath it so nothing of the host tree stays reachable.
 */
static enum error_code pivot_into_root(int root) {
  int old_root = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  enum error_code error = ERROR_NONE;

  if (old_root == -1)
    return ERROR_ROOTFS_ENTER;
  if (fchdir(root) == -1 || syscall(SYS_pivot_root, ".", ".") == -1 ||
      fchdir(old_root) == -1 ||
      mount(NULL, ".", NULL, MS_SLAVE | MS_REC, NULL) == -1 ||
      umount2(".", MNT_DETACH) == -1 || chdir("/") == -1)
    error = ERROR_ROOTFS_ENTER;
  if (close(old_root) == -1 && !error)
    error = ERROR_ROOTFS_ENTER;
  return error;
}

/** Move the root mount over / and chroot into it (the --no-pivot method). */
static enum error_code move_into_root(int root) {
  if (fchdir(root) == -1 || mount(".", "/", NULL, MS_MOVE, NULL) == -1 ||
      chroot(".") == -1 || chdir("/") == -1)
    return ERROR_ROOTFS_ENTER;
  return ERROR_NONE;
}

struct dp_mount_result dp_enter_root(int root, const char *directory,
                                     enum dp_root_entry entry) {
  enum error_code error = ERROR_NONE;
  const char *operation = "chroot";
  const char *subject = NULL;
  int saved = 0;

  if (root < 0 || directory == NULL)
    return (struct dp_mount_result){.error = ERROR_INVALID_ARGUMENT};
  errno = 0;
  if (entry == DP_ROOT_PIVOT) {
    operation = "pivot_root";
    error = pivot_into_root(root);
  } else if (entry == DP_ROOT_MOVE) {
    operation = "move_root";
    error = move_into_root(root);
  } else if (fchdir(root) == -1 || chroot(".") == -1 || chdir("/") == -1) {
    error = ERROR_ROOTFS_ENTER;
  }
  /* Keep the failing step's errno before the cleanup close can replace it. */
  saved = errno;
  if (close(root) == -1 && !error) {
    error = ERROR_ROOTFS_ENTER;
    operation = "close";
    saved = errno;
  }
  if (!error && chdir(directory) == -1) {
    error = ERROR_PROCESS_CWD;
    operation = "chdir";
    subject = directory;
    saved = errno;
  }
  if (!error)
    return (struct dp_mount_result){0};
  return (struct dp_mount_result){error, saved, operation, subject};
}

enum error_code dp_set_user(uid_t uid, gid_t gid, const gid_t *groups,
                            size_t group_count) {
  if (group_count != 0 && groups == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (setgroups(group_count, groups) == -1)
    return dp_record_failure(ERROR_PROCESS_GROUPS, "setgroups", NULL);
  if (setgid(gid) == -1)
    return dp_record_failure(ERROR_PROCESS_GID, "setgid", NULL);
  if (setuid(uid) == -1)
    return dp_record_failure(ERROR_PROCESS_UID, "setuid", NULL);
  return ERROR_NONE;
}

/**
 * Check process.oomScoreAdj. Rejects values outside -1000..1000, the range
 * /proc/<pid>/oom_score_adj accepts. -1000 means never OOM-kill, 1000 means
 * kill first.
 */
enum error_code dp_validate_oom_score_adj(int adjustment) {
  return adjustment >= -1000 && adjustment <= 1000
             ? ERROR_NONE
             : ERROR_PROCESS_OOM_SCORE_CONFIG;
}

enum error_code dp_set_oom_score_adj(int adjustment) {
  static const char file[] = "/proc/self/oom_score_adj";
  char value[16];
  int descriptor;
  int length;
  struct dp_fd_io written;
  enum error_code error = dp_validate_oom_score_adj(adjustment);

  if (error)
    return error;
  length = snprintf(value, sizeof(value), "%d", adjustment);
  if (length < 0 || (size_t)length >= sizeof(value))
    return ERROR_PROCESS_OOM_SCORE_CONFIG;
  descriptor = open(file, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor == -1)
    return dp_record_failure(ERROR_PROCESS_OOM_SCORE, "open", file);
  /* A short write sets no errno, so drop any old value before writing. */
  errno = 0;
  written = dp_write(descriptor, value, (size_t)length);
  if (written.error || written.size != (size_t)length)
    error = dp_record_failure(ERROR_PROCESS_OOM_SCORE, "write", file);
  if (close(descriptor) == -1 && !error)
    error = dp_record_failure(ERROR_PROCESS_OOM_SCORE, "close", file);
  return error;
}

enum error_code dp_attach_terminal(int slave) {
  int descriptor;
  enum error_code error = ERROR_NONE;

  if (slave < 0)
    return ERROR_INVALID_ARGUMENT;
  if (setsid() == -1)
    error = dp_record_failure(ERROR_PROCESS_IO, "setsid", NULL);
  else if (ioctl(slave, TIOCSCTTY, 0) == -1)
    error = dp_record_failure(ERROR_PROCESS_IO, "ioctl", "TIOCSCTTY");
  for (descriptor = STDIN_FILENO; !error && descriptor <= STDERR_FILENO;
       descriptor++) {
    if (dup2(slave, descriptor) == -1)
      error = dp_record_failure(ERROR_PROCESS_IO, "dup2", NULL);
  }
  if (slave > STDERR_FILENO && close(slave) == -1 && !error)
    error = dp_record_failure(ERROR_PROCESS_IO, "close", NULL);
  return error;
}

enum error_code dp_execute(char **arguments, char **environment,
                           unsigned preserve_fds) {
  char *empty_environment[] = {NULL};
  enum error_code error;

  if (arguments == NULL || arguments[0] == NULL)
    return ERROR_INVALID_ARGUMENT;
  error = prepare_execution_fds(preserve_fds);
  if (error)
    return error;
  environ = environment == NULL ? empty_environment : environment;
  execvp(arguments[0], arguments);
  return dp_record_failure(ERROR_PROCESS_START, "execvp", arguments[0]);
}

_Noreturn void dp_abort_child(int error_descriptor,
                              struct dp_child_report report) {
  dp_write(error_descriptor, &report, sizeof(report));
  _exit(EXIT_FAILURE);
}

/** The one saved failure note. */
static struct {
  enum error_code code;
  struct error_detail detail;
} failure_note;

enum error_code dp_record_failure(enum error_code code, const char *operation,
                                  const char *subject) {
  int kept_errno = errno;

  failure_note.code = code;
  failure_note.detail = (struct error_detail){.system_errno = kept_errno};
  if (operation != NULL)
    snprintf(failure_note.detail.operation,
             sizeof(failure_note.detail.operation), "%s", operation);
  if (subject != NULL)
    snprintf(failure_note.detail.subject, sizeof(failure_note.detail.subject),
             "%s", subject);
  errno = kept_errno;
  return code;
}

struct error_detail dp_take_failure(enum error_code code) {
  struct error_detail detail = {0};

  if (code != ERROR_NONE && failure_note.code == code)
    detail = failure_note.detail;
  failure_note.code = ERROR_NONE;
  failure_note.detail = (struct error_detail){0};
  return detail;
}
