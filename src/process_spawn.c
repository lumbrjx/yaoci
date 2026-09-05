#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <signal.h>

#include "process_child.h"
#include "process_kernel.h"
#include "process_spawn.h"
#include "yaoci/dp.h"

/** Inputs copied into a clone child before it enters its new namespace. */
struct clone_child {
  struct process_request request;
  struct creation_files files;
};

/** Read a child setup error or retain the parent's fallback error. */
static enum error_code read_child_error(int descriptor,
                                        enum error_code fallback) {
  enum error_code error;
  struct dp_fd_io received = dp_read(descriptor, &error, sizeof(error));

  dp_close(descriptor);
  return !received.error && received.size == sizeof(error) ? error : fallback;
}

/** Start the child setup callback used by clone(). */
static int run_cloned_child(void *argument) {
  struct clone_child *child = argument;

  run_process_child(child->request.settings, child->files);
}

struct child_handoff spawn_process(struct process_request request,
                                   struct creation_files files, char *stack,
                                   size_t stack_size) {
  struct child_handoff handoff = {-1, -1, -1, -1, ERROR_NONE};
  struct clone_child child = {request, files};
  struct dp_pid_result created;

  if (request.settings.namespaces & DP_NAMESPACE_PID)
    created = dp_clone(
        run_cloned_child, &child, stack + stack_size,
        dp_namespace_clone_flags(request.settings.namespaces) | SIGCHLD);
  else
    created = dp_fork();
  handoff.child = created.pid;
  if (created.error) {
    close_creation_files(files);
    handoff.error = ERROR_PROCESS_CREATE;
    return handoff;
  }
  if (handoff.child == 0 &&
      !(request.settings.namespaces & DP_NAMESPACE_PID)) {
    run_process_child(request.settings, files);
  }
  dp_close(files.rootfs);
  dp_close(files.errors[1]);
  dp_close_terminal(files.terminal_slave);
  handoff.error_channel = files.errors[0];
  handoff.execution_channel = files.errors[0];
  handoff.terminal_master = files.terminal_master;
  return handoff;
}

struct process_result confirm_process(struct child_handoff handoff) {
  struct process_result result = {
      .terminal_master = handoff.terminal_master,
      .execution_channel = handoff.execution_channel};
  struct process_observation observed;

  result.error = wait_process_stopped(handoff.child);
  if (result.error) {
    terminate_child_process(handoff.child);
    dp_close_terminal(handoff.terminal_master);
    result.error = read_child_error(handoff.error_channel, result.error);
    return result;
  }
  dp_close(handoff.error_channel);
  observed = observe_process(handoff.child);
  result.process = observed.identity;
  result.error = observed.error;
  if (result.error || observed.zombie) {
    terminate_child_process(handoff.child);
    dp_close_terminal(handoff.terminal_master);
    if (!result.error)
      result.error = ERROR_PROCESS_CREATE;
  }
  return result;
}
