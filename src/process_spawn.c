#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <signal.h>

#include "hooks.h"
#include "process_child.h"
#include "process_kernel.h"
#include "process_spawn.h"
#include "yaoci/dp.h"

/** Inputs copied into a clone child before it enters its new namespace. */
struct clone_child {
  struct process_request request;
  struct creation_files files;
};

/** Start the child setup callback used by clone(). */
static int run_cloned_child(void *argument) {
  struct clone_child *child = argument;

  run_process_child(child->request, child->files);
}

/** A new PID or user namespace needs clone(); otherwise a plain fork works. */
static bool uses_clone(struct process_request request) {
  return (request.settings.namespaces &
          (DP_NAMESPACE_PID | DP_NAMESPACE_USER)) != 0;
}

struct child_handoff spawn_process(struct process_request request,
                                   struct creation_files files, char *stack,
                                   size_t stack_size) {
  struct child_handoff handoff = {-1, -1, -1, -1, -1, -1, ERROR_NONE};
  struct clone_child child = {request, files};
  struct dp_pid_result created;

  if (uses_clone(request))
    created = dp_clone(run_cloned_child, &child, stack + stack_size,
                       dp_namespace_clone_flags(request.settings.namespaces) |
                           SIGCHLD);
  else
    created =
        dp_fork_joined(request.settings.joins, request.settings.join_count);
  handoff.child = created.pid;
  if (created.error) {
    close_creation_files(files);
    handoff.error = ERROR_PROCESS_CREATE;
    return handoff;
  }
  if (handoff.child == 0 && !uses_clone(request)) {
    run_process_child(request, files);
  }
  dp_close(files.rootfs);
  dp_close(files.errors[1]);
  dp_close(files.start_gate[0]);
  dp_close(files.hook_gate[0]);
  dp_close_terminal(files.terminal_slave);
  handoff.error_channel = files.errors[0];
  handoff.execution_channel = files.errors[0];
  handoff.start_gate = files.start_gate[1];
  handoff.hook_gate = files.hook_gate[1];
  handoff.terminal_master = files.terminal_master;
  return handoff;
}

/** Let a paused child continue by sending it its host PID. */
static enum error_code release_child(struct child_handoff handoff) {
  int64_t pid = handoff.child;
  struct dp_fd_io released = dp_write(handoff.hook_gate, &pid, sizeof(pid));

  return released.error || released.size != sizeof(pid) ? ERROR_PROCESS_CREATE
                                                        : ERROR_NONE;
}

/** Write the paused child's ID maps, then release it. */
static enum error_code write_child_id_maps(struct process_request request,
                                           struct child_handoff handoff) {
  const struct process_settings *settings = &request.settings;
  enum error_code error = dp_write_id_maps(
      handoff.child, settings->uid_maps, settings->uid_map_count,
      settings->gid_maps, settings->gid_map_count);

  return error ? error : release_child(handoff);
}

/** Run the parent-side hooks while the child waits, then release it. */
static enum error_code run_runtime_hooks(struct process_request request,
                                         struct child_handoff handoff) {
  const struct hooks_settings *hooks = &request.settings.hooks;
  int64_t pid = handoff.child;
  enum error_code error =
      run_hook_list(&hooks->stages[HOOK_PRESTART], request.id, request.bundle,
                    "creating", pid);

  if (!error)
    error = run_hook_list(&hooks->stages[HOOK_CREATE_RUNTIME], request.id,
                          request.bundle, "creating", pid);
  return error ? error : release_child(handoff);
}

struct process_result confirm_process(struct process_request request,
                                      struct child_handoff handoff) {
  struct process_result result = {.terminal_master = handoff.terminal_master,
                                  .execution_channel =
                                      handoff.execution_channel};
  struct dp_child_report reported;
  struct process_observation observed;

  reported = dp_wait_child_ready(handoff.error_channel, 5000U);
  /* A child may pause for ID maps and then again for runtime hooks. */
  while (!reported.error && reported.pause != DP_PAUSE_NONE) {
    reported.error = reported.pause == DP_PAUSE_USER_MAPS
                         ? write_child_id_maps(request, handoff)
                         : run_runtime_hooks(request, handoff);
    /* A failed parent step may have left a note, like a failed child step. */
    reported.detail = dp_take_failure(reported.error);
    /* The child may then run its own createContainer hooks before reporting. */
    if (!reported.error)
      reported = dp_wait_child_ready(
          handoff.error_channel,
          5000U + hook_list_budget_ms(
                      &request.settings.hooks.stages[HOOK_CREATE_CONTAINER]));
  }
  dp_close(handoff.hook_gate);
  result.error = reported.error;
  result.detail = reported.detail;
  dp_close(handoff.error_channel);
  if (!result.error)
    result.error = dp_signal(handoff.child, SIGSTOP);
  if (!result.error)
    result.error = wait_process_stopped(handoff.child);
  dp_close(handoff.start_gate);
  if (result.error) {
    terminate_child_process(handoff.child);
    dp_close_terminal(handoff.terminal_master);
    return result;
  }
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
