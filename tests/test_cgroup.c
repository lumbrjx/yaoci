#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cgroup.h"
#include "tests.h"
#include "yaoci/dp.h"

/** Create one empty regular file used to model a cgroup control file. */
static void create_control_file(const char *path) {
  int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);

  assert(descriptor >= 0);
  assert(close(descriptor) == 0);
}

/** Assert the complete text currently held by a fake control file. */
static void assert_control_value(const char *path, const char *expected) {
  char value[256] = {0};
  int descriptor = open(path, O_RDONLY);
  ssize_t size;

  assert(descriptor >= 0);
  size = read(descriptor, value, sizeof(value) - 1);
  assert(size == (ssize_t)strlen(expected));
  assert(strcmp(value, expected) == 0);
  assert(close(descriptor) == 0);
}

/** Record a test child as a direct member of one fake cgroup. */
static void write_process_file(const char *path, pid_t process) {
  char text[32];
  int descriptor;
  int length = snprintf(text, sizeof(text), "%ld\n", (long)process);

  assert(length > 0 && (size_t)length < sizeof(text));
  descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
  assert(descriptor >= 0);
  assert(write(descriptor, text, (size_t)length) == length);
  assert(close(descriptor) == 0);
}

/** Verify --all's data plane reaches direct and nested cgroup members. */
static void test_cgroup_signal_tree(void) {
  char root[] = "/tmp/yaoci-cgroup-signal.XXXXXX";
  char controllers[PATH_MAX];
  char group[PATH_MAX];
  char nested[PATH_MAX];
  char processes[PATH_MAX];
  char child_processes[PATH_MAX];
  pid_t direct;
  pid_t descendant;
  int status;
  enum error_code error;

  assert(signal_cgroup((struct cgroup_identity){0}, SIGKILL) ==
         ERROR_CGROUP_NOT_OWNED);

  assert(mkdtemp(root) != NULL);
  assert(snprintf(controllers, sizeof(controllers), "%s/cgroup.controllers",
                  root) > 0);
  assert(snprintf(group, sizeof(group), "%s/container", root) > 0);
  assert(snprintf(nested, sizeof(nested), "%s/child", group) > 0);
  assert(snprintf(processes, sizeof(processes), "%s/cgroup.procs", group) > 0);
  assert(snprintf(child_processes, sizeof(child_processes),
                  "%s/cgroup.procs", nested) > 0);
  create_control_file(controllers);
  assert(mkdir(group, 0700) == 0);
  assert(mkdir(nested, 0700) == 0);
  direct = fork();
  assert(direct >= 0);
  if (direct == 0) {
    for (;;)
      pause();
  }
  descendant = fork();
  assert(descendant >= 0);
  if (descendant == 0) {
    for (;;)
      pause();
  }
  write_process_file(processes, direct);
  write_process_file(child_processes, descendant);
  error = dp_cgroup_signal_tree(root, "container", SIGTERM);
  if (error) {
    kill(direct, SIGKILL);
    kill(descendant, SIGKILL);
  }
  assert(waitpid(direct, &status, 0) == direct);
  assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
  assert(waitpid(descendant, &status, 0) == descendant);
  assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);
  assert(error == ERROR_NONE);
  assert(unlink(child_processes) == 0);
  assert(unlink(processes) == 0);
  assert(rmdir(nested) == 0);
  assert(rmdir(group) == 0);
  assert(unlink(controllers) == 0);
  assert(rmdir(root) == 0);
}

/** Prefer cgroup.kill for atomic SIGKILL delivery when available. */
static void test_cgroup_atomic_kill(void) {
  char root[] = "/tmp/yaoci-cgroup-kill.XXXXXX";
  char controllers[PATH_MAX];
  char group[PATH_MAX];
  char control[PATH_MAX];
  char value;
  int descriptor;

  assert(mkdtemp(root) != NULL);
  assert(snprintf(controllers, sizeof(controllers), "%s/cgroup.controllers",
                  root) > 0);
  assert(snprintf(group, sizeof(group), "%s/container", root) > 0);
  assert(snprintf(control, sizeof(control), "%s/cgroup.kill", group) > 0);
  create_control_file(controllers);
  assert(mkdir(group, 0700) == 0);
  create_control_file(control);
  assert(dp_cgroup_signal_tree(root, "container", SIGKILL) == ERROR_NONE);
  descriptor = open(control, O_RDONLY);
  assert(descriptor >= 0);
  assert(read(descriptor, &value, 1) == 1 && value == '1');
  assert(close(descriptor) == 0);
  assert(unlink(control) == 0);
  assert(rmdir(group) == 0);
  assert(unlink(controllers) == 0);
  assert(rmdir(root) == 0);
}

