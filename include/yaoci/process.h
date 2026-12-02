#ifndef YAOCI_PROCESS_H
#define YAOCI_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "yaoci/errors.h"

#define PROCESS_MOUNT_MAX 64
#define PROCESS_DEVICE_MAX 64
#define PROCESS_LIMIT_MAX 16
#define PROCESS_NAMESPACE_JOIN_MAX 8
#define PROCESS_ID_MAP_MAX 8

/** One OCI UID or GID mapping line: container range onto a host range. */
struct id_mapping {
  uint32_t container;
  uint32_t host;
  uint32_t size;
};
#define PROCESS_SECCOMP_RULE_MAX 128
#define PROCESS_SECCOMP_ARGUMENT_MAX 6
#define PROCESS_CGROUP_PATH_MAX 4095
#define PROCESS_CGROUP_UNIT_MAX 255

/** User and groups assigned to a process before it executes. */
struct user_settings {
  uid_t uid;
  gid_t gid;
  gid_t *groups;
  size_t group_count;
  bool configured;
};

/** Borrowed configuration for one filesystem mount. */
struct mount_settings {
  const char *source;
  const char *destination;
  const char *filesystem;
  char **options;
  size_t option_count;
};

/** Filesystem kind of one configured Linux device node. */
enum device_node_type {
  DEVICE_NODE_CHAR,
  DEVICE_NODE_BLOCK,
  DEVICE_NODE_FIFO,
};

/** Normalized metadata used to create one configured device node. */
struct device_settings {
  const char *path;
  uint32_t major;
  uint32_t minor;
  mode_t mode;
  uid_t uid;
  gid_t gid;
  enum device_node_type type;
};

/** Borrowed name and values of one process resource limit. */
struct process_limit {
  const char *name;
  uint64_t soft;
  uint64_t hard;
};

/** Borrowed names for one Linux capability set. */
struct capability_list {
  char **names;
  size_t count;
};

/** Requested process capabilities; absent means leave inherited sets alone. */
struct process_capabilities {
  struct capability_list bounding;
  struct capability_list permitted;
  struct capability_list effective;
  struct capability_list inheritable;
  struct capability_list ambient;
  bool configured;
};

/** One value comparison applied to a system-call argument. */
struct seccomp_argument {
  const char *operation;
  uint32_t index;
  uint64_t value;
  uint64_t value_two;
  bool index_present;
  bool value_present;
  bool value_two_present;
};

/** One action shared by a borrowed list of syscall names. */
struct seccomp_rule {
  char **names;
  size_t name_count;
  const char *action;
  uint32_t errno_value;
  bool errno_present;
  struct seccomp_argument arguments[PROCESS_SECCOMP_ARGUMENT_MAX];
  size_t argument_count;
};

/** Borrowed OCI seccomp policy translated away from schema-specific types. */
struct seccomp_settings {
  const char *default_action;
  uint32_t default_errno;
  bool default_errno_present;
  char **architectures;
  size_t architecture_count;
  char **flags;
  size_t flag_count;
  const char *listener_path;
  const char *listener_metadata;
  struct seccomp_rule rules[PROCESS_SECCOMP_RULE_MAX];
  size_t rule_count;
  bool configured;
  bool oversized;
};

/** Backend selected to manage one container control group. */
enum cgroup_manager {
  CGROUP_MANAGER_FILESYSTEM,
  CGROUP_MANAGER_SYSTEMD,
};

#define CGROUP_IO_DEVICE_MAX 64
#define CGROUP_DEVICE_RULE_MAX 64

/** Device kinds understood by the cgroup-v2 device hook. */
enum cgroup_device_type {
  CGROUP_DEVICE_ALL,
  CGROUP_DEVICE_BLOCK,
  CGROUP_DEVICE_CHAR,
};

/** Permission bits evaluated by a cgroup device policy. */
enum cgroup_device_access {
  CGROUP_DEVICE_MKNOD = 1U << 0,
  CGROUP_DEVICE_READ = 1U << 1,
  CGROUP_DEVICE_WRITE = 1U << 2,
};

