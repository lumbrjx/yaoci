#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "logging.h"
#include "output.h"
#include "cmd_support.h"
#include "parse.h"
#include "yaoci/dp.h"
#include "state.h"
#include "yaoci/errors.h"
#include "yaoci/oci_config.h"
#include "yaoci/process.h"
#include "yaoci/runtime.h"

#include "tests.h"

static void test_version_is_available(void)
{
    const char *version = yaoci_version();

    assert(version != NULL);
    assert(strlen(version) > 0U);
}

static void test_command_parsing(void)
{
    struct command_request request;
    const char *error = NULL;
    char *create_argv[] = {"yaoci", "create", "--bundle", "bundle", "id"};
    char *start_argv[] = {"yaoci", "start", "id"};
    char *state_argv[] = {"yaoci", "state", "id"};
    char *kill_argv[] = {"yaoci", "kill", "id", "TERM"};
    char *kill_all_argv[] = {"yaoci", "kill", "--all", "id", "TERM"};
    char *kill_all_short_argv[] = {"yaoci", "kill", "id", "-a", "KILL"};
    char *delete_argv[] = {"yaoci", "delete", "--force", "id"};
    char *docker_create_argv[] = {
        "yaoci", "--root", "/run/containerd/runc/moby", "--log",
        "/run/containerd/log.json", "--log-format", "json", "create",
        "--bundle", "bundle", "--pid-file", "/run/containerd/pid", "id"};
    char *systemd_create_argv[] = {
        "yaoci", "--systemd-cgroup", "create", "id"};
    char *empty_pid_argv[] = {"yaoci", "create", "--pid-file", "", "id"};
    char *pidfd_argv[] = {
        "yaoci", "create", "--pidfd-socket", "/run/containerd/pidfd", "id"};
    char *empty_pidfd_argv[] = {
        "yaoci", "create", "--pidfd-socket", "", "id"};
    char *preserve_argv[] = {
        "yaoci", "create", "--preserve-fds", "2", "id"};
    char *invalid_preserve_argv[] = {
        "yaoci", "create", "--preserve-fds", "-1", "id"};

    assert(parse_command_line(5, create_argv, &request, &error) == 0);
    assert(request.command == COMMAND_CREATE);
    assert(strcmp(request.global.root, "/run/yaoci") == 0);
    assert(strcmp(request.options.create.bundle, "bundle") == 0);
    assert(request.options.create.pid_file == NULL);
    assert(strcmp(request.options.create.container_id, "id") == 0);

    assert(parse_command_line(4, systemd_create_argv, &request, &error) == 0);
    assert(request.global.systemd_cgroup);
    assert(request.options.create.preserve_fds == 0);

    assert(parse_command_line(5, preserve_argv, &request, &error) == 0);
    assert(request.options.create.preserve_fds == 2);
    assert(parse_command_line(5, invalid_preserve_argv, &request, &error) ==
           -1);
    assert(strcmp(error,
                  "--preserve-fds requires a non-negative descriptor count") ==
           0);

    assert(parse_command_line(5, empty_pid_argv, &request, &error) == -1);
    assert(strcmp(error, "--pid-file requires a path") == 0);

    assert(parse_command_line(5, pidfd_argv, &request, &error) == 0);
    assert(strcmp(request.options.create.pidfd_socket,
                  "/run/containerd/pidfd") == 0);
    assert(parse_command_line(5, empty_pidfd_argv, &request, &error) == -1);
    assert(strcmp(error, "--pidfd-socket requires a path") == 0);

    assert(parse_command_line(13, docker_create_argv, &request, &error) == 0);
    assert(request.command == COMMAND_CREATE);
    assert(strcmp(request.global.root, "/run/containerd/runc/moby") == 0);
    assert(strcmp(request.global.log_path, "/run/containerd/log.json") == 0);
    assert(strcmp(request.global.log_format, "json") == 0);
    assert(strcmp(request.options.create.bundle, "bundle") == 0);
    assert(strcmp(request.options.create.pid_file, "/run/containerd/pid") ==
           0);
    assert(strcmp(request.options.create.container_id, "id") == 0);

    assert(parse_command_line(3, start_argv, &request, &error) == 0);
    assert(request.command == COMMAND_START);
    assert(strcmp(request.options.start.container_id, "id") == 0);

    assert(parse_command_line(3, state_argv, &request, &error) == 0);
    assert(request.command == COMMAND_STATE);
    assert(strcmp(request.options.state.container_id, "id") == 0);

    assert(parse_command_line(4, kill_argv, &request, &error) == 0);
    assert(request.command == COMMAND_KILL);
    assert(strcmp(request.options.kill.signal, "TERM") == 0);
    assert(!request.options.kill.all);
    assert(parse_command_line(5, kill_all_argv, &request, &error) == 0);
    assert(request.options.kill.all);
    assert(strcmp(request.options.kill.container_id, "id") == 0);
    assert(parse_command_line(5, kill_all_short_argv, &request, &error) == 0);
    assert(request.options.kill.all);

    assert(parse_command_line(4, delete_argv, &request, &error) == 0);
    assert(request.command == COMMAND_DELETE);
    assert(request.options.delete.force);

    assert(parse_command_line(1, create_argv, &request, &error) == 0);
    assert(request.command == COMMAND_HELP);
}

/** Match every command ordering observed in Docker's captured calls. */
static void test_captured_docker_arguments(void)
{
    struct command_request request;
    const char *error = NULL;
    char *create[] = {"yaoci", "--yaoci-debug-log", "capture", "--root",
                      "state", "--log", "log", "--log-format", "json",
                      "--systemd-cgroup", "create", "--bundle", "bundle",
                      "--pid-file", "pid", "id"};
    char *start[] = {"yaoci", "--yaoci-debug-log", "capture", "--root",
                     "state", "--log", "log", "--log-format", "json",
                     "--systemd-cgroup", "start", "id"};
    char *state[] = {"yaoci", "--yaoci-debug-log", "capture", "--root",
                     "state", "state", "id"};
    char *kill[] = {"yaoci", "--yaoci-debug-log", "capture", "--root",
                    "state", "--log", "log", "--log-format", "json",
                    "--systemd-cgroup", "kill", "id", "15"};
    char *delete[] = {"yaoci", "--yaoci-debug-log", "capture", "--root",
                      "state", "--log", "log", "--log-format", "json",
                      "--systemd-cgroup", "delete", "id"};
    char *forced_delete[] = {"yaoci", "--yaoci-debug-log", "capture",
                             "--root", "state", "--log", "log",
                             "--log-format", "json", "delete", "--force",
                             "id"};
    char *force_after_id[] = {"yaoci", "delete", "id", "--force"};

    assert(parse_command_line(16, create, &request, &error) == 0);
    assert(request.command == COMMAND_CREATE);
    assert(request.global.systemd_cgroup);
    assert(strcmp(request.global.root, "state") == 0);
    assert(strcmp(request.options.create.bundle, "bundle") == 0);
    assert(strcmp(request.options.create.pid_file, "pid") == 0);
    assert(strcmp(request.options.create.container_id, "id") == 0);

    assert(parse_command_line(12, start, &request, &error) == 0);
    assert(request.command == COMMAND_START);
    assert(strcmp(request.options.start.container_id, "id") == 0);

    assert(parse_command_line(7, state, &request, &error) == 0);
    assert(request.command == COMMAND_STATE);
    assert(strcmp(request.options.state.container_id, "id") == 0);

    assert(parse_command_line(13, kill, &request, &error) == 0);
    assert(request.command == COMMAND_KILL);
    assert(strcmp(request.options.kill.container_id, "id") == 0);
    assert(strcmp(request.options.kill.signal, "15") == 0);

    assert(parse_command_line(12, delete, &request, &error) == 0);
    assert(request.command == COMMAND_DELETE);
    assert(!request.options.delete.force);

    assert(parse_command_line(12, forced_delete, &request, &error) == 0);
    assert(request.command == COMMAND_DELETE);
    assert(request.options.delete.force);
    assert(strcmp(request.options.delete.container_id, "id") == 0);
    assert(parse_command_line(4, force_after_id, &request, &error) == 0);
    assert(request.options.delete.force);
    assert(strcmp(request.options.delete.container_id, "id") == 0);
}

/** Reject options that currently have no operational effect. */
static void test_unsupported_options(void)
{
    struct command_request request;
    const char *error = NULL;
    char *rootless[] = {"yaoci", "--rootless", "true", "create", "id"};
    char *rootless_equals[] = {"yaoci", "--rootless=true", "create", "id"};
    char *rootless_bad[] = {"yaoci", "--rootless=maybe", "create", "id"};
    char *debug[] = {"yaoci", "--debug", "create", "id"};
    char *no_pivot[] = {"yaoci", "create", "--no-pivot", "id"};
    char *no_keyring[] = {"yaoci", "create", "--no-new-keyring", "id"};
    char *unknown_start[] = {"yaoci", "start", "--unknown", "id"};
    char *unknown_state[] = {"yaoci", "state", "--unknown", "id"};
    char *unknown_kill[] = {"yaoci", "kill", "--unknown", "id", "9"};
    char *unknown_delete[] = {"yaoci", "delete", "--unknown", "id"};

    /* --rootless takes true, false or auto, separated or with "=". */
    assert(parse_command_line(5, rootless, &request, &error) == 0);
    assert(strcmp(request.global.rootless, "true") == 0);
    assert(parse_command_line(4, rootless_equals, &request, &error) == 0);
    assert(strcmp(request.global.rootless, "true") == 0);
    assert(rootless_enabled(&request.global) == true);
    request.global.rootless = "false";
    assert(rootless_enabled(&request.global) == false);
    assert(parse_command_line(4, rootless_bad, &request, &error) == -1);
    assert(strcmp(error, "--rootless must be true, false or auto") == 0);
    assert(parse_command_line(4, debug, &request, &error) == -1);
    assert(strcmp(error, "--debug is not supported yet") == 0);
    assert(parse_command_line(4, no_pivot, &request, &error) == 0);
    assert(request.options.create.no_pivot);
    assert(parse_command_line(4, no_keyring, &request, &error) == -1);
    assert(strcmp(error, "--no-new-keyring is not supported yet") == 0);
    assert(parse_command_line(4, unknown_start, &request, &error) == -1);
    assert(parse_command_line(4, unknown_state, &request, &error) == -1);
    assert(parse_command_line(5, unknown_kill, &request, &error) == -1);
    assert(parse_command_line(4, unknown_delete, &request, &error) == -1);
}