/** Write a small control file with the supplied content. */
static void write_events(const char *path, const char *content) {
  int descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

  assert(descriptor >= 0);
  assert(write(descriptor, content, strlen(content)) ==
         (ssize_t)strlen(content));
  assert(close(descriptor) == 0);
}

/** Wait for cgroup.events and remove nested cgroups deepest first. */
static void test_cgroup_tree_cleanup(void) {
  char root[] = "/tmp/yaoci-cgroup-tree.XXXXXX";
  char controllers[PATH_MAX];
  char group[PATH_MAX];
  char events[PATH_MAX];
  char first[PATH_MAX];
  char second[PATH_MAX];
  char sibling[PATH_MAX];

  assert(mkdtemp(root) != NULL);
  assert(snprintf(controllers, sizeof(controllers), "%s/cgroup.controllers",
                  root) > 0);
  assert(snprintf(group, sizeof(group), "%s/container", root) > 0);
  assert(snprintf(events, sizeof(events), "%s/cgroup.events", group) > 0);
  assert(snprintf(first, sizeof(first), "%s/a", group) > 0);
  assert(snprintf(second, sizeof(second), "%s/a/b", group) > 0);
  assert(snprintf(sibling, sizeof(sibling), "%s/c", group) > 0);
  create_control_file(controllers);
  assert(mkdir(group, 0700) == 0);

  write_events(events, "populated 1\nfrozen 0\n");
  assert(dp_cgroup_wait_empty(root, "container", 100) ==
         ERROR_PROCESS_TIMEOUT);
  write_events(events, "populated 0\nfrozen 0\n");
  assert(dp_cgroup_wait_empty(root, "container", 100) == ERROR_NONE);
  assert(dp_cgroup_wait_empty(root, "missing", 100) == ERROR_NONE);
  assert(unlink(events) == 0);

  assert(mkdir(first, 0700) == 0);
  assert(mkdir(second, 0700) == 0);
  assert(mkdir(sibling, 0700) == 0);
  assert(dp_cgroup_remove_tree(root, "container") == ERROR_NONE);
  assert(access(group, F_OK) == -1 && errno == ENOENT);
  assert(dp_cgroup_remove_tree(root, "container") == ERROR_NONE);
  assert(unlink(controllers) == 0);
  assert(rmdir(root) == 0);
}

