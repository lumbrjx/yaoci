#include "yaoci/errors.h"

/** Return a stable diagnostic for a runtime error code. */
const char *error_message(enum error_code code) {
  switch (code) {
  case ERROR_NONE:
    return "no error";
  case ERROR_INVALID_ARGUMENT:
    return "invalid argument";
  case ERROR_BUNDLE_OPEN:
    return "cannot open bundle";
  case ERROR_BUNDLE_NOT_DIRECTORY:
    return "bundle is not a directory";
  case ERROR_CONFIG_OPEN:
    return "cannot open config.json";
  case ERROR_CONFIG_NOT_REGULAR:
    return "config.json is not a regular file";
  case ERROR_CONFIG_STREAM:
    return "cannot open config.json stream";
  case ERROR_CONFIG_PARSE:
    return "cannot parse config.json";
  case ERROR_CONFIG_MISSING:
    return "OCI configuration is missing";
  case ERROR_UNSUPPORTED_OCI_VERSION:
    return "unsupported OCI version";
  case ERROR_UNSUPPORTED_OCI_CONFIG:
    return "OCI configuration requests an unsupported setting";
  case ERROR_ROOT_PATH_REQUIRED:
    return "root.path is required";
  case ERROR_ROOTFS_RESOLVE:
    return "cannot resolve the container root filesystem";
  case ERROR_ROOTFS_NOT_DIRECTORY:
    return "container root filesystem is not a directory";
  case ERROR_ROOTFS_OUTSIDE_BUNDLE:
    return "relative root filesystem escapes the bundle";
  case ERROR_ROOTFS_ENTER:
    return "cannot enter the container root filesystem";
  case ERROR_MOUNT_CONFIG:
    return "invalid mount configuration";
  case ERROR_MOUNT_DESTINATION:
    return "cannot prepare mount destination";
  case ERROR_MOUNT_APPLY:
    return "cannot apply configured mount";
  case ERROR_MOUNT_PATH_RULE:
    return "cannot apply masked or read-only path";
  case ERROR_DEVICE_CONFIG:
    return "invalid device-node configuration";
  case ERROR_DEVICE_CREATE:
    return "cannot create container device";
  case ERROR_DEVICE_LINK:
    return "cannot create container device compatibility link";
  case ERROR_PROCESS_REQUIRED:
    return "process is required";
  case ERROR_PROCESS_ARGS_REQUIRED:
    return "process.args must contain an executable";
  case ERROR_PROCESS_CWD_NOT_ABSOLUTE:
    return "process.cwd must be an absolute path";
  case ERROR_PROCESS_CWD:
    return "cannot enter the configured process directory";
  case ERROR_PROCESS_GROUPS:
    return "cannot apply supplementary process groups";
  case ERROR_PROCESS_GID:
    return "cannot apply the process group ID";
  case ERROR_PROCESS_UID:
    return "cannot apply the process user ID";
  case ERROR_PROCESS_LIMIT_CONFIG:
    return "invalid process resource limit configuration";
  case ERROR_PROCESS_LIMIT:
    return "cannot apply process resource limit";
  case ERROR_PROCESS_OOM_SCORE_CONFIG:
    return "invalid process OOM score adjustment";
  case ERROR_PROCESS_OOM_SCORE:
    return "cannot apply process OOM score adjustment";
  case ERROR_PROCESS_SCHEDULER_CONFIG:
    return "invalid scheduler policy, priority, flags, or deadline values";
  case ERROR_PROCESS_SCHEDULER:
    return "cannot apply scheduler settings";
  case ERROR_PROCESS_IOPRIO_CONFIG:
    return "invalid I/O priority class or level";
  case ERROR_PROCESS_IOPRIO:
    return "cannot apply I/O priority";
  case ERROR_PROCESS_UMASK_CONFIG:
    return "umask must be between 0 and 0777";
  case ERROR_PROCESS_PRIVILEGES:
    return "cannot apply process privilege restrictions";
  case ERROR_PROCESS_CAPABILITIES_CONFIG:
    return "invalid process capability configuration";
  case ERROR_PROCESS_CAPABILITIES:
    return "cannot apply process capabilities";
  case ERROR_SECCOMP_CONFIG:
    return "invalid seccomp configuration";
  case ERROR_SECCOMP_APPLY:
    return "cannot install seccomp filter";
  case ERROR_PROCESS_IO:
    return "cannot prepare process standard I/O";
  case ERROR_PROCESS_FDS:
    return "cannot preserve inherited process descriptors";
  case ERROR_TERMINAL_CREATE:
    return "cannot create terminal";
  case ERROR_TERMINAL_CLOSE:
    return "cannot close terminal";
  case ERROR_KERNEL_UNSUPPORTED:
    return "kernel too old: yaoci needs Linux 5.12 or later";
  case ERROR_NAMESPACE_UNSUPPORTED:
    return "requested namespace is not supported yet";
  case ERROR_NAMESPACE_CREATE:
    return "cannot create requested namespace";
  case ERROR_HOSTNAME_CONFIG:
    return "hostname requires a private UTS namespace and valid length";
  case ERROR_HOSTNAME_SET:
    return "cannot set container hostname";
  case ERROR_NAMESPACE_CONFIG:
    return "invalid namespace path or type";
  case ERROR_NAMESPACE_JOIN:
    return "cannot join namespace";
  case ERROR_SYSCTL_CONFIG:
    return "unsupported sysctl or missing namespace for it";
  case ERROR_SYSCTL_APPLY:
    return "cannot apply container sysctl";
  case ERROR_CGROUP_CONFIG:
    return "invalid cgroup configuration";
  case ERROR_CGROUP_MANAGER:
    return "cannot communicate with cgroup manager";
  case ERROR_CGROUP_CREATE:
    return "cannot prepare container cgroup";
  case ERROR_CGROUP_JOB:
    return "systemd did not complete the container scope job";
  case ERROR_CGROUP_SCOPE_PATH:
    return "systemd did not report the container cgroup path";
  case ERROR_CGROUP_OPEN:
    return "cannot open the container cgroup directory";
  case ERROR_CGROUP_RESOURCES:
    return "cannot apply container cgroup resources";
  case ERROR_CGROUP_JOIN:
    return "cannot place container process in cgroup";
  case ERROR_CGROUP_VERIFY:
    return "cannot verify container cgroup membership";
  case ERROR_CGROUP_MEMBERSHIP:
    return "container process is absent from its cgroup";
  case ERROR_CGROUP_REMOVE:
    return "cannot remove container cgroup";
  case ERROR_CGROUP_SIGNAL:
    return "cannot signal container cgroup processes";
  case ERROR_CGROUP_NOT_OWNED:
    return "cannot signal all processes without a runtime-owned cgroup";
  case ERROR_SOCKET_PATH:
    return "invalid Unix socket path";
  case ERROR_SOCKET_CREATE:
    return "cannot create Unix socket";
  case ERROR_SOCKET_CONNECT:
    return "cannot connect Unix socket";
  case ERROR_SOCKET_ACCEPT:
    return "cannot accept Unix socket connection";
  case ERROR_SOCKET_FLAGS:
    return "cannot configure Unix socket flags";
  case ERROR_SOCKET_PERMISSIONS:
    return "cannot set Unix socket permissions";
  case ERROR_SOCKET_IO:
    return "Unix socket I/O failed";
  case ERROR_SOCKET_DESCRIPTOR:
    return "cannot transfer descriptor through Unix socket";
  case ERROR_SOCKET_CLOSE:
    return "cannot close Unix socket";
  case ERROR_NON_LINUX_CONFIG:
    return "non-Linux OCI configuration is unsupported";
  case ERROR_CONFIG_CAPTURE:
    return "cannot capture OCI configuration";
  case ERROR_LOG_CONFIGURE:
    return "cannot configure runtime log";
  case ERROR_LOG_FORMAT:
    return "unsupported runtime log format";
  case ERROR_DEBUG_CAPTURE:
    return "cannot configure debug capture";
  case ERROR_OUTPUT:
    return "cannot write command output";
  case ERROR_MEMORY:
    return "out of memory";
  case ERROR_PROCESS_CREATE:
    return "cannot create container process";
  case ERROR_PROCESS_DESCRIPTOR:
    return "cannot open container process descriptor";
  case ERROR_PROCESS_TIMEOUT:
    return "container process operation timed out";
  case ERROR_PROCESS_INSPECT:
    return "cannot inspect container process";
  case ERROR_PROCESS_NOT_FOUND:
    return "container process not found";
  case ERROR_PROCESS_SIGNAL:
    return "cannot signal container process";
  case ERROR_SIGNAL_INVALID:
    return "invalid signal";
  case ERROR_PROCESS_START:
    return "cannot start container process";
  case ERROR_PROCESS_CLEANUP:
    return "cannot clean up container process";
  case ERROR_PID_FILE_PATH:
    return "invalid PID file path";
  case ERROR_PID_FILE_EXISTS:
    return "PID file already exists";
  case ERROR_PID_FILE_WRITE:
    return "cannot publish PID file";
  case ERROR_PID_FILE_REMOVE:
    return "cannot discard PID file";
  case ERROR_STATE_ID:
    return "invalid container ID";
  case ERROR_STATE_EXISTS:
    return "container already exists";
  case ERROR_STATE_NOT_FOUND:
    return "container state not found";
  case ERROR_STATE_INVALID:
    return "container state is invalid";
  case ERROR_STATE_LOCK:
    return "cannot lock container state";
  case ERROR_STATE_READ:
    return "cannot read container state";
  case ERROR_STATE_WRITE:
    return "cannot persist container state";
  case ERROR_STATE_REMOVE:
    return "cannot remove container state";
  case ERROR_CONTAINER_NOT_CREATED:
    return "container is not in created state";
  case ERROR_HOOK_CONFIG:
    return "invalid lifecycle hook configuration";
  case ERROR_HOOK_FAILED:
    return "lifecycle hook failed";
  case ERROR_HOOK_TIMEOUT:
    return "lifecycle hook timed out";
  case ERROR_CLEANUP_UNPROVABLE:
    return "cannot prove cleanup: container has no owned cgroup or PID namespace";
  case ERROR_CONTAINER_RUNNING:
    return "container is still running";
  }

  return "unknown error";
}
