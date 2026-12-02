#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

#define HOOK_DEFAULT_TIMEOUT_S 30U
#define HOOK_POLL_MS 5

/** Replace this process with the hook; never returns. */
static _Noreturn void exec_hook(const struct hook_settings *hook, int input) {
  char *default_args[] = {(char *)hook->path, NULL};
  char *empty_env[] = {NULL};
  int null = open("/dev/null", O_WRONLY);

  if (dup2(input, STDIN_FILENO) == -1 || null == -1 ||
      dup2(null, STDOUT_FILENO) == -1 || dup2(null, STDERR_FILENO) == -1)
    _exit(126);
  close_range(STDERR_FILENO + 1, ~0U, 0);
  execve(hook->path, hook->args != NULL ? hook->args : default_args,
         hook->env != NULL ? hook->env : empty_env);
  _exit(127);
}

/** Wait until the hook exits or the deadline passes; kill it on timeout. */
static enum error_code wait_for_hook(pid_t child, unsigned timeout_s) {
  const struct timespec pause = {0, HOOK_POLL_MS * 1000000L};
  struct timespec now;
  long long deadline;
  int status;

  if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    return ERROR_HOOK_FAILED;
  deadline = (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000 +
             (long long)timeout_s * 1000;
  for (;;) {
    pid_t done = waitpid(child, &status, WNOHANG);

    if (done == child)
      return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? ERROR_NONE
                                                            : ERROR_HOOK_FAILED;
    if (done == -1 && errno != EINTR)
      return ERROR_HOOK_FAILED;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
      break;
    if ((long long)now.tv_sec * 1000 + now.tv_nsec / 1000000 >= deadline)
      break;
    nanosleep(&pause, NULL);
  }
  /* shortcut: only the hook itself is killed, not processes it spawned. */
  kill(child, SIGKILL);
  waitpid(child, &status, 0);
  return ERROR_HOOK_TIMEOUT;
}

enum error_code dp_run_hook(const struct hook_settings *hook,
                            const char *input, size_t size) {
  struct sigaction ignore = {.sa_handler = SIG_IGN};
  struct sigaction previous;
  struct dp_pipe_result channel;
  struct dp_pid_result child;
  enum error_code error;

  if (hook == NULL || hook->path == NULL || hook->path[0] != '/' ||
      (input == NULL && size != 0))
    return ERROR_INVALID_ARGUMENT;
  channel = dp_make_pipe();
  if (channel.error)
    return ERROR_HOOK_FAILED;
  child = dp_fork();
  if (child.error) {
    dp_close(channel.read_end);
    dp_close(channel.write_end);
    return ERROR_HOOK_FAILED;
  }
  if (child.pid == 0) {
    dp_close(channel.write_end);
    exec_hook(hook, channel.read_end);
  }
  dp_close(channel.read_end);
  /* A hook may exit without reading; that must not kill the runtime. */
  sigaction(SIGPIPE, &ignore, &previous);
  dp_write(channel.write_end, input, size);
  sigaction(SIGPIPE, &previous, NULL);
  dp_close(channel.write_end);
  error = wait_for_hook(child.pid, hook->timeout != 0
                                       ? hook->timeout
                                       : HOOK_DEFAULT_TIMEOUT_S);
  return error;
}