/** Exercise safe prepare, membership, verification, and removal. */
static void test_filesystem_cgroup_lifecycle(void) {
  char temporary_root[] = "/tmp/yaoci-cgroup.XXXXXX";
  char controllers[PATH_MAX];
  char parent[PATH_MAX];
  char directory[PATH_MAX];
  char task_limit[PATH_MAX];
  char memory_limit[PATH_MAX];
  char memory_reservation[PATH_MAX];
  char swap_limit[PATH_MAX];
  char cpu_weight[PATH_MAX];
  char cpu_bandwidth[PATH_MAX];
  char cpu_burst[PATH_MAX];
  char cpu_idle[PATH_MAX];
  char allowed_cpus[PATH_MAX];
  char allowed_memory_nodes[PATH_MAX];
  char io_weight[PATH_MAX];
  char io_limit[PATH_MAX];
  char processes[PATH_MAX];
  struct dp_cgroup cgroup;
  struct dp_cgroup existing;
  struct cgroup_resources memory = {
      .memory_limit = 64,
      .memory_reservation = 32,
      .swap_limit = 16,
      .memory_limit_set = true,
      .memory_reservation_set = true,
      .swap_limit_set = true};
  struct cgroup_resources cpu = {
      .cpu_weight = 59,
      .cpu_quota = 50000,
      .cpu_period = 100000,
      .cpu_burst = 10000,
      .cpu_idle = 1,
      .allowed_cpus = "0-1",
      .allowed_memory_nodes = "0",
      .cpu_weight_set = true,
      .cpu_quota_set = true,
      .cpu_period_set = true,
      .cpu_burst_set = true,
      .cpu_idle_set = true};
  struct cgroup_resources io = {
      .io = {.weight = 4950, .weight_set = true}};
  struct stat metadata;

  assert(mkdtemp(temporary_root) != NULL);
  assert(snprintf(controllers, sizeof(controllers), "%s/cgroup.controllers",
                  temporary_root) > 0);
  assert(snprintf(parent, sizeof(parent), "%s/yaoci", temporary_root) > 0);
  assert(snprintf(directory, sizeof(directory), "%s/yaoci/container",
                  temporary_root) > 0);
  assert(snprintf(processes, sizeof(processes), "%s/cgroup.procs",
                  directory) > 0);
  assert(snprintf(task_limit, sizeof(task_limit), "%s/pids.max", directory) >
         0);
  assert(snprintf(memory_limit, sizeof(memory_limit), "%s/memory.max",
                  directory) > 0);
  assert(snprintf(memory_reservation, sizeof(memory_reservation),
                  "%s/memory.low", directory) > 0);
  assert(snprintf(swap_limit, sizeof(swap_limit), "%s/memory.swap.max",
                  directory) > 0);
  assert(snprintf(cpu_weight, sizeof(cpu_weight), "%s/cpu.weight", directory) >
         0);
  assert(snprintf(cpu_bandwidth, sizeof(cpu_bandwidth), "%s/cpu.max",
                  directory) > 0);
  assert(snprintf(cpu_burst, sizeof(cpu_burst), "%s/cpu.max.burst", directory) >
         0);
  assert(snprintf(cpu_idle, sizeof(cpu_idle), "%s/cpu.idle", directory) > 0);
  assert(snprintf(allowed_cpus, sizeof(allowed_cpus), "%s/cpuset.cpus",
                  directory) > 0);
  assert(snprintf(allowed_memory_nodes, sizeof(allowed_memory_nodes),
                  "%s/cpuset.mems", directory) > 0);
  assert(snprintf(io_weight, sizeof(io_weight), "%s/io.weight", directory) > 0);
  assert(snprintf(io_limit, sizeof(io_limit), "%s/io.max", directory) > 0);
  io.io.devices[0] = (struct cgroup_io_device){
      .major = 8,
      .minor = 0,
      .weight = 4950,
      .read_bps = 10485760,
      .write_bps = 5242880,
      .read_iops = 1000,
      .write_iops = 500,
      .weight_set = true,
      .read_bps_set = true,
      .write_bps_set = true,
      .read_iops_set = true,
      .write_iops_set = true};
  create_control_file(controllers);
  cgroup = dp_cgroup_prepare(temporary_root, "/yaoci/container/");
  assert(cgroup.error == ERROR_NONE);
  assert(cgroup.created);
  assert(stat(directory, &metadata) == 0);
  assert(S_ISDIR(metadata.st_mode));
  assert(dp_cgroup_set_task_limit(cgroup, 23) == ERROR_CGROUP_RESOURCES);
  create_control_file(task_limit);
  assert(dp_cgroup_set_task_limit(cgroup, 23) == ERROR_NONE);
  assert_control_value(task_limit, "23");
  assert(dp_cgroup_set_task_limit(cgroup, -1) == ERROR_NONE);
  assert_control_value(task_limit, "max");
  assert(dp_cgroup_set_task_limit(cgroup, -2) == ERROR_INVALID_ARGUMENT);
  assert(dp_cgroup_set_memory(cgroup, &memory) == ERROR_CGROUP_RESOURCES);
  create_control_file(memory_limit);
  create_control_file(memory_reservation);
  create_control_file(swap_limit);
  assert(dp_cgroup_set_memory(cgroup, &memory) == ERROR_NONE);
  assert_control_value(memory_limit, "64");
  assert_control_value(memory_reservation, "32");
  assert_control_value(swap_limit, "16");
  memory.memory_limit = -1;
  memory.memory_reservation = -1;
  memory.swap_limit = -1;
  assert(dp_cgroup_set_memory(cgroup, &memory) == ERROR_NONE);
  assert_control_value(memory_limit, "max");
  assert_control_value(memory_reservation, "max");
  assert_control_value(swap_limit, "max");
  assert(dp_cgroup_set_cpu(cgroup, &cpu) == ERROR_CGROUP_RESOURCES);
  create_control_file(cpu_weight);
  create_control_file(cpu_bandwidth);
  create_control_file(cpu_burst);
  create_control_file(cpu_idle);
  create_control_file(allowed_cpus);
  create_control_file(allowed_memory_nodes);
  assert(dp_cgroup_set_cpu(cgroup, &cpu) == ERROR_NONE);
  assert_control_value(cpu_weight, "59");
  assert_control_value(cpu_bandwidth, "50000 100000");
  assert_control_value(cpu_burst, "10000");
  assert_control_value(cpu_idle, "1");
  assert_control_value(allowed_cpus, "0-1");
  assert_control_value(allowed_memory_nodes, "0");
  cpu.cpu_quota = -1;
  assert(dp_cgroup_set_cpu(cgroup, &cpu) == ERROR_NONE);
  assert_control_value(cpu_bandwidth, "max 100000");
  assert(dp_cgroup_set_io(cgroup, &io) == ERROR_CGROUP_RESOURCES);
  create_control_file(io_weight);
  create_control_file(io_limit);
  assert(dp_cgroup_set_io(cgroup, &io) == ERROR_NONE);
  assert_control_value(io_weight, "default 4950");
  io.io.device_count = 1;
  assert(dp_cgroup_set_io(cgroup, &io) == ERROR_NONE);
  assert_control_value(io_weight, "8:0 4950");
  assert_control_value(
      io_limit,
      "8:0 rbps=10485760 wbps=5242880 riops=1000 wiops=500");
  io.devices = (struct cgroup_device_policy){
      .rules = {{.access = CGROUP_DEVICE_READ,
                 .type = CGROUP_DEVICE_CHAR,
                 .allow = true}},
      .rule_count = 1};
  assert(dp_cgroup_set_devices(cgroup, &io) == ERROR_CGROUP_RESOURCES);
  io.devices.rules[0].access = 8;
  assert(dp_cgroup_set_devices(cgroup, &io) == ERROR_CGROUP_CONFIG);
  io.devices = (struct cgroup_device_policy){
      .rules = {{.access = CGROUP_DEVICE_READ,
                 .type = CGROUP_DEVICE_CHAR,
                 .allow = true},
                {.major = 1,
                 .minor = 3,
                 .access = CGROUP_DEVICE_READ,
                 .type = CGROUP_DEVICE_CHAR,
                 .major_set = true,
                 .minor_set = true,
                 .allow = false}},
      .rule_count = 2};
  /* Broad allow then specific deny is valid; the fake cgroup cannot attach. */
  assert(dp_cgroup_set_devices(cgroup, &io) == ERROR_CGROUP_RESOURCES);
  assert(dp_cgroup_has_process(cgroup, getpid()) == ERROR_CGROUP_VERIFY);
  create_control_file(processes);
  assert(dp_cgroup_has_process(cgroup, getpid()) == ERROR_CGROUP_MEMBERSHIP);
  assert(dp_cgroup_wait_process(cgroup, getpid(), 20) ==
         ERROR_CGROUP_MEMBERSHIP);
  assert(dp_cgroup_join(cgroup, getpid()) == ERROR_NONE);
  assert(dp_cgroup_wait_process(cgroup, getpid(), 20) == ERROR_NONE);
  dp_cgroup_close(cgroup);
  existing = dp_cgroup_prepare(temporary_root, "yaoci/container");
  assert(existing.error == ERROR_NONE);
  assert(!existing.created);
  dp_cgroup_close(existing);
  assert(unlink(io_limit) == 0);
  assert(unlink(io_weight) == 0);
  assert(unlink(allowed_memory_nodes) == 0);
  assert(unlink(allowed_cpus) == 0);
  assert(unlink(cpu_idle) == 0);
  assert(unlink(cpu_burst) == 0);
  assert(unlink(cpu_bandwidth) == 0);
  assert(unlink(cpu_weight) == 0);
  assert(unlink(swap_limit) == 0);
  assert(unlink(memory_reservation) == 0);
  assert(unlink(memory_limit) == 0);
  assert(unlink(task_limit) == 0);
  assert(unlink(processes) == 0);
  assert(dp_cgroup_remove(temporary_root, "yaoci/container") == ERROR_NONE);
  assert(access(directory, F_OK) == -1 && errno == ENOENT);
  assert(rmdir(parent) == 0);
  assert(unlink(controllers) == 0);
  assert(rmdir(temporary_root) == 0);
}