static void test_invalid_config_is_rejected(void)
{
    oci_config *config = NULL;
    assert(load_config("/path/that/does/not/exist", &config) ==
           ERROR_BUNDLE_OPEN);
    assert(config == NULL);
}

static void test_config_is_loaded(void)
{
    char expected[PATH_MAX];
    char rootfs[PATH_MAX];
    oci_config *config = NULL;
    struct process_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    assert(strcmp(config_version(config), "1.0.2") == 0);
    assert(strcmp(config_rootfs(config), "rootfs") == 0);
    assert(validate_config(config) == ERROR_NONE);
    assert(resolve_rootfs("tests/fixtures", config, rootfs) == ERROR_NONE);
    assert(realpath("tests/fixtures/rootfs", expected) != NULL);
    assert(strcmp(rootfs, expected) == 0);
    settings = config_process(config);
    assert(strcmp(settings.arguments[0], "/bin/sh") == 0);
    assert(strcmp(settings.environment[1], "FIXTURE_VALUE=configured") == 0);
    assert(strcmp(settings.directory, "/") == 0);
    assert(settings.user.configured);
    assert(settings.user.uid == 12345);
    assert(settings.user.gid == 23456);
    assert(settings.user.group_count == 2);
    assert(settings.user.groups[0] == 34567);
    assert(settings.user.groups[1] == 45678);
    assert(!settings.terminal);

    free_config(config);
}

/** Verify a bind remount keeps the restrictions already on the source. */
static void test_bind_flag_merge(void)
{
    unsigned long locked = MS_NOSUID | MS_NODEV | MS_NOEXEC;

    /* Requesting only read-only must not clear the source's restrictions. */
    assert(dp_merge_bind_flags(MS_RDONLY, locked | MS_RELATIME) ==
           (MS_RDONLY | locked | MS_RELATIME));
    /* An explicit access-time mode replaces the source's mode. */
    assert(dp_merge_bind_flags(MS_NOATIME, MS_RELATIME) == MS_NOATIME);
    assert(dp_merge_bind_flags(MS_STRICTATIME, MS_NOATIME) ==
           MS_STRICTATIME);
    /* A source without restrictions adds nothing. */
    assert(dp_merge_bind_flags(MS_RDONLY, 0) == MS_RDONLY);
    /* A read-only source stays read-only even when not requested. */
    assert(dp_merge_bind_flags(MS_NOSUID, MS_RDONLY) ==
           (MS_NOSUID | MS_RDONLY));
}

/** Verify sysctl keys are restricted to namespaced settings and namespaces. */
static void test_sysctl_validation(void)
{
    char *ports[] = {"net.ipv4.ip_unprivileged_port_start"};
    char *zero[] = {"0"};
    char *mqueue[] = {"fs.mqueue.msg_max"};
    char *kernel[] = {"kernel.shmmax"};
    char *escape[] = {"net..ipv4"};
    char *traversal[] = {"net.ipv4/../../x"};
    char *host[] = {"vm.swappiness"};
    unsigned all = DP_NAMESPACE_MOUNT | DP_NAMESPACE_NETWORK | DP_NAMESPACE_IPC;

    assert(dp_validate_sysctls(NULL, NULL, 0, 0) == ERROR_NONE);
    assert(dp_validate_sysctls(ports, zero, 1, all) == ERROR_NONE);
    assert(dp_validate_sysctls(mqueue, zero, 1, all) == ERROR_NONE);
    assert(dp_validate_sysctls(kernel, zero, 1, all) == ERROR_NONE);
    assert(dp_validate_sysctls(ports, zero, 1, all & ~DP_NAMESPACE_NETWORK) ==
           ERROR_SYSCTL_CONFIG);
    assert(dp_validate_sysctls(kernel, zero, 1, all & ~DP_NAMESPACE_IPC) ==
           ERROR_SYSCTL_CONFIG);
    assert(dp_validate_sysctls(ports, zero, 1, all & ~DP_NAMESPACE_MOUNT) ==
           ERROR_SYSCTL_CONFIG);
    assert(dp_validate_sysctls(escape, zero, 1, all) == ERROR_SYSCTL_CONFIG);
    assert(dp_validate_sysctls(traversal, zero, 1, all) ==
           ERROR_SYSCTL_CONFIG);
    assert(dp_validate_sysctls(host, zero, 1, all) == ERROR_SYSCTL_CONFIG);
    assert(dp_validate_sysctls(NULL, NULL, 1, all) == ERROR_SYSCTL_CONFIG);
}

/** Verify scheduler, I/O priority, and umask settings are range checked. */
static void test_scheduling_validation(void)
{
    char *reset[] = {"SCHED_FLAG_RESET_ON_FORK"};
    char *unknown[] = {"SCHED_FLAG_UTIL_CLAMP_MIN"};
    struct scheduler_settings other = {.policy = "SCHED_OTHER", .nice = 5,
                                       .nice_present = true,
                                       .configured = true};
    struct scheduler_settings fifo = {.policy = "SCHED_FIFO", .priority = 10,
                                      .configured = true};
    struct scheduler_settings deadline = {.policy = "SCHED_DEADLINE",
                                          .runtime = 10, .deadline = 20,
                                          .period = 30, .configured = true};
    struct scheduler_settings bad;
    struct io_priority_settings best = {.class_name = "IOPRIO_CLASS_BE",
                                        .priority = 3, .configured = true};
    struct io_priority_settings bad_io;

    assert(dp_validate_scheduler(NULL) == ERROR_NONE);
    assert(dp_validate_scheduler(&(struct scheduler_settings){0}) ==
           ERROR_NONE);
    assert(dp_validate_scheduler(&other) == ERROR_NONE);
    assert(dp_validate_scheduler(&fifo) == ERROR_NONE);
    assert(dp_validate_scheduler(&deadline) == ERROR_NONE);
    bad = other;
    bad.flags = reset;
    bad.flag_count = 1;
    assert(dp_validate_scheduler(&bad) == ERROR_NONE);
    bad.flags = unknown;
    assert(dp_validate_scheduler(&bad) == ERROR_PROCESS_SCHEDULER_CONFIG);
    bad = other;
    bad.policy = "SCHED_NOPE";
    assert(dp_validate_scheduler(&bad) == ERROR_PROCESS_SCHEDULER_CONFIG);
    bad = other;
    bad.nice = 20;
    assert(dp_validate_scheduler(&bad) == ERROR_PROCESS_SCHEDULER_CONFIG);
    /* Real-time policies need a priority; others must not have one. */
    bad = fifo;
    bad.priority = 0;
    assert(dp_validate_scheduler(&bad) == ERROR_PROCESS_SCHEDULER_CONFIG);
    bad.priority = 100;
    assert(dp_validate_scheduler(&bad) == ERROR_PROCESS_SCHEDULER_CONFIG);
    bad = other;
    bad.priority = 1;
    assert(dp_validate_scheduler(&bad) == ERROR_PROCESS_SCHEDULER_CONFIG);
    /* Deadline parameters must satisfy runtime <= deadline <= period. */
    bad = deadline;
    bad.runtime = 25;
    assert(dp_validate_scheduler(&bad) == ERROR_PROCESS_SCHEDULER_CONFIG);
    bad = other;
    bad.runtime = 1;
    assert(dp_validate_scheduler(&bad) == ERROR_PROCESS_SCHEDULER_CONFIG);

    assert(dp_validate_io_priority(NULL) == ERROR_NONE);
    assert(dp_validate_io_priority(&best) == ERROR_NONE);
    bad_io = best;
    bad_io.priority = 8;
    assert(dp_validate_io_priority(&bad_io) == ERROR_PROCESS_IOPRIO_CONFIG);
    bad_io = best;
    bad_io.class_name = "IOPRIO_CLASS_NONE";
    assert(dp_validate_io_priority(&bad_io) == ERROR_PROCESS_IOPRIO_CONFIG);

    assert(dp_validate_umask(0) == ERROR_NONE);
    assert(dp_validate_umask(0777) == ERROR_NONE);
    assert(dp_validate_umask(01000) == ERROR_PROCESS_UMASK_CONFIG);
}

