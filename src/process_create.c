#include "hooks.h"
#include <limits.h>
#include <string.h>

#include "cgroup.h"
#include "process_kernel.h"
#include "process_resources.h"
#include "process_spawn.h"
#include "yaoci/dp.h"
#include "yaoci/process.h"

/**
 * Validate one process creation request before acquiring resources.
 *
 * Runs before any cgroup, pipe or child exists, so a bad config costs
 * nothing to undo. validate_config (src/oci_config.c) already refused
 * OCI fields yaoci does not support; this function checks that the
 * supported values are in range and fit together. Each check returns the
 * error code CREATE reports. The same dp_validate_* rules run again in the
 * child just before each setting is applied.
 */
static enum error_code validate_request(struct process_request request) {
  struct process_settings settings = request.settings;

  /*
   * Rule: there is a program to run, a working directory and a rootfs.
   * Rejects: empty process.args, no cwd, no resolved rootfs.
   */
  if (settings.arguments == NULL || settings.arguments[0] == NULL ||
      settings.directory == NULL || request.rootfs == NULL)
    return ERROR_INVALID_ARGUMENT;
  /*
   * Rule: the kernel has openat2 (5.6) and mount_setattr (5.12).
   * Rejects: Linux older than 5.12. Mount and path safety rely on both, and
   * there is no fallback.
   */
  if (dp_check_kernel_support())
    return ERROR_KERNEL_UNSUPPORTED;
  /* Rule: a non-zero supplementary group count comes with its list. */
  if (settings.user.configured && settings.user.group_count != 0 &&
      settings.user.groups == NULL)
    return ERROR_INVALID_ARGUMENT;
  /*
   * Rule (process.rlimits): at most 16, known RLIMIT_* names, no name twice,
   * soft <= hard, hard <= RLIM_INFINITY. See dp_validate_limits.
   * Rejects: e.g. RLIMIT_NOFILE soft 4096 with hard 1024.
   */
  if (dp_validate_limits(settings.limits, settings.limit_count))
    return ERROR_PROCESS_LIMIT_CONFIG;
  /*
   * Rule (process.oomScoreAdj): -1000..1000, the kernel's range.
   * Rejects: e.g. 2000.
   */
  if (settings.oom_score_adj_configured &&
      dp_validate_oom_score_adj(settings.oom_score_adj))
    return ERROR_PROCESS_OOM_SCORE_CONFIG;
  /*
   * Rule (process.user.umask): 0..0777, permission bits only.
   * Rejects: e.g. 01000.
   */
  if (settings.umask_configured && dp_validate_umask(settings.umask_value))
    return ERROR_PROCESS_UMASK_CONFIG;
  /*
   * Rule (process.scheduler): known policy and flags, nice -20..19,
   * priority 1..99 only for FIFO/RR, runtime <= deadline <= period only
   * for DEADLINE. See dp_validate_scheduler.
   * Rejects: e.g. SCHED_OTHER with priority 50.
   */
  if (dp_validate_scheduler(&settings.scheduler))
    return ERROR_PROCESS_SCHEDULER_CONFIG;
  /*
   * Rule (process.ioPriority): class RT, BE or IDLE, level 0..7.
   * Rejects: e.g. IOPRIO_CLASS_BE with priority 9.
   */
  if (dp_validate_io_priority(&settings.io_priority))
    return ERROR_PROCESS_IOPRIO_CONFIG;
  /*
   * Rule (process.capabilities): known CAP_* names, no name twice in a set,
   * effective within permitted, ambient within permitted AND inheritable.
   * See dp_validate_capabilities.
   * Rejects: e.g. CAP_NET_ADMIN effective but not permitted; the kernel
   * would refuse it later, in the child.
   */
  if (dp_validate_capabilities(&settings.capabilities))
    return ERROR_PROCESS_CAPABILITIES_CONFIG;
  /*
   * Rule (linux.seccomp): known actions, architectures, flags and syscall
   * names, at most 128 rules, no SCMP_ACT_NOTIFY or listener.
   * See dp_validate_seccomp.
   * Rejects: e.g. a rule naming a syscall libseccomp does not know.
   */
  if (dp_validate_seccomp(&settings.seccomp))
    return ERROR_SECCOMP_CONFIG;
  /*
   * Rule: uid and gid maps are given exactly when a user namespace is
   * created, and always together.
   * Rejects: maps without a new user namespace (nothing to map), a new user
   * namespace without maps (every ID inside would be "nobody"), or only one
   * of the two maps.
   */
  if (((settings.namespaces & DP_NAMESPACE_USER) != 0) !=
          (settings.uid_map_count != 0) ||
      (settings.uid_map_count != 0) != (settings.gid_map_count != 0))
    return ERROR_NAMESPACE_CONFIG;
  /*
   * Rule: --rootless needs a user namespace, created or joined.
   * Rejects: a rootless CREATE whose config has no user namespace. Without
   * one, an unprivileged runtime cannot mount, chroot or set up devices.
   */
  if (request.rootless && !(settings.namespaces & DP_NAMESPACE_USER)) {
    bool joins_user = false;
    size_t index;

    for (index = 0; index < settings.join_count; index++)
      joins_user = joins_user || settings.joins[index].kind == DP_NAMESPACE_USER;
    if (!joins_user)
      return ERROR_NAMESPACE_CONFIG;
  }
  /*
   * Rule (linux.namespaces[].path): at most 8 joins; only network, IPC,
   * UTS, cgroup, PID and user can be joined; a kind is never both joined
   * and created, nor joined twice; no joins when a user namespace is
   * created; each path opens as a namespace file of that exact kind.
   * See dp_validate_namespace_joins.
   * Rejects: e.g. joining a mount namespace, or a "network" path that is
   * really an IPC namespace.
   */
  if (dp_validate_namespace_joins(settings.joins, settings.join_count,
                                  settings.namespaces))
    return ERROR_NAMESPACE_CONFIG;
  /*
   * Rule (mounts): at most 64, and only with a new mount namespace.
   * Rejects: mounts without a mount namespace; they would land on the host.
   */
  if (settings.mount_count > PROCESS_MOUNT_MAX ||
      (settings.mount_count != 0 &&
       !(settings.namespaces & DP_NAMESPACE_MOUNT)))
    return ERROR_MOUNT_CONFIG;
  /*
   * Rule (root.readonly): needs a mount namespace.
   * Rejects: a read-only root without one; it would remount a host mount.
   */
  if (settings.root_readonly && !(settings.namespaces & DP_NAMESPACE_MOUNT))
    return ERROR_MOUNT_CONFIG;
  /*
   * Rule (linux.sysctl): needs a mount namespace; each key is a well-formed
   * dotted name; net.* needs a created network namespace; fs.mqueue.* and
   * the System V IPC keys need a created IPC namespace; anything else is
   * refused. See dp_validate_sysctls.
   * Rejects: e.g. vm.swappiness (host-wide), or net.ipv4.ip_forward while
   * sharing the host's network namespace.
   */
  if (dp_validate_sysctls(settings.sysctl_names, settings.sysctl_values,
                          settings.sysctl_count, settings.namespaces))
    return ERROR_SYSCTL_CONFIG;
  /*
   * Rule (linux.maskedPaths, linux.readonlyPaths): need a mount namespace,
   * and a non-zero count comes with its list.
   * Rejects: path rules without a mount namespace; they would hide or lock
   * paths on the host.
   */
  if ((settings.masked_path_count != 0 ||
       settings.readonly_path_count != 0) &&
      !(settings.namespaces & DP_NAMESPACE_MOUNT))
    return ERROR_MOUNT_CONFIG;
  if ((settings.masked_path_count != 0 && settings.masked_paths == NULL) ||
      (settings.readonly_path_count != 0 && settings.readonly_paths == NULL))
    return ERROR_MOUNT_CONFIG;
  /*
   * Rule (hostname): at most HOST_NAME_MAX (64) characters, and only with a
   * created UTS namespace.
   * Rejects: a hostname while sharing the host's UTS namespace; it would
   * rename the host.
   */
  if (settings.hostname != NULL && settings.hostname[0] != '\0' &&
      (strlen(settings.hostname) > HOST_NAME_MAX ||
       !(settings.namespaces & DP_NAMESPACE_UTS)))
    return ERROR_HOSTNAME_CONFIG;
  /*
   * Rule (--preserve-fds N): descriptors 3 .. 3+N-1 are open right now.
   * Rejects: e.g. --preserve-fds 2 when fd 4 is closed.
   */
  return dp_validate_inherited_fds(request.preserve_fds);
}