/** Ensure cgroup paths cannot escape their trusted hierarchy. */
static void test_cgroup_rejects_unsafe_paths(void) {
  char temporary_root[] = "/tmp/yaoci-cgroup-path.XXXXXX";
  char controllers[PATH_MAX];
  struct dp_cgroup cgroup;

  assert(mkdtemp(temporary_root) != NULL);
  assert(snprintf(controllers, sizeof(controllers), "%s/cgroup.controllers",
                  temporary_root) > 0);
  create_control_file(controllers);
  cgroup = dp_cgroup_prepare(temporary_root, "../escape");
  assert(cgroup.error == ERROR_CGROUP_CONFIG);
  cgroup = dp_cgroup_prepare(temporary_root, "/");
  assert(cgroup.error == ERROR_CGROUP_CONFIG);
  assert(unlink(controllers) == 0);
  assert(rmdir(temporary_root) == 0);
}

/** Convert OCI's systemd path into a slice and transient scope name. */
static void test_systemd_scope_identity(void) {
  struct cgroup_handle handle = prepare_cgroup((struct cgroup_settings){
      .path = "system.slice:docker:container123",
      .manager = CGROUP_MANAGER_SYSTEMD,
      .resources = {.task_limit = 7,
                    .memory_limit = 64,
                    .swap_limit = 32,
                    .cpu_weight = 59,
                    .task_limit_set = true,
                    .memory_limit_set = true,
                    .swap_limit_set = true,
                    .cpu_weight_set = true,
                    .io = {.weight = 4950, .weight_set = true}}});

  assert(handle.error == ERROR_NONE);
  assert(strcmp(handle.slice, "system.slice") == 0);
  assert(strcmp(handle.identity.unit, "docker-container123.scope") == 0);
  assert(handle.identity.path[0] == '\0');
  assert(!handle.identity.owned);
  assert(handle.resources.task_limit_set);
  assert(handle.resources.task_limit == 7);
  assert(handle.resources.memory_limit == 64);
  assert(handle.resources.swap_limit == 32);
  assert(handle.resources.cpu_weight == 59);
  assert(handle.resources.io.weight == 4950);

  handle = prepare_cgroup((struct cgroup_settings){
      .path = ":yaoci:container", .manager = CGROUP_MANAGER_SYSTEMD});
  assert(handle.error == ERROR_NONE);
  assert(strcmp(handle.slice, "system.slice") == 0);
  assert(strcmp(handle.identity.unit, "yaoci-container.scope") == 0);

  handle = prepare_cgroup((struct cgroup_settings){
      .path = "system.slice:bad/prefix:container",
      .manager = CGROUP_MANAGER_SYSTEMD});
  assert(handle.error == ERROR_CGROUP_CONFIG);

  handle = prepare_cgroup((struct cgroup_settings){
      .manager = CGROUP_MANAGER_SYSTEMD,
      .resources = {.task_limit = 1, .task_limit_set = true}});
  assert(handle.error == ERROR_CGROUP_CONFIG);

  handle = prepare_cgroup((struct cgroup_settings){
      .path = "system.slice:yaoci:container",
      .manager = CGROUP_MANAGER_SYSTEMD,
      .resources = {.task_limit = -2, .task_limit_set = true}});
  assert(handle.error == ERROR_CGROUP_CONFIG);

  handle = prepare_cgroup((struct cgroup_settings){
      .path = "system.slice:yaoci:container",
      .manager = CGROUP_MANAGER_SYSTEMD,
      .resources = {.memory_limit = -2, .memory_limit_set = true}});
  assert(handle.error == ERROR_CGROUP_CONFIG);

  handle = prepare_cgroup((struct cgroup_settings){
      .path = "system.slice:yaoci:container",
      .manager = CGROUP_MANAGER_SYSTEMD,
      .resources = {.cpu_weight = 10001, .cpu_weight_set = true}});
  assert(handle.error == ERROR_CGROUP_CONFIG);

  handle = prepare_cgroup((struct cgroup_settings){
      .path = "system.slice:yaoci:container",
      .manager = CGROUP_MANAGER_SYSTEMD,
      .resources = {.io = {.weight = 10001, .weight_set = true}}});
  assert(handle.error == ERROR_CGROUP_CONFIG);
}