/** Verify namespace joins accept only real namespace files of the right type. */
static void test_namespace_join_validation(void)
{
    struct namespace_join net = {DP_NAMESPACE_NETWORK, "/proc/self/ns/net"};
    struct namespace_join as_uts = {DP_NAMESPACE_UTS, "/proc/self/ns/net"};
    struct namespace_join regular = {DP_NAMESPACE_NETWORK, "/etc/passwd"};
    struct namespace_join missing = {DP_NAMESPACE_NETWORK,
                                     "/proc/self/ns/absent"};
    struct namespace_join relative = {DP_NAMESPACE_NETWORK, "ns/net"};
    struct namespace_join mount = {DP_NAMESPACE_MOUNT, "/proc/self/ns/mnt"};
    struct namespace_join duplicate[] = {net, net};
    struct namespace_join both[] = {
        net, {DP_NAMESPACE_IPC, "/proc/self/ns/ipc"}};

    assert(dp_validate_namespace_joins(NULL, 0, 0) == ERROR_NONE);
    assert(dp_validate_namespace_joins(&net, 1, 0) == ERROR_NONE);
    assert(dp_validate_namespace_joins(both, 2, 0) == ERROR_NONE);
    /* A namespace file of a different kind than declared is refused. */
    assert(dp_validate_namespace_joins(&as_uts, 1, 0) ==
           ERROR_NAMESPACE_CONFIG);
    assert(dp_validate_namespace_joins(&regular, 1, 0) ==
           ERROR_NAMESPACE_CONFIG);
    assert(dp_validate_namespace_joins(&missing, 1, 0) ==
           ERROR_NAMESPACE_CONFIG);
    assert(dp_validate_namespace_joins(&relative, 1, 0) ==
           ERROR_NAMESPACE_CONFIG);
    /* Mount namespaces cannot be joined yet. */
    assert(dp_validate_namespace_joins(&mount, 1, 0) ==
           ERROR_NAMESPACE_CONFIG);
    assert(dp_validate_namespace_joins(duplicate, 2, 0) ==
           ERROR_NAMESPACE_CONFIG);
    /* A kind cannot be both created and joined. */
    assert(dp_validate_namespace_joins(&net, 1, DP_NAMESPACE_NETWORK) ==
           ERROR_NAMESPACE_CONFIG);
    assert(dp_validate_namespace_joins(NULL, 1, 0) == ERROR_NAMESPACE_CONFIG);
}

/** Verify config maps namespace paths to joins and plain entries to creation. */
static void test_namespace_join_config(void)
{
    oci_config *config = NULL;
    runtime_spec_schema_defs_linux_namespace_reference mnt = {.type = "mount"};
    runtime_spec_schema_defs_linux_namespace_reference net = {
        .type = "network", .path = "/proc/self/ns/net"};
    runtime_spec_schema_defs_linux_namespace_reference again = {
        .type = "network"};
    runtime_spec_schema_defs_linux_namespace_reference *entries[] = {&mnt,
                                                                      &net};
    runtime_spec_schema_defs_linux_namespace_reference *twice[] = {&net,
                                                                    &again};
    runtime_spec_schema_config_linux linux_config = {
        .namespaces = entries, .namespaces_len = 2};
    runtime_spec_schema_config_linux *original_linux;
    struct process_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    original_linux = config->linux;
    config->linux = &linux_config;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.namespaces == DP_NAMESPACE_MOUNT);
    assert(settings.join_count == 1);
    assert(settings.joins[0].kind == DP_NAMESPACE_NETWORK);
    assert(strcmp(settings.joins[0].path, "/proc/self/ns/net") == 0);
    /* The same kind listed twice is ambiguous and refused. */
    linux_config.namespaces = twice;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->linux = original_linux;
    free_config(config);
}

/** User namespaces need valid, root-mapping, non-overlapping ID maps. */
static void test_user_namespace_config(void)
{
    oci_config *config = NULL;
    runtime_spec_schema_defs_linux_namespace_reference user_ns = {
        .type = "user"};
    runtime_spec_schema_defs_linux_namespace_reference mnt = {.type = "mount"};
    runtime_spec_schema_defs_linux_namespace_reference *with_user[] = {&user_ns};
    runtime_spec_schema_defs_linux_namespace_reference *without_user[] = {&mnt};
    runtime_spec_schema_defs_id_mapping root_map = {
        .container_id = 0, .host_id = 100000, .size = 65536};
    runtime_spec_schema_defs_id_mapping offset_map = {
        .container_id = 1, .host_id = 200000, .size = 5};
    runtime_spec_schema_defs_id_mapping overlap_map = {
        .container_id = 100, .host_id = 300000, .size = 5};
    runtime_spec_schema_defs_id_mapping huge_map = {
        .container_id = 0, .host_id = 0xFFFFFFF0u, .size = 100};
    runtime_spec_schema_defs_id_mapping *good[] = {&root_map};
    runtime_spec_schema_defs_id_mapping *no_root[] = {&offset_map};
    runtime_spec_schema_defs_id_mapping *overlapping[] = {&root_map,
                                                          &overlap_map};
    runtime_spec_schema_defs_id_mapping *overflowing[] = {&huge_map};
    runtime_spec_schema_config_linux linux_config = {
        .namespaces = with_user, .namespaces_len = 1,
        .uid_mappings = good, .uid_mappings_len = 1,
        .gid_mappings = good, .gid_mappings_len = 1};
    runtime_spec_schema_config_linux *original_linux;
    runtime_spec_schema_config_schema_process_user user = {0};
    runtime_spec_schema_config_schema_process_user *original_user;
    struct process_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    original_linux = config->linux;
    original_user = config->process->user;
    config->linux = &linux_config;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.namespaces == DP_NAMESPACE_USER);
    assert(settings.uid_map_count == 1 && settings.gid_map_count == 1);
    assert(settings.uid_maps[0].container == 0);
    assert(settings.uid_maps[0].host == 100000);
    assert(settings.gid_maps[0].size == 65536);

    /* The process identity must be mapped, including supplementary groups. */
    config->process->user = &user;
    user.uid = 1000;
    user.gid = 1000;
    assert(validate_config(config) == ERROR_NONE);
    user.uid = 70000;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    user.uid = 1000;
    user.gid = 70000;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->process->user = original_user;

    /* Mappings must map root, not overlap, and fit in 32 bits. */
    linux_config.uid_mappings = no_root;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.uid_mappings = overlapping;
    linux_config.uid_mappings_len = 2;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.uid_mappings = overflowing;
    linux_config.uid_mappings_len = 1;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.uid_mappings = good;
    assert(validate_config(config) == ERROR_NONE);

    /* A user namespace needs both maps, and maps need a user namespace. */
    linux_config.gid_mappings_len = 0;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.gid_mappings_len = 1;
    linux_config.namespaces = without_user;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.uid_mappings_len = 0;
    linux_config.gid_mappings_len = 0;
    assert(validate_config(config) == ERROR_NONE);
    config->linux = original_linux;
    free_config(config);
}