/** One ordered device permission update from the OCI configuration. */
struct cgroup_device_rule {
  uint32_t major;
  uint32_t minor;
  unsigned access;
  enum cgroup_device_type type;
  bool major_set;
  bool minor_set;
  bool allow;
};

/** Fixed-capacity ordered device policy without runtime allocation. */
struct cgroup_device_policy {
  struct cgroup_device_rule rules[CGROUP_DEVICE_RULE_MAX];
  size_t rule_count;
};

/** Normalized cgroup-v2 controls for one block device. */
struct cgroup_io_device {
  uint32_t major;
  uint32_t minor;
  uint64_t weight;
  uint64_t read_bps;
  uint64_t write_bps;
  uint64_t read_iops;
  uint64_t write_iops;
  bool weight_set;
  bool read_bps_set;
  bool write_bps_set;
  bool read_iops_set;
  bool write_iops_set;
};

/** Fixed-capacity block-I/O policy without runtime heap allocation. */
struct cgroup_io_resources {
  struct cgroup_io_device devices[CGROUP_IO_DEVICE_MAX];
  size_t device_count;
  uint64_t weight;
  bool weight_set;
};

/** Resource controls applied to every task in a container cgroup. */
struct cgroup_resources {
  int64_t task_limit;
  int64_t memory_limit;
  int64_t memory_reservation;
  int64_t swap_limit;
  uint64_t cpu_weight;
  int64_t cpu_quota;
  uint64_t cpu_period;
  uint64_t cpu_burst;
  int64_t cpu_idle;
  const char *allowed_cpus;
  const char *allowed_memory_nodes;
  struct cgroup_io_resources io;
  struct cgroup_device_policy devices;
  bool task_limit_set;
  bool memory_limit_set;
  bool memory_reservation_set;
  bool swap_limit_set;
  bool cpu_weight_set;
  bool cpu_quota_set;
  bool cpu_period_set;
  bool cpu_burst_set;
  bool cpu_idle_set;
};

/** Borrowed cgroup location and the backend that interprets it. */
struct cgroup_settings {
  const char *path;
  enum cgroup_manager manager;
  /** Rootless: a cgroup that cannot be used is skipped unless limits need it. */
  bool rootless;
  struct cgroup_resources resources;
};

/** Durable identity of a cgroup owned by the runtime. */
struct cgroup_identity {
  char path[PROCESS_CGROUP_PATH_MAX + 1];
  char unit[PROCESS_CGROUP_UNIT_MAX + 1];
  enum cgroup_manager manager;
  bool owned;
};

/** One existing namespace to join instead of creating a new one. */
struct namespace_join {
  unsigned kind;
  const char *path;
};

/** Borrowed OCI scheduler settings applied with sched_setattr(). */
struct scheduler_settings {
  const char *policy;
  int nice;
  int priority;
  char **flags;
  size_t flag_count;
  uint64_t runtime;
  uint64_t deadline;
  uint64_t period;
  bool nice_present;
  bool configured;
};

/** Borrowed OCI I/O priority settings. */
struct io_priority_settings {
  const char *class_name;
  int priority;
  bool configured;
};

#define HOOK_MAX 8

/** OCI lifecycle points at which hooks run. */
enum hook_stage {
  HOOK_PRESTART,
  HOOK_CREATE_RUNTIME,
  HOOK_CREATE_CONTAINER,
  HOOK_START_CONTAINER,
  HOOK_POSTSTART,
  HOOK_POSTSTOP,
  HOOK_STAGE_COUNT,
};

/** One hook program; pointers are borrowed from the parsed configuration. */
struct hook_settings {
  const char *path;
  /** NULL-terminated argv, or NULL to run the path with itself as argv[0]. */
  char **args;
  /** NULL-terminated environment; NULL means an empty environment. */
  char **env;
  /** Seconds; 0 means the runtime default. */
  unsigned timeout;
};

/** Hooks of one stage in configured order. */
struct hook_list {
  struct hook_settings hooks[HOOK_MAX];
  size_t count;
};