/** Outcome bits a probe child reports for the devices a policy governs. */
enum device_probe {
  PROBE_NULL_READ = 1U << 0,
  PROBE_NULL_WRITE = 1U << 1,
  PROBE_NULL_BOTH = 1U << 2,
  PROBE_ZERO_READ = 1U << 3,
  PROBE_ZERO_WRITE = 1U << 4,
  PROBE_NULL_MKNOD = 1U << 5,
  PROBE_ZERO_MKNOD = 1U << 6,
};

/** Return whether opening a device with these flags succeeds. */
static bool probe_open(const char *path, int flags) {
  int descriptor = open(path, flags);

  if (descriptor < 0)
    return false;
  assert(close(descriptor) == 0);
  return true;
}

/** Return whether creating a character node is allowed, removing it again. */
static bool probe_mknod(const char *directory, unsigned minor) {
  char path[PATH_MAX];
  bool allowed;

  assert(snprintf(path, sizeof(path), "%s/node", directory) > 0);
  allowed = mknod(path, S_IFCHR | 0600, makedev(1, minor)) == 0;
  if (allowed)
    assert(unlink(path) == 0);
  return allowed;
}

/** Run the probes inside a child that already joined the policy's cgroup. */
static unsigned run_device_probes(const char *directory) {
  unsigned result = 0;

  if (probe_open("/dev/null", O_RDONLY))
    result |= PROBE_NULL_READ;
  if (probe_open("/dev/null", O_WRONLY))
    result |= PROBE_NULL_WRITE;
  if (probe_open("/dev/null", O_RDWR))
    result |= PROBE_NULL_BOTH;
  if (probe_open("/dev/zero", O_RDONLY))
    result |= PROBE_ZERO_READ;
  if (probe_open("/dev/zero", O_WRONLY))
    result |= PROBE_ZERO_WRITE;
  if (probe_mknod(directory, 3))
    result |= PROBE_NULL_MKNOD;
  if (probe_mknod(directory, 5))
    result |= PROBE_ZERO_MKNOD;
  return result;
}