/** Reject recognized OCI settings until their behavior is implemented. */
static void test_unsupported_config_settings(void)
{
    runtime_spec_schema_defs_hook hook = {.path = "/hook"};
    runtime_spec_schema_defs_hook *hooks[] = {&hook};
    runtime_spec_schema_config_schema_hooks lifecycle = {
        .prestart = hooks, .prestart_len = 1};
    runtime_spec_schema_defs_linux_namespace_reference namespace = {
        .type = "mount", .path = "/proc/1/ns/mnt"};
    runtime_spec_schema_defs_linux_namespace_reference *namespaces[] = {
        &namespace};
    runtime_spec_schema_defs_id_mapping mapping = {0};
    runtime_spec_schema_defs_id_mapping *mappings[] = {&mapping};
    runtime_spec_schema_defs_mount mount = {
        .source = "tmpfs", .destination = "/mapped", .type = "tmpfs",
        .uid_mappings = mappings, .uid_mappings_len = 1};
    runtime_spec_schema_defs_mount *mounts[] = {&mount};
    runtime_spec_schema_config_linux_net_devices net_devices = {.len = 1};
    json_map_string_string unified = {.len = 1};
    runtime_spec_schema_config_linux_resources_network network = {0};
    runtime_spec_schema_config_linux_resources_rdma rdma = {.len = 1};
    runtime_spec_schema_config_linux_resources resources = {0};
    runtime_spec_schema_config_linux linux_config = {
        .namespaces = namespaces, .namespaces_len = 1};
    runtime_spec_schema_config_schema_hooks *original_hooks;
    runtime_spec_schema_config_linux *original_linux;
    oci_config *config = NULL;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    original_hooks = config->hooks;
    original_linux = config->linux;

    config->root->readonly = true;
    config->root->readonly_present = 1;
    assert(validate_config(config) == ERROR_NONE);
    assert(config_process(config).root_readonly);
    config->root->readonly = false;
    config->root->readonly_present = 0;
    assert(!config_process(config).root_readonly);

    /* Hooks are supported now: valid ones pass and are normalized. */
    config->hooks = &lifecycle;
    assert(validate_config(config) == ERROR_NONE);
    assert(config_process(config).hooks.stages[HOOK_PRESTART].count == 1);
    assert(strcmp(config_process(config)
                      .hooks.stages[HOOK_PRESTART].hooks[0].path,
                  "/hook") == 0);
    assert(config_process(config).hooks.stages[HOOK_POSTSTOP].count == 0);
    hook.path = "relative/hook";
    assert(validate_config(config) == ERROR_HOOK_CONFIG);
    hook.path = "/hook";
    hook.timeout_present = 1;
    hook.timeout = 0;
    assert(validate_config(config) == ERROR_HOOK_CONFIG);
    hook.timeout_present = 0;
    {
        char *bad_env[] = {"NOEQUALS", NULL};

        hook.env = bad_env;
        hook.env_len = 1;
        assert(validate_config(config) == ERROR_HOOK_CONFIG);
        hook.env = NULL;
        hook.env_len = 0;
    }
    config->hooks = original_hooks;
    config->domainname = "example.test";
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->domainname = NULL;
    config->process->command_line = "unsupported";
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->process->command_line = NULL;
    config->process->console_size =
        &(runtime_spec_schema_config_schema_process_console_size){0};
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->process->console_size = NULL;
    config->process->apparmor_profile = "profile";
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->process->apparmor_profile = NULL;
    config->process->selinux_label = "label";
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->process->selinux_label = NULL;
    config->process->user->umask_present = 1;
    config->process->user->umask = 022;
    assert(validate_config(config) == ERROR_NONE);
    assert(config_process(config).umask_configured &&
           config_process(config).umask_value == 022);
    config->process->user->umask = 01000;
    assert(validate_config(config) == ERROR_PROCESS_UMASK_CONFIG);
    config->process->user->umask = 0;
    config->process->user->umask_present = 0;
    assert(!config_process(config).umask_configured);
    config->process->user->username = "user";
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->process->user->username = NULL;
    /* A scheduler or I/O priority with no policy or class is invalid. */
    config->process->scheduler =
        &(runtime_spec_schema_config_schema_process_scheduler){0};
    assert(validate_config(config) == ERROR_PROCESS_SCHEDULER_CONFIG);
    config->process->scheduler = NULL;
    config->process->io_priority =
        &(runtime_spec_schema_config_schema_process_io_priority){0};
    assert(validate_config(config) == ERROR_PROCESS_IOPRIO_CONFIG);
    config->process->io_priority = NULL;
    config->process->exec_cpu_affinity =
        &(runtime_spec_schema_config_schema_process_exec_cpu_affinity){0};
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->process->exec_cpu_affinity = NULL;

    config->mounts = mounts;
    config->mounts_len = 1;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    config->mounts = NULL;
    config->mounts_len = 0;

    config->linux = &linux_config;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    namespace.path = NULL;
    namespace.type = "unknown";
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    namespace.type = "network";
    namespaces[0] = NULL;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    namespaces[0] = &namespace;
    linux_config.net_devices = &net_devices;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.net_devices = NULL;
    linux_config.uid_mappings = mappings;
    linux_config.uid_mappings_len = 1;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.uid_mappings = NULL;
    linux_config.uid_mappings_len = 0;
    linux_config.gid_mappings = mappings;
    linux_config.gid_mappings_len = 1;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.gid_mappings = NULL;
    linux_config.gid_mappings_len = 0;
    linux_config.rootfs_propagation = "rshared";
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.rootfs_propagation = NULL;
    linux_config.resources = &resources;
    resources.unified = &unified;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    resources.unified = NULL;
    resources.hugepage_limits_len = 1;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    resources.hugepage_limits_len = 0;
    resources.network = &network;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    resources.network = NULL;
    resources.rdma = &rdma;
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    resources.rdma = NULL;
    linux_config.resources = NULL;
    linux_config.mount_label = "label";
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.mount_label = NULL;
    linux_config.intel_rdt = &(runtime_spec_schema_config_linux_intel_rdt){0};
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.intel_rdt = NULL;
    linux_config.memory_policy =
        &(runtime_spec_schema_config_linux_memory_policy){0};
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.memory_policy = NULL;
    linux_config.personality = &(runtime_spec_schema_defs_linux_personality){0};
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.personality = NULL;
    linux_config.time_offsets =
        &(runtime_spec_schema_config_linux_time_offsets){0};
    assert(validate_config(config) == ERROR_UNSUPPORTED_OCI_CONFIG);
    linux_config.time_offsets = NULL;
    assert(validate_config(config) == ERROR_NONE);

    config->linux = original_linux;
    config->hooks = original_hooks;
    free_config(config);
}

/** Validate and borrow the process OOM-killer score adjustment. */
static void test_oom_score_adjustment_config(void)
{
    oci_config *config = NULL;
    struct process_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->process->oom_score_adj_present = 1;
    config->process->oom_score_adj = 0;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.oom_score_adj_configured);
    assert(settings.oom_score_adj == 0);
    config->process->oom_score_adj = -1000;
    assert(validate_config(config) == ERROR_NONE);
    config->process->oom_score_adj = 1000;
    assert(validate_config(config) == ERROR_NONE);
    config->process->oom_score_adj = 1001;
    assert(validate_config(config) == ERROR_PROCESS_OOM_SCORE_CONFIG);
    config->process->oom_score_adj = -1001;
    assert(validate_config(config) == ERROR_PROCESS_OOM_SCORE_CONFIG);
    assert(dp_validate_oom_score_adj(-1000) == ERROR_NONE);
    assert(dp_validate_oom_score_adj(1000) == ERROR_NONE);
    assert(dp_validate_oom_score_adj(1001) ==
           ERROR_PROCESS_OOM_SCORE_CONFIG);
    free_config(config);
}

/** Exercise the procfs OOM adjustment write without changing the test runner. */
static void test_oom_score_adjustment_data_plane(void)
{
    pid_t child = fork();
    int status;

    assert(child != -1);
    if (child == 0) {
        FILE *stream = fopen("/proc/self/oom_score_adj", "r");
        int adjustment;
        int observed;

        assert(stream != NULL);
        assert(fscanf(stream, "%d", &adjustment) == 1);
        assert(fclose(stream) == 0);
        assert(dp_set_oom_score_adj(adjustment) == ERROR_NONE);
        stream = fopen("/proc/self/oom_score_adj", "r");
        assert(stream != NULL);
        assert(fscanf(stream, "%d", &observed) == 1);
        assert(fclose(stream) == 0);
        assert(observed == adjustment);
        assert(dp_set_oom_score_adj(1001) ==
               ERROR_PROCESS_OOM_SCORE_CONFIG);
        _exit(0);
    }
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/** Borrow hostname configuration only when an isolated UTS namespace exists. */
static void test_hostname_config(void)
{
    runtime_spec_schema_defs_linux_namespace_reference uts = {.type = "uts"};
    runtime_spec_schema_defs_linux_namespace_reference *namespaces[] = {&uts};
    runtime_spec_schema_config_linux linux_config = {
        .namespaces = namespaces, .namespaces_len = 1};
    char too_long[HOST_NAME_MAX + 2];
    oci_config *config = NULL;
    struct process_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->hostname = "yaoci-test";
    assert(validate_config(config) == ERROR_HOSTNAME_CONFIG);
    config->linux = &linux_config;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.hostname == config->hostname);
    assert(settings.namespaces & DP_NAMESPACE_UTS);
    memset(too_long, 'x', sizeof(too_long) - 1);
    too_long[sizeof(too_long) - 1] = '\0';
    config->hostname = too_long;
    assert(validate_config(config) == ERROR_HOSTNAME_CONFIG);
    config->hostname = NULL;
    config->linux = NULL;
    free_config(config);
}

static void test_mount_config_is_borrowed(void)
{
    char *options[] = {"nosuid", "size=4096"};
    runtime_spec_schema_defs_mount mount = {
        .source = "tmpfs",
        .destination = "/scratch",
        .options = options,
        .options_len = 2,
        .type = "tmpfs"};
    runtime_spec_schema_defs_mount *mounts[] = {&mount};
    oci_config *config = NULL;
    struct process_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->mounts = mounts;
    config->mounts_len = 1;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.mount_count == 1);
    assert(strcmp(settings.mounts[0].source, "tmpfs") == 0);
    assert(strcmp(settings.mounts[0].destination, "/scratch") == 0);
    assert(strcmp(settings.mounts[0].filesystem, "tmpfs") == 0);
    assert(settings.mounts[0].options == options);
    mount.destination = "relative";
    assert(validate_config(config) == ERROR_MOUNT_CONFIG);
    config->mounts = NULL;
    config->mounts_len = 0;
    free_config(config);
}

/** Validate resource limits and borrow privilege settings from the config. */
static void test_process_limit_config(void)
{
    runtime_spec_schema_config_schema_process_rlimits_element limit = {
        .type = "RLIMIT_NOFILE", .soft = 64, .hard = 128,
        .soft_present = 1, .hard_present = 1};
    runtime_spec_schema_config_schema_process_rlimits_element *limits[] = {
        &limit, &limit};
    oci_config *config = NULL;
    struct process_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->process->rlimits = limits;
    config->process->rlimits_len = 1;
    config->process->no_new_privileges = true;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.limit_count == 1);
    assert(strcmp(settings.limits[0].name, "RLIMIT_NOFILE") == 0);
    assert(settings.limits[0].soft == 64);
    assert(settings.limits[0].hard == 128);
    assert(settings.no_new_privileges);
    limit.soft = 129;
    assert(validate_config(config) == ERROR_PROCESS_LIMIT_CONFIG);
    limit.soft = 64;
    limit.type = "RLIMIT_NOT_REAL";
    assert(validate_config(config) == ERROR_PROCESS_LIMIT_CONFIG);
    limit.type = "RLIMIT_NOFILE";
    config->process->rlimits_len = 2;
    assert(validate_config(config) == ERROR_PROCESS_LIMIT_CONFIG);
    config->process->rlimits = NULL;
    config->process->rlimits_len = 0;
    free_config(config);
}