/** Every configured lifecycle hook, indexed by stage. */
struct hooks_settings {
  struct hook_list stages[HOOK_STAGE_COUNT];
};

/** Borrowed settings used to prepare and execute a process. */
struct process_settings {
  char **arguments;
  char **environment;
  const char *directory;
  const char *hostname;
  struct user_settings user;
  struct process_capabilities capabilities;
  struct seccomp_settings seccomp;
  struct mount_settings mounts[PROCESS_MOUNT_MAX];
  size_t mount_count;
  struct device_settings devices[PROCESS_DEVICE_MAX];
  size_t device_count;
  struct process_limit limits[PROCESS_LIMIT_MAX];
  size_t limit_count;
  char **masked_paths;
  size_t masked_path_count;
  char **readonly_paths;
  size_t readonly_path_count;
  char **sysctl_names;
  char **sysctl_values;
  size_t sysctl_count;
  int oom_score_adj;
  bool oom_score_adj_configured;
  struct scheduler_settings scheduler;
  struct io_priority_settings io_priority;
  unsigned umask_value;
  bool umask_configured;
  bool terminal;
  bool no_new_privileges;
  bool root_readonly;
  /** Namespaces to create; joined kinds are listed in joins instead. */
  unsigned namespaces;
  struct namespace_join joins[PROCESS_NAMESPACE_JOIN_MAX];
  size_t join_count;
  struct hooks_settings hooks;
  /** Mappings for the user namespace being created (both required then). */
  struct id_mapping uid_maps[PROCESS_ID_MAP_MAX];
  size_t uid_map_count;
  struct id_mapping gid_maps[PROCESS_ID_MAP_MAX];
  size_t gid_map_count;
};

/** Process ID paired with the kernel marker that identifies its lifetime. */
struct process_identity {
  int64_t id;
  uint64_t started_at;
};

/** Result of comparing a saved process identity with the current system. */
enum process_status {
  PROCESS_ALIVE,
  PROCESS_GONE,
};

/** Complete input required to create one container process. */
struct process_request {
  struct process_settings settings;
  struct cgroup_settings cgroup;
  const char *rootfs;
  unsigned preserve_fds;
  bool no_pivot;
  /** Run without root: a user namespace is mandatory and cgroups optional. */
  bool rootless;
  /** Container identity reported to lifecycle hooks (may be NULL). */
  const char *id;
  const char *bundle;
};

/** Process creation outcome returned as one value. */
struct process_result {
  struct process_identity process;
  struct cgroup_identity cgroup;
  int terminal_master;
  int execution_channel;
  enum error_code error;
  struct error_detail detail;
};

/** Process inspection outcome returned as one value. */
struct process_check {
  enum process_status status;
  enum error_code error;
};

/** Create a configured, stopped process and return its verified identity. */
struct process_result create_process(struct process_request request);

/** Execute a stopped process and confirm that its program was replaced. */
enum error_code start_process(struct process_identity process,
                              int execution_channel);

/** Like start_process, waiting up to timeout_ms for the program to exec. */
enum error_code start_process_within(struct process_identity process,
                                     int execution_channel,
                                     unsigned timeout_ms);

/** Send a named or numeric signal to an identity-checked process. */
enum error_code signal_process(struct process_identity process,
                               const char *signal_name);

/** Signal every process in an identity-checked container's owned cgroup. */
enum error_code signal_processes(struct process_identity process,
                                 struct cgroup_identity cgroup,
                                 const char *signal_name);

/** Terminate a process if its persisted identity is still current. */
enum error_code terminate_process(struct process_identity process);

/**
 * Succeed when killing this process is enough to clear the container: it is
 * gone, or it is the init of its own PID namespace. Otherwise descendants
 * could survive with no owned cgroup to find them.
 */
enum error_code verify_cleanup_provable(struct process_identity process);

/** Determine whether a persisted process identity is still alive. */
struct process_check check_process(struct process_identity process);

#endif /* YAOCI_PROCESS_H */