/** Remove an unpublished cgroup while preserving the creation failure. */
static void discard_cgroup(struct cgroup_handle *cgroup) {
  struct cgroup_identity identity = cgroup->identity;

  close_cgroup(cgroup);
  remove_cgroup(identity);
}

/** Join a confirmed child or roll it and its cgroup back on failure. */
static struct process_result finish_cgroup(struct process_result result,
                                           struct cgroup_handle *cgroup) {
  enum error_code error;

  if (result.error) {
    discard_cgroup(cgroup);
    return result;
  }
  error = join_cgroup(cgroup, result.process.id);
  close_cgroup(cgroup);
  if (!error) {
    result.cgroup = cgroup->identity;
    return result;
  }
  terminate_child_process(result.process.id);
  dp_close_terminal(result.terminal_master);
  remove_cgroup(cgroup->identity);
  result.terminal_master = -1;
  result.error = error;
  return result;
}

/**
 * Make the container process and return it stopped and placed in its
 * cgroup.
 *
 * Order:
 *   1. validate_request checks that the settings fit together.
 *   2. prepare_cgroup creates the cgroup that will hold the limits.
 *   3. open_creation_files opens the rootfs directory and the pipes used
 *      to talk to the child: `errors` (child to parent: ready, paused or
 *      an error), `start_gate` (the child waits on it) and `hook_gate`
 *      (parent to child: continue after a pause).
 *   4. spawn_process forks or clones the child.
 *   5. confirm_process waits for the child to report ready, then stops it.
 *   6. finish_cgroup moves the stopped child into the cgroup.
 * Each failure removes what earlier steps created.
 *
 * child_stack is the stack clone() runs the child on; fork() does not
 * need it because the child gets a copy of the parent's stack.
 *
 * Flow: CREATE 5/9. Next: spawn_process (src/process_spawn.c).
 */
struct process_result create_process(struct process_request request) {
  struct process_result result = {
      .terminal_master = -1, .execution_channel = -1};
  struct creation_files files;
  struct child_handoff handoff;
  struct cgroup_handle cgroup;
  char child_stack[1024U * 1024U];

  result.error = validate_request(request);
  if (result.error)
    return result;
  cgroup = prepare_cgroup(request.cgroup);
  if (cgroup.error) {
    result.error = cgroup.error;
    return result;
  }
  files = open_creation_files(request.rootfs, request.settings.terminal,
                              hooks_need_handoff(&request.settings.hooks) ||
                                  (request.settings.namespaces &
                                   DP_NAMESPACE_USER) != 0);
  if (files.error) {
    discard_cgroup(&cgroup);
    return (struct process_result){.terminal_master = -1,
                                   .execution_channel = -1,
                                   .error = files.error};
  }
  handoff = spawn_process(request, files, child_stack, sizeof(child_stack));
  if (handoff.error) {
    discard_cgroup(&cgroup);
    return (struct process_result){.terminal_master = -1,
                                   .execution_channel = -1,
                                   .error = handoff.error};
  }
  return finish_cgroup(confirm_process(request, handoff), &cgroup);
}