/** Exercise limit and privilege installation without requiring root. */
static void test_process_limit_data_plane(void)
{
    struct process_limit limit = {"RLIMIT_NOFILE", 64, 128};
    struct rlimit observed;
    pid_t child = fork();
    int status;

    assert(child != -1);
    if (child == 0) {
        assert(dp_set_limits(&limit, 1) == ERROR_NONE);
        assert(getrlimit(RLIMIT_NOFILE, &observed) == 0);
        assert(observed.rlim_cur == 64 && observed.rlim_max == 128);
        assert(dp_set_no_new_privileges(true) == ERROR_NONE);
        assert(prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1);
        _exit(0);
    }
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/** Validate and borrow each configured capability set without kernel calls. */
static void test_capability_config(void)
{
    char *names[] = {"CAP_NET_BIND_SERVICE"};
    char *unknown[] = {"CAP_NOT_REAL"};
    runtime_spec_schema_config_schema_process_capabilities source = {
        .bounding = names, .bounding_len = 1,
        .permitted = names, .permitted_len = 1,
        .effective = names, .effective_len = 1,
        .inheritable = names, .inheritable_len = 1,
        .ambient = names, .ambient_len = 1};
    oci_config *config = NULL;
    struct process_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->process->capabilities = &source;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.capabilities.configured);
    assert(settings.capabilities.bounding.names == names);
    assert(settings.capabilities.permitted.names == names);
    assert(settings.capabilities.effective.names == names);
    assert(settings.capabilities.inheritable.names == names);
    assert(settings.capabilities.ambient.names == names);
    source.permitted = NULL;
    source.permitted_len = 0;
    assert(validate_config(config) == ERROR_PROCESS_CAPABILITIES_CONFIG);
    source.permitted = names;
    source.permitted_len = 1;
    source.ambient = unknown;
    assert(validate_config(config) == ERROR_PROCESS_CAPABILITIES_CONFIG);
    source.ambient = names;
    config->process->capabilities = NULL;
    free_config(config);
}

/** Translate a valid seccomp profile and reject unsupported policies. */
static void test_seccomp_config(void)
{
    char *names[] = {"getpgid"};
    runtime_spec_schema_defs_linux_syscall_arg argument = {
        .index = 0,
        .value = 0,
        .op = "SCMP_CMP_EQ",
        .index_present = 1,
        .value_present = 1};
    runtime_spec_schema_defs_linux_syscall_arg *arguments[] = {&argument};
    runtime_spec_schema_defs_linux_syscall rule = {
        .names = names,
        .names_len = 1,
        .action = "SCMP_ACT_ERRNO",
        .errno_ret = EACCES,
        .args = arguments,
        .args_len = 1,
        .errno_ret_present = 1};
    runtime_spec_schema_defs_linux_syscall *rules[] = {&rule};
    runtime_spec_schema_config_linux_seccomp profile = {
        .default_action = "SCMP_ACT_ALLOW",
        .syscalls = rules,
        .syscalls_len = 1};
    runtime_spec_schema_config_linux linux_config = {.seccomp = &profile};
    runtime_spec_schema_config_linux *original_linux;
    struct process_settings settings;
    oci_config *config = NULL;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    original_linux = config->linux;
    config->linux = &linux_config;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.seccomp.configured);
    assert(strcmp(settings.seccomp.default_action, "SCMP_ACT_ALLOW") == 0);
    assert(settings.seccomp.rule_count == 1);
    assert(settings.seccomp.rules[0].names == names);
    assert(settings.seccomp.rules[0].argument_count == 1);
    assert(settings.seccomp.rules[0].arguments[0].index_present);
    assert(settings.seccomp.rules[0].arguments[0].value_present);
    argument.value_present = 0;
    assert(validate_config(config) == ERROR_SECCOMP_CONFIG);
    argument.value_present = 1;
    rule.action = "SCMP_ACT_NOTIFY";
    assert(validate_config(config) == ERROR_SECCOMP_CONFIG);
    rule.action = "SCMP_ACT_ERRNO";
    names[0] = "not_a_real_syscall";
    assert(validate_config(config) == ERROR_SECCOMP_CONFIG);
    config->linux = original_linux;
    free_config(config);
}

/** Install argument-aware seccomp rules in an isolated child process. */
static void test_seccomp_data_plane(void)
{
    char *parent_names[] = {"getppid"};
    char *group_names[] = {"getpgid"};
    struct seccomp_settings settings = {
        .default_action = "SCMP_ACT_ALLOW",
        .rules = {
            {.names = parent_names,
             .name_count = 1,
             .action = "SCMP_ACT_ERRNO",
             .errno_value = ENOSYS,
             .errno_present = true},
            {.names = group_names,
             .name_count = 1,
             .action = "SCMP_ACT_ERRNO",
             .errno_value = EACCES,
             .errno_present = true,
             .arguments = {{.operation = "SCMP_CMP_EQ",
                            .index = 0,
                            .value = 0,
                            .index_present = true,
                            .value_present = true}},
             .argument_count = 1}},
        .rule_count = 2,
        .configured = true};
    pid_t child = fork();
    int status;

    assert(child != -1);
    if (child == 0) {
        pid_t self = getpid();

        assert(dp_apply_seccomp(&settings) == ERROR_NONE);
        errno = 0;
        assert(syscall(SYS_getppid) == -1 && errno == ENOSYS);
        errno = 0;
        assert(syscall(SYS_getpgid, 0) == -1 && errno == EACCES);
        assert(syscall(SYS_getpgid, self) >= 0);
        _exit(0);
    }
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/** Borrow valid OCI path rules and reject paths outside the rootfs. */
static void test_path_rule_config(void)
{
    runtime_spec_schema_config_linux linux_config = {0};
    char *masked[] = {"/proc/kcore"};
    char *readonly[] = {"/proc/sys"};
    oci_config *config = NULL;
    struct process_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->linux = &linux_config;
    linux_config.masked_paths = masked;
    linux_config.masked_paths_len = 1;
    linux_config.readonly_paths = readonly;
    linux_config.readonly_paths_len = 1;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.masked_paths == masked);
    assert(settings.masked_path_count == 1);
    assert(settings.readonly_paths == readonly);
    assert(settings.readonly_path_count == 1);
    masked[0] = "/proc/../outside";
    assert(validate_config(config) == ERROR_MOUNT_CONFIG);
    masked[0] = "relative";
    assert(validate_config(config) == ERROR_MOUNT_CONFIG);
    masked[0] = "/proc/kcore";
    readonly[0] = "/proc//sys";
    assert(validate_config(config) == ERROR_MOUNT_CONFIG);
    config->linux = NULL;
    free_config(config);
}

/** Normalize configured device nodes and reject unsafe identities and paths. */
static void test_device_node_config(void)
{
    runtime_spec_schema_defs_linux_namespace_reference mount_namespace = {
        .type = "mount"};
    runtime_spec_schema_defs_linux_namespace_reference *namespaces[] = {
        &mount_namespace};
    runtime_spec_schema_defs_linux_device character = {
        .type = "c",
        .path = "/dev/example",
        .file_mode = 0600,
        .major = 1,
        .minor = 3,
        .uid = 12,
        .gid = 34,
        .file_mode_present = 1,
        .major_present = 1,
        .minor_present = 1,
        .uid_present = 1,
        .gid_present = 1};
    runtime_spec_schema_defs_linux_device fifo = {
        .type = "p", .path = "/run/example.pipe"};
    runtime_spec_schema_defs_linux_device *devices[] = {&character, &fifo};
    runtime_spec_schema_config_linux linux_config = {
        .namespaces = namespaces,
        .namespaces_len = 1,
        .devices = devices,
        .devices_len = 2};
    struct process_settings settings;
    oci_config *config = NULL;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->linux = &linux_config;
    assert(validate_config(config) == ERROR_NONE);
    settings = config_process(config);
    assert(settings.device_count == 2);
    assert(settings.devices[0].type == DEVICE_NODE_CHAR);
    assert(strcmp(settings.devices[0].path, "/dev/example") == 0);
    assert(settings.devices[0].major == 1);
    assert(settings.devices[0].minor == 3);
    assert(settings.devices[0].mode == 0600);
    assert(settings.devices[0].uid == 12);
    assert(settings.devices[0].gid == 34);
    assert(settings.devices[1].type == DEVICE_NODE_FIFO);
    assert(settings.devices[1].mode == 0666);
    character.path = "/dev/../escape";
    assert(validate_config(config) == ERROR_DEVICE_CONFIG);
    character.path = "/dev/example";
    character.type = "x";
    assert(validate_config(config) == ERROR_DEVICE_CONFIG);
    character.type = "c";
    character.major_present = 0;
    assert(validate_config(config) == ERROR_DEVICE_CONFIG);
    character.major_present = 1;
    fifo.path = character.path;
    assert(validate_config(config) == ERROR_DEVICE_CONFIG);
    fifo.path = "/run/example.pipe";
    linux_config.namespaces_len = 0;
    assert(validate_config(config) == ERROR_DEVICE_CONFIG);
    config->linux = NULL;
    free_config(config);
}

static void test_cgroup_config_is_borrowed_and_validated(void)
{
    runtime_spec_schema_config_linux_resources_pids pids = {
        .limit = 0, .limit_present = 1};
    runtime_spec_schema_config_linux_resources resources = {.pids = &pids};
    runtime_spec_schema_config_linux linux_config = {
        .cgroups_path = "system.slice:docker:fixture",
        .resources = &resources};
    oci_config *config = NULL;
    struct cgroup_settings settings;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->linux = &linux_config;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_FILESYSTEM) ==
           ERROR_NONE);
    settings = config_cgroup(config, CGROUP_MANAGER_FILESYSTEM);
    assert(settings.manager == CGROUP_MANAGER_FILESYSTEM);
    assert(settings.path == linux_config.cgroups_path);
    assert(settings.resources.task_limit_set);
    assert(settings.resources.task_limit == 0);
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_NONE);
    settings = config_cgroup(config, CGROUP_MANAGER_SYSTEMD);
    assert(settings.manager == CGROUP_MANAGER_SYSTEMD);
    assert(settings.path == linux_config.cgroups_path);
    assert(settings.resources.task_limit_set);
    pids.limit = -1;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_NONE);
    assert(config_cgroup(config, CGROUP_MANAGER_SYSTEMD)
               .resources.task_limit == -1);
    pids.limit = -2;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    pids.limit = 0;
    pids.limit_present = 0;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    pids.limit_present = 1;
    linux_config.cgroups_path = "system.slice/docker/fixture";
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    linux_config.cgroups_path = "";
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    linux_config.resources = NULL;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) == ERROR_NONE);
    assert(config_cgroup(config, CGROUP_MANAGER_SYSTEMD).path == NULL);
    config->linux = NULL;
    free_config(config);
}