/**
 * Attach the policy to a fresh real cgroup, move a child into it, and return
 * what the kernel let that child do. Only valid as real root.
 */
static unsigned probe_policy(const struct cgroup_device_policy *policy,
                             const char *directory) {
  struct cgroup_resources resources = {.devices = *policy};
  char path[64];
  struct dp_cgroup cgroup;
  int gate[2];
  pid_t child;
  int status;
  char byte = 'g';

  assert(snprintf(path, sizeof(path), "yaoci-devtest-%ld", (long)getpid()) > 0);
  cgroup = dp_cgroup_prepare("/sys/fs/cgroup", path);
  assert(cgroup.error == ERROR_NONE);
  assert(dp_cgroup_set_devices(cgroup, &resources) == ERROR_NONE);
  assert(pipe(gate) == 0);
  child = fork();
  assert(child >= 0);
  if (child == 0) {
    char wait;

    close(gate[1]);
    if (read(gate[0], &wait, 1) != 1)
      _exit(255);
    _exit((int)run_device_probes(directory));
  }
  close(gate[0]);
  assert(dp_cgroup_join(cgroup, child) == ERROR_NONE);
  assert(write(gate[1], &byte, 1) == 1);
  close(gate[1]);
  assert(waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status));
  dp_cgroup_close(cgroup);
  assert(dp_cgroup_remove("/sys/fs/cgroup", path) == ERROR_NONE);
  return (unsigned)WEXITSTATUS(status);
}