/** Translate OCI memory-plus-swap values into cgroup-v2 limits. */
static void test_cgroup_memory_config(void)
{
    runtime_spec_schema_config_linux_resources_memory memory = {
        .limit = 64,
        .reservation = 32,
        .swap = 96,
        .limit_present = 1,
        .reservation_present = 1,
        .swap_present = 1};
    runtime_spec_schema_config_linux_resources resources = {
        .memory = &memory};
    runtime_spec_schema_config_linux linux_config = {
        .cgroups_path = "system.slice:docker:memory",
        .resources = &resources};
    struct cgroup_settings settings;
    oci_config *config = NULL;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->linux = &linux_config;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_NONE);
    settings = config_cgroup(config, CGROUP_MANAGER_SYSTEMD);
    assert(settings.resources.memory_limit_set);
    assert(settings.resources.memory_limit == 64);
    assert(settings.resources.memory_reservation_set);
    assert(settings.resources.memory_reservation == 32);
    assert(settings.resources.swap_limit_set);
    assert(settings.resources.swap_limit == 32);
    memory.swap = 63;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    memory.swap = -1;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_NONE);
    assert(config_cgroup(config, CGROUP_MANAGER_SYSTEMD)
               .resources.swap_limit == -1);
    memory.swap = 96;
    memory.limit_present = 0;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    memory.limit_present = 1;
    memory.swappiness_present = 1;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    memory.swappiness_present = 0;
    linux_config.cgroups_path = "";
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    config->linux = NULL;
    free_config(config);
}

/** Normalize OCI CPU controls and reject unsupported or invalid values. */
static void test_cgroup_cpu_config(void)
{
    runtime_spec_schema_config_linux_resources_cpu cpu = {
        .cpus = "0-1",
        .mems = "0",
        .period = 100000,
        .quota = 50000,
        .burst = 10000,
        .shares = 512,
        .idle = 1,
        .period_present = 1,
        .quota_present = 1,
        .burst_present = 1,
        .shares_present = 1,
        .idle_present = 1};
    runtime_spec_schema_config_linux_resources resources = {.cpu = &cpu};
    runtime_spec_schema_config_linux linux_config = {
        .cgroups_path = "system.slice:docker:cpu", .resources = &resources};
    struct cgroup_settings settings;
    oci_config *config = NULL;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->linux = &linux_config;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_NONE);
    settings = config_cgroup(config, CGROUP_MANAGER_SYSTEMD);
    assert(settings.resources.cpu_weight_set);
    assert(settings.resources.cpu_weight == 59);
    assert(settings.resources.cpu_quota == 50000);
    assert(settings.resources.cpu_period == 100000);
    assert(settings.resources.cpu_burst == 10000);
    assert(settings.resources.cpu_idle == 1);
    assert(strcmp(settings.resources.allowed_cpus, "0-1") == 0);
    assert(strcmp(settings.resources.allowed_memory_nodes, "0") == 0);
    cpu.quota = 0;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    cpu.quota = 50000;
    cpu.period = 999;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    cpu.period = 100000;
    cpu.burst = 50001;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    cpu.burst = 10000;
    cpu.idle = 2;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    cpu.idle = 1;
    cpu.realtime_runtime_present = 1;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    cpu.realtime_runtime_present = 0;
    cpu.cpus = "0/a";
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    cpu.cpus = "0-1";
    linux_config.cgroups_path = "";
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    config->linux = NULL;
    free_config(config);
}

/** Merge OCI block-I/O arrays into one normalized policy per device. */
static void test_cgroup_io_config(void)
{
    runtime_spec_schema_defs_linux_block_io_device_weight device_weight = {
        .major = 8,
        .minor = 0,
        .weight = 500,
        .major_present = 1,
        .minor_present = 1,
        .weight_present = 1};
    runtime_spec_schema_defs_linux_block_io_device_throttle read_bps = {
        .major = 8,
        .minor = 0,
        .rate = 10485760,
        .major_present = 1,
        .minor_present = 1,
        .rate_present = 1};
    runtime_spec_schema_defs_linux_block_io_device_throttle write_iops = {
        .major = 8,
        .minor = 0,
        .rate = 500,
        .major_present = 1,
        .minor_present = 1,
        .rate_present = 1};
    runtime_spec_schema_defs_linux_block_io_device_weight *weights[] = {
        &device_weight};
    runtime_spec_schema_defs_linux_block_io_device_throttle *reads[] = {
        &read_bps};
    runtime_spec_schema_defs_linux_block_io_device_throttle *writes[] = {
        &write_iops};
    runtime_spec_schema_config_linux_resources_block_io io = {
        .weight = 500,
        .throttle_read_bps_device = reads,
        .throttle_read_bps_device_len = 1,
        .throttle_write_iops_device = writes,
        .throttle_write_iops_device_len = 1,
        .weight_device = weights,
        .weight_device_len = 1,
        .weight_present = 1};
    runtime_spec_schema_config_linux_resources resources = {.block_io = &io};
    runtime_spec_schema_config_linux linux_config = {
        .cgroups_path = "system.slice:docker:io", .resources = &resources};
    struct cgroup_settings settings;
    oci_config *config = NULL;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->linux = &linux_config;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_NONE);
    settings = config_cgroup(config, CGROUP_MANAGER_SYSTEMD);
    assert(settings.resources.io.weight_set);
    assert(settings.resources.io.weight == 4950);
    assert(settings.resources.io.device_count == 1);
    assert(settings.resources.io.devices[0].major == 8);
    assert(settings.resources.io.devices[0].minor == 0);
    assert(settings.resources.io.devices[0].weight == 4950);
    assert(settings.resources.io.devices[0].read_bps == 10485760);
    assert(settings.resources.io.devices[0].write_iops == 500);
    device_weight.leaf_weight_present = 1;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    device_weight.leaf_weight_present = 0;
    device_weight.weight = 9;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    device_weight.weight = 500;
    read_bps.rate = 0;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    read_bps.rate = 10485760;
    device_weight.major_present = 0;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    device_weight.major_present = 1;
    linux_config.cgroups_path = "";
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    config->linux = NULL;
    free_config(config);
}

/** Preserve OCI device-rule ordering and normalize its access policy. */
static void test_cgroup_device_config(void)
{
    runtime_spec_schema_defs_linux_device_cgroup deny_all = {
        .allow = false, .access = "rwm"};
    runtime_spec_schema_defs_linux_device_cgroup allow_null = {
        .allow = true,
        .type = "c",
        .major = 1,
        .minor = 3,
        .access = "rw",
        .major_present = 1,
        .minor_present = 1};
    runtime_spec_schema_defs_linux_device_cgroup *devices[] = {
        &deny_all, &allow_null};
    runtime_spec_schema_config_linux_resources resources = {
        .devices = devices, .devices_len = 2};
    runtime_spec_schema_config_linux linux_config = {
        .cgroups_path = "system.slice:docker:devices",
        .resources = &resources};
    struct cgroup_settings settings;
    oci_config *config = NULL;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    config->linux = &linux_config;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_NONE);
    settings = config_cgroup(config, CGROUP_MANAGER_SYSTEMD);
    assert(settings.resources.devices.rule_count == 2);
    assert(!settings.resources.devices.rules[0].allow);
    assert(settings.resources.devices.rules[0].type == CGROUP_DEVICE_ALL);
    assert(settings.resources.devices.rules[0].access ==
           (CGROUP_DEVICE_READ | CGROUP_DEVICE_WRITE |
            CGROUP_DEVICE_MKNOD));
    assert(settings.resources.devices.rules[1].allow);
    assert(settings.resources.devices.rules[1].type == CGROUP_DEVICE_CHAR);
    assert(settings.resources.devices.rules[1].major_set);
    assert(settings.resources.devices.rules[1].minor_set);
    assert(settings.resources.devices.rules[1].major == 1);
    assert(settings.resources.devices.rules[1].minor == 3);
    assert(settings.resources.devices.rules[1].access ==
           (CGROUP_DEVICE_READ | CGROUP_DEVICE_WRITE));
    allow_null.type = "p";
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    allow_null.type = "c";
    allow_null.access = "rr";
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    allow_null.access = "rw";
    allow_null.major = -1;
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    allow_null.major = 1;
    linux_config.cgroups_path = "";
    assert(validate_cgroup_config(config, CGROUP_MANAGER_SYSTEMD) ==
           ERROR_CGROUP_CONFIG);
    config->linux = NULL;
    free_config(config);
}

static void test_rootfs_cannot_escape_bundle(void)
{
    char rootfs[PATH_MAX];
    char *configured_path;
    oci_config *config = NULL;

    assert(load_config("tests/fixtures", &config) == ERROR_NONE);
    configured_path = config->root->path;
    config->root->path = "..";
    assert(resolve_rootfs("tests/fixtures", config, rootfs) ==
           ERROR_ROOTFS_OUTSIDE_BUNDLE);
    config->root->path = "config.json";
    assert(resolve_rootfs("tests/fixtures", config, rootfs) ==
           ERROR_ROOTFS_NOT_DIRECTORY);
    config->root->path = configured_path;
    free_config(config);
}

static void test_incomplete_config_is_rejected(void)
{
    oci_config *config = NULL;
    assert(load_config("tests/fixtures/missing-process", &config) ==
           ERROR_NONE);
    assert(validate_config(config) == ERROR_PROCESS_REQUIRED);

    free_config(config);
}

static void test_config_symlink_is_rejected(void)
{
    char temporary_bundle[] = "/tmp/yaoci-config-link.XXXXXX";
    char config_path[PATH_MAX];
    oci_config *config = NULL;

    assert(mkdtemp(temporary_bundle) != NULL);
    assert(snprintf(config_path, sizeof(config_path), "%s/config.json",
                    temporary_bundle) > 0);
    assert(symlink("/etc/passwd", config_path) == 0);
    assert(load_config(temporary_bundle, &config) == ERROR_CONFIG_OPEN);
    assert(config == NULL);
    assert(unlink(config_path) == 0);
    assert(rmdir(temporary_bundle) == 0);
}

static void test_data_plane_appends_complete_text(void)
{
    char path[] = "/tmp/yaoci-log.XXXXXX";
    char content[16] = {0};
    struct dp_text fragments[] = {
        {"first", 5}, {" ", 1}, {"second\n", 7}};
    int descriptor = mkstemp(path);

    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    assert(dp_append_text(path, fragments,
                          sizeof(fragments) / sizeof(fragments[0])) ==
           ERROR_NONE);
    descriptor = open(path, O_RDONLY);
    assert(descriptor >= 0);
    assert(read(descriptor, content, sizeof(content)) == 13);
    assert(strcmp(content, "first second\n") == 0);
    assert(close(descriptor) == 0);
    assert(unlink(path) == 0);
}

static void test_runtime_text_log(void)
{
    char path[] = "/tmp/yaoci-runtime-text.XXXXXX";
    char content[128] = {0};
    int descriptor = mkstemp(path);

    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    assert(configure_runtime_log(path, "text") == ERROR_NONE);
    assert(print_command_error("create", ERROR_NAMESPACE_CREATE) ==
           ERROR_NONE);
    descriptor = open(path, O_RDONLY);
    assert(descriptor >= 0);
    assert(read(descriptor, content, sizeof(content) - 1) > 0);
    assert(strcmp(content,
                  "yaoci: create: cannot create requested namespace\n") == 0);
    assert(close(descriptor) == 0);
    assert(configure_runtime_log(NULL, NULL) == ERROR_NONE);
    assert(unlink(path) == 0);
}

static void test_runtime_detailed_error(void)
{
    char path[] = "/tmp/yaoci-runtime-detail.XXXXXX";
    char content[512] = {0};
    struct error_detail detail = {
        .system_errno = ENOENT,
        .operation = "mount",
        .subject = "/proc"};
    int descriptor = mkstemp(path);

    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    assert(configure_runtime_log(path, "text") == ERROR_NONE);
    assert(print_command_error_detail("create", ERROR_MOUNT_APPLY, detail) ==
           ERROR_NONE);
    descriptor = open(path, O_RDONLY);
    assert(descriptor >= 0);
    assert(read(descriptor, content, sizeof(content) - 1) > 0);
    assert(strstr(content, "cannot apply configured mount") != NULL);
    assert(strstr(content, "mount /proc") != NULL);
    assert(strstr(content, strerror(ENOENT)) != NULL);
    assert(close(descriptor) == 0);
    assert(configure_runtime_log(NULL, NULL) == ERROR_NONE);
    assert(unlink(path) == 0);
}

/** A failing step's errno, operation and subject reach the child report. */
static void test_failure_note(void)
{
    struct error_detail detail;

    /* The note is kept for its code, with the errno of the failing call. */
    errno = EACCES;
    assert(dp_record_failure(ERROR_PROCESS_OOM_SCORE, "open", "/proc/x") ==
           ERROR_PROCESS_OOM_SCORE);
    assert(errno == EACCES);
    detail = dp_take_failure(ERROR_PROCESS_OOM_SCORE);
    assert(detail.system_errno == EACCES);
    assert(strcmp(detail.operation, "open") == 0);
    assert(strcmp(detail.subject, "/proc/x") == 0);

    /* Taking clears it, so a later error cannot reuse it. */
    detail = dp_take_failure(ERROR_PROCESS_OOM_SCORE);
    assert(detail.system_errno == 0 && detail.operation[0] == '\0');

    /* A note recorded for one code never attaches to another. */
    errno = EPERM;
    dp_record_failure(ERROR_PROCESS_OOM_SCORE, "write", "/proc/x");
    detail = dp_take_failure(ERROR_MOUNT_APPLY);
    assert(detail.operation[0] == '\0');
    detail = dp_take_failure(ERROR_PROCESS_OOM_SCORE);
    assert(detail.operation[0] == '\0');
}

static void test_runtime_json_log(void)
{
    char path[] = "/tmp/yaoci-runtime-json.XXXXXX";
    char content[256] = {0};
    json_object *entry;
    json_object *field;
    int descriptor = mkstemp(path);

    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    assert(configure_runtime_log(path, "json") == ERROR_NONE);
    assert(print_error("quoted \"detail\"\nnext") == ERROR_NONE);
    descriptor = open(path, O_RDONLY);
    assert(descriptor >= 0);
    assert(read(descriptor, content, sizeof(content) - 1) > 0);
    assert(close(descriptor) == 0);
    entry = json_tokener_parse(content);
    assert(entry != NULL);
    assert(json_object_object_get_ex(entry, "level", &field));
    assert(strcmp(json_object_get_string(field), "error") == 0);
    assert(json_object_object_get_ex(entry, "msg", &field));
    assert(strcmp(json_object_get_string(field),
                  "yaoci: quoted \"detail\"\nnext") == 0);
    json_object_put(entry);
    assert(configure_runtime_log(NULL, NULL) == ERROR_NONE);
    assert(unlink(path) == 0);
}

static void test_runtime_log_rejects_unknown_format(void)
{
    assert(configure_runtime_log(NULL, "yaml") == ERROR_LOG_FORMAT);
}

static void test_pid_file_transaction(void)
{
    char temporary_root[] = "/tmp/yaoci-pid-file.XXXXXX";
    char pid_path[PATH_MAX];
    char contents[32] = {0};
    char expected[32];
    struct dp_pid_file publication;
    int descriptor;
    int expected_length;
    int length;

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(pid_path, sizeof(pid_path), "%s/container.pid",
                    temporary_root) > 0);
    publication = dp_prepare_pid_file(pid_path, getpid());
    assert(publication.error == ERROR_NONE);
    assert(access(pid_path, F_OK) == -1 && errno == ENOENT);
    assert(dp_commit_pid_file(&publication) == ERROR_NONE);
    descriptor = open(pid_path, O_RDONLY);
    assert(descriptor >= 0);
    length = (int)read(descriptor, contents, sizeof(contents) - 1);
    assert(length > 0);
    assert(close(descriptor) == 0);
    expected_length =
        snprintf(expected, sizeof(expected), "%ld", (long)getpid());
    assert(expected_length > 0);
    assert(length == expected_length);
    assert(memcmp(contents, expected, (size_t)length) == 0);
    assert(dp_discard_pid_file(&publication) == ERROR_NONE);
    assert(unlink(pid_path) == 0);

    publication = dp_prepare_pid_file(pid_path, getpid());
    assert(publication.error == ERROR_NONE);
    assert(dp_discard_pid_file(&publication) == ERROR_NONE);
    assert(access(pid_path, F_OK) == -1 && errno == ENOENT);
    assert(rmdir(temporary_root) == 0);
}