/** Build one policy rule for the kernel enforcement tests. */
static struct cgroup_device_rule device_rule(bool allow, bool all_types,
                                             bool specific, unsigned minor,
                                             unsigned access) {
  return (struct cgroup_device_rule){
      .major = 1,
      .minor = minor,
      .access = access,
      .type = all_types ? CGROUP_DEVICE_ALL : CGROUP_DEVICE_CHAR,
      .major_set = specific,
      .minor_set = specific,
      .allow = allow};
}

/** Verify the kernel enforces ordered, overlapping device rules. */
static void test_device_policy_enforcement(void) {
  const unsigned rwm =
      CGROUP_DEVICE_READ | CGROUP_DEVICE_WRITE | CGROUP_DEVICE_MKNOD;
  char directory[] = "/tmp/yaoci-devpolicy.XXXXXX";
  struct cgroup_device_policy policy;
  unsigned everything_but_null = PROBE_ZERO_READ | PROBE_ZERO_WRITE |
                                 PROBE_ZERO_MKNOD;

  if (geteuid() != 0 || !running_in_initial_user_namespace())
    return;
  assert(mkdtemp(directory) != NULL);

  /* Broad allow, then a specific deny: /dev/null is shut, /dev/zero is not. */
  policy = (struct cgroup_device_policy){
      .rules = {device_rule(false, true, false, 0, rwm),
                device_rule(true, false, false, 0, rwm),
                device_rule(false, false, true, 3, rwm)},
      .rule_count = 3};
  assert(probe_policy(&policy, directory) == everything_but_null);

  /* Per-permission: /dev/null loses write only, so read works, read+write not. */
  policy = (struct cgroup_device_policy){
      .rules = {device_rule(false, true, false, 0, rwm),
                device_rule(true, false, true, 3, rwm),
                device_rule(false, false, true, 3, CGROUP_DEVICE_WRITE)},
      .rule_count = 3};
  assert(probe_policy(&policy, directory) ==
         (PROBE_NULL_READ | PROBE_NULL_MKNOD));

  /* Overlap: a specific read rule plus a wildcard write rule are independent. */
  policy = (struct cgroup_device_policy){
      .rules = {device_rule(false, true, false, 0, rwm),
                device_rule(true, false, true, 3, CGROUP_DEVICE_READ),
                device_rule(true, false, false, 0, CGROUP_DEVICE_WRITE)},
      .rule_count = 3};
  assert(probe_policy(&policy, directory) ==
         (PROBE_NULL_READ | PROBE_NULL_WRITE | PROBE_NULL_BOTH |
          PROBE_ZERO_WRITE));

  /* Order matters: allow after deny restores only the bits it names. */
  policy = (struct cgroup_device_policy){
      .rules = {device_rule(true, false, false, 0, rwm),
                device_rule(false, false, true, 3, rwm),
                device_rule(true, false, true, 3, CGROUP_DEVICE_READ)},
      .rule_count = 3};
  assert(probe_policy(&policy, directory) ==
         (PROBE_NULL_READ | PROBE_ZERO_READ | PROBE_ZERO_WRITE |
          PROBE_ZERO_MKNOD));
  assert(rmdir(directory) == 0);
}

/** Child body for the PID-limit test: count how many forks the kernel allows. */
static int fork_until_refused(void) {
  pid_t children[8];
  int count = 0;
  int index;

  while (count < 8) {
    pid_t child = fork();

    if (child < 0)
      break;
    if (child == 0) {
      pause();
      _exit(0);
    }
    children[count++] = child;
  }
  for (index = 0; index < count; index++) {
    assert(kill(children[index], SIGKILL) == 0);
    assert(waitpid(children[index], NULL, 0) == children[index]);
  }
  return count;
}