static void test_pid_file_rejects_existing_target(void)
{
    char temporary_root[] = "/tmp/yaoci-pid-existing.XXXXXX";
    char invalid_path[PATH_MAX];
    char pid_path[PATH_MAX];
    char contents[8] = {0};
    struct dp_pid_file publication;
    int descriptor;

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(pid_path, sizeof(pid_path), "%s/container.pid",
                    temporary_root) > 0);
    descriptor = open(pid_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(descriptor >= 0);
    assert(write(descriptor, "owned\n", 6) == 6);
    assert(close(descriptor) == 0);
    publication = dp_prepare_pid_file(pid_path, getpid());
    assert(publication.error == ERROR_PID_FILE_EXISTS);
    descriptor = open(pid_path, O_RDONLY);
    assert(descriptor >= 0);
    assert(read(descriptor, contents, sizeof(contents) - 1) == 6);
    assert(strcmp(contents, "owned\n") == 0);
    assert(close(descriptor) == 0);
    assert(unlink(pid_path) == 0);
    publication = dp_prepare_pid_file(pid_path, getpid());
    assert(publication.error == ERROR_NONE);
    descriptor = open(pid_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(descriptor >= 0);
    assert(write(descriptor, "raced\n", 6) == 6);
    assert(close(descriptor) == 0);
    assert(dp_commit_pid_file(&publication) == ERROR_PID_FILE_EXISTS);
    memset(contents, 0, sizeof(contents));
    descriptor = open(pid_path, O_RDONLY);
    assert(descriptor >= 0);
    assert(read(descriptor, contents, sizeof(contents) - 1) == 6);
    assert(strcmp(contents, "raced\n") == 0);
    assert(close(descriptor) == 0);
    assert(unlink(pid_path) == 0);
    assert(symlink("/etc/passwd", pid_path) == 0);
    publication = dp_prepare_pid_file(pid_path, getpid());
    assert(publication.error == ERROR_PID_FILE_EXISTS);
    assert(unlink(pid_path) == 0);
    assert(snprintf(invalid_path, sizeof(invalid_path), "%s/missing/pid",
                    temporary_root) > 0);
    publication = dp_prepare_pid_file(invalid_path, getpid());
    assert(publication.error == ERROR_PID_FILE_PATH);
    assert(rmdir(temporary_root) == 0);
}

static void test_container_state_round_trip(void)
{
    char temporary_root[] = "/tmp/yaoci-state.XXXXXX";
    struct dp_process_info observed = dp_inspect_process(getpid());
    struct process_identity process = {getpid(), observed.started_at};
    struct cgroup_identity cgroup = {
        .path = "yaoci/test-container",
        .unit = "yaoci-test-container.scope",
        .manager = CGROUP_MANAGER_SYSTEMD,
        .owned = true};
    struct container_state written;
    struct state_session session;

    assert(observed.error == ERROR_NONE);
    assert(mkdtemp(temporary_root) != NULL);
    assert(init_state(&written, "test-container", "/tmp/bundle", process,
                      cgroup, 7) == ERROR_NONE);
    assert(add_state(temporary_root, &written) == ERROR_NONE);
    session = open_state(temporary_root, "test-container");
    assert(session.error == ERROR_NONE);
    assert(session.state.status == CONTAINER_CREATED);
    assert(session.state.process.id == getpid());
    assert(session.state.execution_channel == 7);
    assert(strcmp(session.state.cgroup.path, "yaoci/test-container") == 0);
    assert(session.state.cgroup.manager == CGROUP_MANAGER_SYSTEMD);
    assert(session.state.cgroup.owned);
    assert(strcmp(session.state.cgroup.unit,
                  "yaoci-test-container.scope") == 0);
    assert(mark_state_running(&session) == ERROR_NONE);
    assert(session.state.status == CONTAINER_RUNNING);
    assert(mark_state_stopped(&session) == ERROR_NONE);
    assert(session.state.status == CONTAINER_STOPPED);
    assert(delete_state(&session) == ERROR_NONE);
    close_state(&session);
    session = open_state(temporary_root, "../invalid");
    assert(session.error == ERROR_STATE_ID);
    assert(rmdir(temporary_root) == 0);
}

/** Build state whose process identity remains alive during a state test. */
static struct container_state current_process_state(const char *id);

static void test_state_creates_nested_root(void)
{
    char temporary_root[] = "/tmp/yaoci-state-root.XXXXXX";
    char first[PATH_MAX];
    char root[PATH_MAX];
    struct container_state state = current_process_state("nested");
    struct state_session session;

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(first, sizeof(first), "%s/runtime-runc",
                    temporary_root) > 0);
    assert(snprintf(root, sizeof(root), "%s/runtime-runc/moby",
                    temporary_root) > 0);
    assert(add_state(root, &state) == ERROR_NONE);
    session = open_state(root, state.id);
    assert(session.error == ERROR_NONE);
    assert(delete_state(&session) == ERROR_NONE);
    close_state(&session);
    assert(rmdir(root) == 0);
    assert(rmdir(first) == 0);
    assert(rmdir(temporary_root) == 0);
}

static void test_state_accepts_existing_root_symlink(void)
{
    char temporary_root[] = "/tmp/yaoci-state-link-root.XXXXXX";
    char actual[PATH_MAX];
    char linked[PATH_MAX];
    char runtime[PATH_MAX];
    char root[PATH_MAX];
    struct container_state state = current_process_state("linked");
    struct state_session session;

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(actual, sizeof(actual), "%s/actual", temporary_root) > 0);
    assert(snprintf(linked, sizeof(linked), "%s/current", temporary_root) > 0);
    assert(snprintf(runtime, sizeof(runtime), "%s/runtime-runc", actual) > 0);
    assert(snprintf(root, sizeof(root), "%s/current/runtime-runc/moby",
                    temporary_root) > 0);
    assert(mkdir(actual, 0700) == 0);
    assert(symlink("actual", linked) == 0);
    assert(add_state(root, &state) == ERROR_NONE);
    session = open_state(root, state.id);
    assert(session.error == ERROR_NONE);
    assert(delete_state(&session) == ERROR_NONE);
    close_state(&session);
    assert(rmdir(root) == 0);
    assert(rmdir(runtime) == 0);
    assert(unlink(linked) == 0);
    assert(rmdir(actual) == 0);
    assert(rmdir(temporary_root) == 0);
}

static struct container_state current_process_state(const char *id)
{
    struct dp_process_info observed = dp_inspect_process(getpid());
    struct process_identity process = {getpid(), observed.started_at};
    struct container_state state;

    assert(observed.error == ERROR_NONE);
    assert(init_state(&state, id, "/tmp/bundle", process,
                      (struct cgroup_identity){0}, 7) == ERROR_NONE);
    return state;
}

static void test_state_rejects_symlink_paths(void)
{
    char temporary_root[] = "/tmp/yaoci-state-links.XXXXXX";
    char container_path[PATH_MAX];
    char state_path[PATH_MAX];
    struct state_session session;

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(container_path, sizeof(container_path), "%s/container",
                    temporary_root) > 0);
    assert(snprintf(state_path, sizeof(state_path), "%s/state.json",
                    container_path) > 0);
    assert(mkdir(container_path, 0700) == 0);
    assert(symlink("/etc/passwd", state_path) == 0);
    session = open_state(temporary_root, "container");
    assert(session.error == ERROR_STATE_READ);
    session = open_state(temporary_root, "..");
    assert(session.error == ERROR_STATE_ID);
    assert(unlink(state_path) == 0);
    assert(rmdir(container_path) == 0);
    assert(rmdir(temporary_root) == 0);
}

static void test_state_session_holds_container_lock(void)
{
    char temporary_root[] = "/tmp/yaoci-state-lock.XXXXXX";
    struct container_state state = current_process_state("locked");
    struct state_session session;
    struct pollfd event = {0};
    int ready[2];
    int acquired[2];
    int status;
    char byte;
    pid_t child;

    assert(mkdtemp(temporary_root) != NULL);
    assert(add_state(temporary_root, &state) == ERROR_NONE);
    session = open_state(temporary_root, state.id);
    assert(session.error == ERROR_NONE);
    assert(pipe2(ready, O_CLOEXEC) == 0);
    assert(pipe2(acquired, O_CLOEXEC) == 0);
    child = fork();
    assert(child >= 0);
    if (child == 0) {
        struct state_session contender;

        close(ready[0]);
        close(acquired[0]);
        close_state(&session);
        byte = 'R';
        if (write(ready[1], &byte, 1) != 1)
            _exit(1);
        contender = open_state(temporary_root, state.id);
        byte = contender.error ? 'E' : 'A';
        if (write(acquired[1], &byte, 1) != 1)
            _exit(1);
        close_state(&contender);
        _exit(byte == 'A' ? 0 : 1);
    }
    assert(close(ready[1]) == 0);
    assert(close(acquired[1]) == 0);
    assert(read(ready[0], &byte, 1) == 1 && byte == 'R');
    event.fd = acquired[0];
    event.events = POLLIN;
    assert(poll(&event, 1, 100) == 0);
    close_state(&session);
    assert(poll(&event, 1, 5000) == 1);
    assert(read(acquired[0], &byte, 1) == 1 && byte == 'A');
    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(close(ready[0]) == 0);
    assert(close(acquired[0]) == 0);
    session = open_state(temporary_root, state.id);
    assert(session.error == ERROR_NONE);
    assert(delete_state(&session) == ERROR_NONE);
    close_state(&session);
    assert(rmdir(temporary_root) == 0);
}

void test_basic_suite(void)
{
    test_version_is_available();
    test_command_parsing();
    test_captured_docker_arguments();
    test_unsupported_options();
    test_invalid_config_is_rejected();
    test_config_is_loaded();
    test_bind_flag_merge();
    test_scheduling_validation();
    test_namespace_join_validation();
    test_namespace_join_config();
    test_user_namespace_config();
    test_sysctl_validation();
    test_unsupported_config_settings();
    test_hostname_config();
    test_mount_config_is_borrowed();
    test_process_limit_config();
    test_process_limit_data_plane();
    test_oom_score_adjustment_config();
    test_oom_score_adjustment_data_plane();
    test_capability_config();
    test_seccomp_config();
    test_seccomp_data_plane();
    test_path_rule_config();
    test_device_node_config();
    test_cgroup_config_is_borrowed_and_validated();
    test_cgroup_memory_config();
    test_cgroup_cpu_config();
    test_cgroup_io_config();
    test_cgroup_device_config();
    test_rootfs_cannot_escape_bundle();
    test_incomplete_config_is_rejected();
    test_config_symlink_is_rejected();
    test_data_plane_appends_complete_text();
    test_runtime_text_log();
    test_runtime_detailed_error();
    test_failure_note();
    test_runtime_json_log();
    test_runtime_log_rejects_unknown_format();
    test_pid_file_transaction();
    test_pid_file_rejects_existing_target();
    test_container_state_round_trip();
    test_state_creates_nested_root();
    test_state_accepts_existing_root_symlink();
    test_state_rejects_symlink_paths();
    test_state_session_holds_container_lock();
}