/** Child body for the memory test: touch the number of MiB the test asks for. */
static int touch_memory(unsigned megabytes) {
  size_t size = (size_t)megabytes << 20;
  char *memory = mmap(NULL, size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  size_t offset;

  if (memory == MAP_FAILED)
    return 99;
  for (offset = 0; offset < size; offset += 4096)
    memory[offset] = 1;
  return 0;
}

/** Run a body in a fresh real cgroup with limits applied; return wait status. */
static int run_limited(const struct cgroup_resources *resources,
                       unsigned megabytes) {
  char path[64];
  struct dp_cgroup cgroup;
  int gate[2];
  pid_t child;
  int status;
  char byte = 'g';

  assert(snprintf(path, sizeof(path), "yaoci-limittest-%ld", (long)getpid()) > 0);
  cgroup = dp_cgroup_prepare("/sys/fs/cgroup", path);
  assert(cgroup.error == ERROR_NONE);
  if (resources->task_limit_set)
    assert(dp_cgroup_set_task_limit(cgroup, resources->task_limit) ==
           ERROR_NONE);
  if (resources->memory_limit_set)
    assert(dp_cgroup_set_memory(cgroup, resources) == ERROR_NONE);
  assert(pipe(gate) == 0);
  child = fork();
  assert(child >= 0);
  if (child == 0) {
    char wait;

    close(gate[1]);
    if (read(gate[0], &wait, 1) != 1)
      _exit(255);
    _exit(megabytes != 0 ? touch_memory(megabytes) : fork_until_refused());
  }
  close(gate[0]);
  assert(dp_cgroup_join(cgroup, child) == ERROR_NONE);
  assert(write(gate[1], &byte, 1) == 1);
  close(gate[1]);
  assert(waitpid(child, &status, 0) == child);
  dp_cgroup_close(cgroup);
  assert(dp_cgroup_remove("/sys/fs/cgroup", path) == ERROR_NONE);
  return status;
}

/** Verify the kernel really enforces the PID and memory limits. */
static void test_resource_limit_enforcement(void) {
  struct cgroup_resources limits = {0};
  int status;

  if (geteuid() != 0 || !running_in_initial_user_namespace())
    return;

  /* The limit counts the child itself, so a limit of 3 allows two forks. */
  limits.task_limit = 3;
  limits.task_limit_set = true;
  status = run_limited(&limits, 0);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 2);

  /* 32 MiB hard limit, no swap: 8 MiB fits, 128 MiB is OOM-killed. */
  limits = (struct cgroup_resources){0};
  limits.memory_limit = 32 << 20;
  limits.memory_limit_set = true;
  limits.swap_limit = 0;
  limits.swap_limit_set = true;
  status = run_limited(&limits, 8);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  status = run_limited(&limits, 128);
  assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

/** Rootless runs skip a cgroup they cannot create, unless limits need one. */
static void test_rootless_cgroup_is_optional(void) {
  struct cgroup_settings settings = {.path = "yaoci-rootless-test",
                                     .manager = CGROUP_MANAGER_FILESYSTEM};
  struct cgroup_handle handle;

  /* As root the cgroup can really be made, so only an ordinary user tests this. */
  if (geteuid() == 0)
    return;
  handle = prepare_cgroup(settings);
  assert(handle.error != ERROR_NONE);
  settings.rootless = true;
  handle = prepare_cgroup(settings);
  assert(handle.error == ERROR_NONE);
  assert(!handle.identity.owned && handle.identity.path[0] == '\0');
  assert(join_cgroup(&handle, getpid()) == ERROR_NONE);
  /* A memory limit cannot be honored without a cgroup, so it is refused. */
  settings.resources.memory_limit = 64 << 20;
  settings.resources.memory_limit_set = true;
  handle = prepare_cgroup(settings);
  assert(handle.error != ERROR_NONE);
}

void test_cgroup_suite(void) {
  test_filesystem_cgroup_lifecycle();
  test_cgroup_rejects_unsafe_paths();
  test_systemd_scope_identity();
  test_cgroup_signal_tree();
  test_cgroup_atomic_kill();
  test_cgroup_tree_cleanup();
  test_device_policy_enforcement();
  test_resource_limit_enforcement();
  test_rootless_cgroup_is_optional();
}
