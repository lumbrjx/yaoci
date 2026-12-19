#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/magic.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "logging.h"
#include "parse.h"
#include "yaoci/dp.h"
#include "state.h"
#include "yaoci/errors.h"
#include "yaoci/oci_config.h"
#include "yaoci/process.h"
#include "yaoci/runtime.h"

#include "tests.h"

/** Return whether the process appears to run in the initial user namespace. */
bool running_in_initial_user_namespace(void)
{
    unsigned long inside;
    unsigned long outside;
    unsigned long count;
    FILE *stream = fopen("/proc/self/uid_map", "r");
    bool initial = false;

    if (stream == NULL)
        return false;
    if (fscanf(stream, "%lu %lu %lu", &inside, &outside, &count) == 3)
        initial = inside == 0 && outside == 0 && count > 1;
    assert(fclose(stream) == 0);
    return initial;
}

static void test_process_operations_complete_the_lifecycle(void)
{
    char *arguments[] = {"/bin/sleep", "30", NULL};
    struct process_settings settings = {
        .arguments = arguments, .environment = NULL, .directory = "/"};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;
    struct process_check check;

    if (geteuid() != 0) {
        assert(create_process(request).error == ERROR_ROOTFS_ENTER);
        return;
    }

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    check = check_process(created.process);
    assert(check.error == ERROR_NONE);
    assert(check.status == PROCESS_ALIVE);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_NONE);
    assert(signal_process(created.process, "not-a-signal") ==
           ERROR_SIGNAL_INVALID);
    assert(signal_process(created.process, "TERM") == ERROR_NONE);
    assert(terminate_process(created.process) == ERROR_NONE);
}

/** Reject a malformed systemd scope before creating a child process. */
static void test_process_rejects_invalid_systemd_scope(void)
{
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/"};
    struct process_request request = {
        .settings = settings,
        .cgroup = {.path = "system.slice/yaoci/test",
                   .manager = CGROUP_MANAGER_SYSTEMD},
        .rootfs = "/"};

    assert(create_process(request).error == ERROR_CGROUP_CONFIG);
}

/** Never let a process request set the runtime's own hostname. */
static void test_process_rejects_shared_hostname(void)
{
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/", .hostname = "unsafe"};
    struct process_request request = {.settings = settings, .rootfs = "/"};

    assert(create_process(request).error == ERROR_HOSTNAME_CONFIG);
}

/** Observe the configured hostname from a child without changing the host. */
static void test_process_applies_hostname(void)
{
    const struct timespec pause = {0, 10000000};
    char temporary_root[] = "/tmp/yaoci-hostname.XXXXXX";
    char output[PATH_MAX];
    char host_before[HOST_NAME_MAX + 1];
    char host_after[HOST_NAME_MAX + 1];
    char observed[HOST_NAME_MAX + 2];
    char *arguments[] = {"/bin/sh", "-c", "/bin/hostname > observed", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = temporary_root,
        .hostname = "yaoci-test-host",
        .namespaces = DP_NAMESPACE_UTS};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_check check = {PROCESS_ALIVE, ERROR_NONE};
    struct process_result created;
    FILE *stream;
    int attempt;

    if (geteuid() != 0)
        return;
    assert(gethostname(host_before, sizeof(host_before)) == 0);
    assert(mkdtemp(temporary_root) != NULL);
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_NONE);
    for (attempt = 0; attempt < 500 && check.status == PROCESS_ALIVE;
         attempt++) {
        check = check_process(created.process);
        assert(check.error == ERROR_NONE);
        if (check.status == PROCESS_ALIVE)
            assert(nanosleep(&pause, NULL) == 0);
    }
    assert(check.status == PROCESS_GONE);
    assert(snprintf(output, sizeof(output), "%s/observed", temporary_root) >
           0);
    stream = fopen(output, "r");
    assert(stream != NULL);
    assert(fgets(observed, sizeof(observed), stream) != NULL);
    assert(fclose(stream) == 0);
    observed[strcspn(observed, "\n")] = '\0';
    assert(strcmp(observed, settings.hostname) == 0);
    assert(gethostname(host_after, sizeof(host_after)) == 0);
    assert(strcmp(host_before, host_after) == 0);
    assert(unlink(output) == 0);
    assert(rmdir(temporary_root) == 0);
}

static void test_process_enters_rootfs(void)
{
    char temporary_root[] = "/tmp/yaoci-rootfs.XXXXXX";
    char process_root[64];
    char observed_root[PATH_MAX];
    char expected_root[PATH_MAX];
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments, .environment = NULL, .directory = "/"};
    struct process_request request = {
        .settings = settings, .rootfs = temporary_root};
    struct process_result created;
    ssize_t length;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(snprintf(process_root, sizeof(process_root), "/proc/%lld/root",
                    (long long)created.process.id) > 0);
    length = readlink(process_root, observed_root, sizeof(observed_root) - 1);
    assert(length > 0);
    observed_root[length] = '\0';
    assert(realpath(temporary_root, expected_root) != NULL);
    assert(strcmp(observed_root, expected_root) == 0);
    assert(terminate_process(created.process) == ERROR_NONE);
    assert(rmdir(temporary_root) == 0);
}

static void test_missing_process_directory_is_reported(void)
{
    char temporary_root[] = "/tmp/yaoci-cwd.XXXXXX";
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments, .environment = NULL, .directory = "/missing"};
    struct process_request request = {
        .settings = settings, .rootfs = temporary_root};
    struct process_result created;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    created = create_process(request);
    assert(created.error == ERROR_PROCESS_CWD);
    /* The failed step and its errno reach the parent, not just a bare code. */
    assert(strcmp(created.detail.operation, "chdir") == 0);
    assert(strcmp(created.detail.subject, "/missing") == 0);
    assert(created.detail.system_errno == ENOENT);
    assert(rmdir(temporary_root) == 0);
}

static void test_process_applies_directory_and_environment(void)
{
    const struct timespec pause = {0, 10000000};
    char temporary_root[] = "/tmp/yaoci-process.XXXXXX";
    char process_cwd[64];
    char observed_cwd[PATH_MAX];
    char result_path[PATH_MAX];
    char result[PATH_MAX];
    char *arguments[] = {
        "/bin/sh", "-c",
        "test \"$YAOCI_TEST_VALUE\" = configured && "
        "test \"$PATH\" = /usr/bin:/bin && "
        "test -z \"${YAOCI_PARENT_ONLY+x}\" && pwd > result",
        NULL};
    char *environment[] = {"PATH=/usr/bin:/bin",
                           "YAOCI_TEST_VALUE=configured", NULL};
    struct process_settings settings = {.arguments = arguments,
                                        .environment = environment,
                                        .directory = temporary_root};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;
    struct process_check check = {PROCESS_ALIVE, ERROR_NONE};
    FILE *stream;
    ssize_t length;
    int attempt;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    assert(setenv("YAOCI_PARENT_ONLY", "not-inherited", 1) == 0);
    created = create_process(request);
    assert(unsetenv("YAOCI_PARENT_ONLY") == 0);
    assert(created.error == ERROR_NONE);
    assert(snprintf(process_cwd, sizeof(process_cwd), "/proc/%lld/cwd",
                    (long long)created.process.id) > 0);
    length = readlink(process_cwd, observed_cwd, sizeof(observed_cwd) - 1);
    assert(length > 0);
    observed_cwd[length] = '\0';
    assert(strcmp(observed_cwd, temporary_root) == 0);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_NONE);
    for (attempt = 0; attempt < 500 && check.status == PROCESS_ALIVE;
         attempt++) {
        check = check_process(created.process);
        assert(check.error == ERROR_NONE);
        if (check.status == PROCESS_ALIVE)
            assert(nanosleep(&pause, NULL) == 0);
    }
    assert(check.status == PROCESS_GONE);
    assert(snprintf(result_path, sizeof(result_path), "%s/result",
                    temporary_root) > 0);
    stream = fopen(result_path, "r");
    assert(stream != NULL);
    assert(fgets(result, sizeof(result), stream) != NULL);
    assert(fclose(stream) == 0);
    result[strcspn(result, "\n")] = '\0';
    assert(strcmp(result, temporary_root) == 0);
    assert(unlink(result_path) == 0);
    assert(rmdir(temporary_root) == 0);
}

/** Return whether the current user namespace permits setgroups. */
static bool groups_can_be_set(void)
{
    char setting[16];
    FILE *stream = fopen("/proc/self/setgroups", "r");

    if (stream == NULL)
        return true;
    if (fgets(setting, sizeof(setting), stream) == NULL) {
        fclose(stream);
        return false;
    }
    assert(fclose(stream) == 0);
    return strcmp(setting, "deny\n") != 0;
}

/** Assert the kernel credentials recorded for a stopped process. */
static void assert_process_user(pid_t process)
{
    char path[64];
    char line[256];
    unsigned int uid = 0;
    unsigned int gid = 0;
    unsigned int first_group = 0;
    unsigned int second_group = 0;
    bool found_uid = false;
    bool found_gid = false;
    bool found_groups = false;
    FILE *stream;

    assert(snprintf(path, sizeof(path), "/proc/%lld/status",
                    (long long)process) > 0);
    stream = fopen(path, "r");
    assert(stream != NULL);
    while (fgets(line, sizeof(line), stream) != NULL) {
        if (sscanf(line, "Uid: %u", &uid) == 1)
            found_uid = true;
        if (sscanf(line, "Gid: %u", &gid) == 1)
            found_gid = true;
        if (sscanf(line, "Groups: %u %u", &first_group, &second_group) == 2)
            found_groups = true;
    }
    assert(fclose(stream) == 0);
    assert(found_uid && uid == 12345);
    assert(found_gid && gid == 23456);
    assert(found_groups && first_group == 34567 && second_group == 45678);
}

/** Verify the effective UID without assuming a supplementary-group list. */
static void assert_process_uid(pid_t process, unsigned expected)
{
    char path[64];
    char line[256];
    unsigned real, effective;
    bool found = false;
    FILE *stream;

    assert(snprintf(path, sizeof(path), "/proc/%lld/status",
                    (long long)process) > 0);
    stream = fopen(path, "r");
    assert(stream != NULL);
    while (fgets(line, sizeof(line), stream) != NULL) {
        if (sscanf(line, "Uid: %u %u", &real, &effective) == 2) {
            assert(real == expected && effective == expected);
            found = true;
            break;
        }
    }
    assert(fclose(stream) == 0);
    assert(found);
}

static void test_process_applies_user_and_groups(void)
{
    char *arguments[] = {"/not-started", NULL};
    gid_t groups[] = {34567, 45678};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .user = {.uid = 12345,
                 .gid = 23456,
                 .groups = groups,
                 .group_count = 2,
                 .configured = true}};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;

    if (geteuid() != 0)
        return;
    created = create_process(request);
    if (!groups_can_be_set()) {
        assert(created.error == ERROR_PROCESS_GROUPS);
        return;
    }
    assert(created.error == ERROR_NONE);
    assert_process_user(created.process.id);
    assert(terminate_process(created.process) == ERROR_NONE);
}

/** Check limits at CREATE and execution security settings after START. */
static void test_process_applies_limits_and_privileges(void)
{
    char *arguments[] = {"/bin/sleep", "30", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .limits = {{"RLIMIT_NOFILE", 64, 128}},
        .limit_count = 1,
        .no_new_privileges = true,
        .seccomp = {.default_action = "SCMP_ACT_ALLOW",
                    .configured = true}};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;
    struct rlimit observed;
    char path[64];
    char line[256];
    FILE *status;
    bool privilege_found = false;
    bool seccomp_found = false;

    assert(dp_validate_limits(settings.limits, settings.limit_count) ==
           ERROR_NONE);
    settings.limits[0].name = "RLIMIT_NOT_REAL";
    assert(create_process((struct process_request){.settings = settings,
                                                   .rootfs = "/"}).error ==
           ERROR_PROCESS_LIMIT_CONFIG);
    settings.limits[0].name = "RLIMIT_NOFILE";
    if (geteuid() != 0)
        return;
    request.settings = settings;
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(prlimit((pid_t)created.process.id, RLIMIT_NOFILE, NULL, &observed) ==
           0);
    assert(observed.rlim_cur == 64 && observed.rlim_max == 128);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_NONE);
    assert(snprintf(path, sizeof(path), "/proc/%lld/status",
                    (long long)created.process.id) > 0);
    status = fopen(path, "r");
    assert(status != NULL);
    while (fgets(line, sizeof(line), status) != NULL) {
        if (strncmp(line, "NoNewPrivs:", 11) == 0) {
            assert(strtol(line + 11, NULL, 10) == 1);
            privilege_found = true;
        } else if (strncmp(line, "Seccomp:", 8) == 0) {
            assert(strtol(line + 8, NULL, 10) == 2);
            seccomp_found = true;
        }
    }
    assert(fclose(status) == 0);
    assert(privilege_found);
    assert(seccomp_found);
    assert(terminate_process(created.process) == ERROR_NONE);
}

/** Read one process's Linux OOM-killer score adjustment. */
static int process_oom_score_adjustment(pid_t process)
{
    char path[64];
    FILE *stream;
    int adjustment;

    assert(snprintf(path, sizeof(path), "/proc/%ld/oom_score_adj",
                    (long)process) > 0);
    stream = fopen(path, "r");
    assert(stream != NULL);
    assert(fscanf(stream, "%d", &adjustment) == 1);
    assert(fclose(stream) == 0);
    return adjustment;
}

/** Apply oomScoreAdj to the child without changing the runtime parent. */
static void test_process_applies_oom_score_adjustment(void)
{
    char *arguments[] = {"/bin/sleep", "30", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .oom_score_adj = 1001,
        .oom_score_adj_configured = true};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;
    int parent_adjustment;

    assert(create_process(request).error == ERROR_PROCESS_OOM_SCORE_CONFIG);
    if (geteuid() != 0)
        return;
    parent_adjustment = process_oom_score_adjustment(getpid());
    settings.oom_score_adj =
        parent_adjustment < 1000 ? parent_adjustment + 1 : 1000;
    request.settings = settings;
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(process_oom_score_adjustment((pid_t)created.process.id) ==
           settings.oom_score_adj);
    assert(process_oom_score_adjustment(getpid()) == parent_adjustment);
    assert(terminate_process(created.process) == ERROR_NONE);
}

/** Inspect all five capability sets after the program has executed. */
static void assert_process_capabilities(pid_t process,
                                        unsigned long long expected)
{
    char path[64];
    char line[256];
    unsigned long long bounding = 0, permitted = 0, effective = 0;
    unsigned long long inheritable = 0, ambient = 0;
    FILE *stream;

    assert(snprintf(path, sizeof(path), "/proc/%lld/status",
                    (long long)process) > 0);
    stream = fopen(path, "r");
    assert(stream != NULL);
    while (fgets(line, sizeof(line), stream) != NULL) {
        if (strncmp(line, "CapBnd:", 7) == 0)
            bounding = strtoull(line + 7, NULL, 16);
        else if (strncmp(line, "CapPrm:", 7) == 0)
            permitted = strtoull(line + 7, NULL, 16);
        else if (strncmp(line, "CapEff:", 7) == 0)
            effective = strtoull(line + 7, NULL, 16);
        else if (strncmp(line, "CapInh:", 7) == 0)
            inheritable = strtoull(line + 7, NULL, 16);
        else if (strncmp(line, "CapAmb:", 7) == 0)
            ambient = strtoull(line + 7, NULL, 16);
    }
    assert(fclose(stream) == 0);
    assert(bounding == expected && permitted == expected);
    assert(effective == expected && inheritable == expected);
    assert(ambient == expected);
}

/** Confirm all five capability sets on the executed container program. */
static void test_process_applies_capabilities(void)
{
    char *arguments[] = {"/bin/sleep", "30", NULL};
    char *names[] = {"CAP_NET_BIND_SERVICE"};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .capabilities = {
            .bounding = {names, 1}, .permitted = {names, 1},
            .effective = {names, 1}, .inheritable = {names, 1},
            .ambient = {names, 1}, .configured = true}};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;

    if (geteuid() != 0)
        return;
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_NONE);
    assert_process_capabilities(created.process.id, 1ULL << 10);
    assert(terminate_process(created.process) == ERROR_NONE);
}

/** Preserve requested capabilities while switching to a non-root UID. */
static void test_process_applies_nonroot_capabilities(void)
{
    char *arguments[] = {"/bin/sleep", "30", NULL};
    char *names[] = {"CAP_NET_BIND_SERVICE"};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .user = {.uid = 12345, .gid = 23456, .configured = true},
        .capabilities = {
            .bounding = {names, 1}, .permitted = {names, 1},
            .effective = {names, 1}, .inheritable = {names, 1},
            .ambient = {names, 1}, .configured = true}};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;

    if (geteuid() != 0)
        return;
    created = create_process(request);
    if (!groups_can_be_set()) {
        assert(created.error == ERROR_PROCESS_GROUPS);
        return;
    }
    assert(created.error == ERROR_NONE);
    assert_process_uid(created.process.id, 12345);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_NONE);
    assert_process_capabilities(created.process.id, 1ULL << 10);
    assert(terminate_process(created.process) == ERROR_NONE);
}

static void test_terminal_process_is_created(void)
{
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/", .terminal = true};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;

    created = create_process(request);
    if (geteuid() != 0) {
        assert(created.error == ERROR_ROOTFS_ENTER);
        return;
    }
    assert(created.error == ERROR_NONE);
    assert(created.terminal_master >= 0);
    assert(terminate_process(created.process) == ERROR_NONE);
    assert(close(created.terminal_master) == 0);
}

/** Build "<base>/<name>" for fixture setup. */
static void join_path(char *out, size_t size, const char *base,
                      const char *name)
{
    assert(snprintf(out, size, "%s/%s", base, name) > 0);
}

/**
 * Exercise standard /dev links and container-local PTY allocation. The rootfs
 * is a temporary directory (pivot_root cannot pivot into "/") that borrows the
 * host's /usr, so it needs a host with the merged-/usr layout.
 */
static void test_process_uses_standard_device_links(void)
{
    static const char *const usr_links[][2] = {
        {"bin", "usr/bin"}, {"lib", "usr/lib"}, {"lib64", "usr/lib64"}};
    char root[] = "/tmp/yaoci-dev-links.XXXXXX";
    char path[PATH_MAX];
    char output[64];
    char *dev_options[] = {"nosuid", "mode=755", "size=65536"};
    char *devpts_options[] = {"nosuid", "noexec", "newinstance",
                              "ptmxmode=0666", "mode=0620"};
    char *usr_options[] = {"rbind", "rprivate"};
    char *proc_options[] = {"nosuid", "noexec", "nodev"};
    char *arguments[] = {
        "/bin/sh", "-c",
        "test \"$(readlink /dev/fd)\" = /proc/self/fd && "
        "test \"$(readlink /dev/stdin)\" = /proc/self/fd/0 && "
        "test \"$(readlink /dev/stdout)\" = /proc/self/fd/1 && "
        "test \"$(readlink /dev/stderr)\" = /proc/self/fd/2 && "
        "test \"$(readlink /dev/ptmx)\" = pts/ptmx && "
        "exec 3<>/dev/ptmx && printf dev-links-ok > /dev/stdout",
        NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .mounts = {{.source = "/usr",
                    .destination = "/usr",
                    .filesystem = "bind",
                    .options = usr_options,
                    .option_count = 2},
                   {.source = "proc",
                    .destination = "/proc",
                    .filesystem = "proc",
                    .options = proc_options,
                    .option_count = 3},
                   {.source = "tmpfs",
                    .destination = "/dev",
                    .filesystem = "tmpfs",
                    .options = dev_options,
                    .option_count = 3},
                   {.source = "devpts",
                    .destination = "/dev/pts",
                    .filesystem = "devpts",
                    .options = devpts_options,
                    .option_count = 5}},
        .mount_count = 4,
        .terminal = true,
        .namespaces = DP_NAMESPACE_MOUNT};
    struct process_request request = {.settings = settings, .rootfs = root};
    struct process_result created;
    struct pollfd ready;
    ssize_t length;
    size_t index;

    if (geteuid() != 0 || !running_in_initial_user_namespace())
        return;
    assert(mkdtemp(root) != NULL);
    for (index = 0; index < 3; index++) {
        join_path(path, sizeof(path), root, usr_links[index][0]);
        assert(symlink(usr_links[index][1], path) == 0);
    }
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_NONE);
    ready = (struct pollfd){.fd = created.terminal_master, .events = POLLIN};
    assert(poll(&ready, 1, 5000) == 1);
    length = read(created.terminal_master, output, sizeof(output) - 1);
    assert(length > 0);
    output[length] = '\0';
    assert(strcmp(output, "dev-links-ok") == 0);
    assert(terminate_process(created.process) == ERROR_NONE);
    assert(close(created.terminal_master) == 0);

    /* The mounts lived in the child's namespace; remove what was created. */
    for (index = 0; index < 3; index++) {
        join_path(path, sizeof(path), root, usr_links[index][0]);
        assert(unlink(path) == 0);
    }
    join_path(path, sizeof(path), root, "usr");
    assert(rmdir(path) == 0);
    join_path(path, sizeof(path), root, "proc");
    assert(rmdir(path) == 0);
    join_path(path, sizeof(path), root, "dev");
    assert(rmdir(path) == 0);
    assert(rmdir(root) == 0);
}

static void test_process_inherits_standard_output(void)
{
    char output[64];
    char *arguments[] = {"/bin/sh", "-c", "printf pipe-ok", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/"};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;
    struct pollfd ready = {0};
    int output_pipe[2];
    int saved_stdout;
    ssize_t length;

    if (geteuid() != 0)
        return;
    assert(pipe2(output_pipe, O_CLOEXEC) == 0);
    saved_stdout = dup(STDOUT_FILENO);
    assert(saved_stdout != -1);
    assert(dup2(output_pipe[1], STDOUT_FILENO) == STDOUT_FILENO);
    assert(fcntl(STDOUT_FILENO, F_SETFD, FD_CLOEXEC) == 0);
    assert(close(output_pipe[1]) == 0);
    created = create_process(request);
    assert(dup2(saved_stdout, STDOUT_FILENO) == STDOUT_FILENO);
    assert(close(saved_stdout) == 0);
    assert(created.error == ERROR_NONE);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_NONE);
    ready.fd = output_pipe[0];
    ready.events = POLLIN;
    assert(poll(&ready, 1, 5000) == 1);
    length = read(output_pipe[0], output, sizeof(output) - 1);
    assert(length > 0);
    output[length] = '\0';
    assert(strcmp(output, "pipe-ok") == 0);
    assert(close(output_pipe[0]) == 0);
    assert(terminate_process(created.process) == ERROR_NONE);
}

struct inherited_channel {
    int parent;
    int saved_descriptor;
};

/** Put one close-on-exec socket at descriptor 3 for inheritance testing. */
static struct inherited_channel open_inherited_channel(void)
{
    struct inherited_channel channel;
    int connection[2];
    int child_end;

    channel.saved_descriptor = fcntl(3, F_DUPFD_CLOEXEC, 10);
    if (channel.saved_descriptor == -1)
        assert(errno == EBADF);
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, connection) ==
           0);
    child_end = connection[0];
    channel.parent = connection[1];
    if (channel.parent == 3) {
        channel.parent = fcntl(channel.parent, F_DUPFD_CLOEXEC, 10);
        assert(channel.parent >= 10);
        assert(close(3) == 0);
    }
    if (child_end != 3) {
        assert(dup2(child_end, 3) == 3);
        assert(close(child_end) == 0);
    }
    assert(fcntl(3, F_SETFD, FD_CLOEXEC) == 0);
    return channel;
}

/** Restore the descriptor table changed by open_inherited_channel. */
static void close_inherited_channel(struct inherited_channel channel)
{
    assert(close(channel.parent) == 0);
    if (channel.saved_descriptor >= 0) {
        assert(dup2(channel.saved_descriptor, 3) == 3);
        assert(close(channel.saved_descriptor) == 0);
    }
}

static void test_process_preserves_requested_descriptors(void)
{
    char message[32] = {0};
    char *arguments[] = {
        "/bin/sh", "-c",
        "printf preserved >&3; test ! -e /proc/self/fd/4 || printf leaked >&3",
        NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/"};
    struct process_request request = {
        .settings = settings, .rootfs = "/", .preserve_fds = 1};
    struct process_result created;
    struct inherited_channel channel;
    struct pollfd ready;
    ssize_t length;

    if (geteuid() != 0)
        return;
    channel = open_inherited_channel();

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(close(3) == 0);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_NONE);
    ready = (struct pollfd){.fd = channel.parent, .events = POLLIN};
    assert(poll(&ready, 1, 5000) == 1);
    length = read(channel.parent, message, sizeof(message) - 1);
    assert(length > 0);
    message[length] = '\0';
    assert(strcmp(message, "preserved") == 0);
    assert(terminate_process(created.process) == ERROR_NONE);
    close_inherited_channel(channel);
}

static void test_process_reports_execution_failure(void)
{
    char *arguments[] = {"/yaoci-executable-that-does-not-exist", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/"};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;
    struct error_detail detail;

    if (geteuid() != 0)
        return;
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(created.execution_channel >= 0);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_PROCESS_START);
    /* START can say which program failed to run and why. */
    detail = dp_take_failure(ERROR_PROCESS_START);
    assert(strcmp(detail.operation, "execvp") == 0);
    assert(strcmp(detail.subject, arguments[0]) == 0);
    assert(detail.system_errno == ENOENT);
    assert(terminate_process(created.process) == ERROR_NONE);
}

/** A failing child setup step reaches CREATE with its operation and errno. */
static void test_process_reports_setup_failure_detail(void)
{
    char *arguments[] = {"/not-started", NULL};
    struct rlimit current;
    struct process_settings settings = {
        .arguments = arguments, .directory = "/", .limit_count = 1};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;

    if (geteuid() != 0)
        return;
    assert(getrlimit(RLIMIT_NOFILE, &current) == 0);
    if (current.rlim_max == RLIM_INFINITY)
        return;
    /* Raising the hard limit needs CAP_SYS_RESOURCE in the initial namespace. */
    request.settings.limits[0] = (struct process_limit){
        "RLIMIT_NOFILE", current.rlim_max + 1, current.rlim_max + 1};
    created = create_process(request);
    if (created.error == ERROR_NONE) {
        /* Real root may raise it; nothing failed, so nothing to check. */
        assert(terminate_process(created.process) == ERROR_NONE);
        return;
    }
    assert(created.error == ERROR_PROCESS_LIMIT);
    assert(strcmp(created.detail.operation, "setrlimit") == 0);
    assert(strcmp(created.detail.subject, "RLIMIT_NOFILE") == 0);
    assert(created.detail.system_errno == EPERM);
}

static void test_pid_namespace_process_reaches_created_state(void)
{
    char *arguments[] = {"/yaoci-executable-that-does-not-exist", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .namespaces = DP_NAMESPACE_PID};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;

    if (geteuid() != 0)
        return;
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    /* Init of its own PID namespace: killing it clears the whole container. */
    assert(verify_cleanup_provable(created.process) == ERROR_NONE);
    assert(start_process(created.process, created.execution_channel) ==
           ERROR_PROCESS_START);
    assert(terminate_process(created.process) == ERROR_NONE);
}

static void test_process_applies_filesystem_mounts(void)
{
    char temporary_root[] = "/tmp/yaoci-mounts.XXXXXX";
    char rootfs[PATH_MAX];
    char source[PATH_MAX];
    char mounted_file[PATH_MAX];
    char mount_path[PATH_MAX];
    char content[16] = {0};
    char *tmpfs_options[] = {"nosuid", "nodev", "size=4096"};
    char *bind_options[] = {"rbind", "rprivate"};
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .mounts = {{.source = "tmpfs",
                    .destination = "/scratch",
                    .filesystem = "tmpfs",
                    .options = tmpfs_options,
                    .option_count = 3},
                   {.source = source,
                    .destination = "/etc/hosts",
                    .filesystem = "bind",
                    .options = bind_options,
                    .option_count = 2}},
        .mount_count = 2,
        .namespaces = DP_NAMESPACE_MOUNT};
    struct process_request request;
    struct process_result created;
    struct statfs filesystem;
    int descriptor;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(rootfs, sizeof(rootfs), "%s/rootfs", temporary_root) > 0);
    assert(snprintf(source, sizeof(source), "%s/hosts", temporary_root) > 0);
    assert(mkdir(rootfs, 0700) == 0);
    descriptor = open(source, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(descriptor >= 0);
    assert(write(descriptor, "mount-ok", 8) == 8);
    assert(close(descriptor) == 0);
    request = (struct process_request){.settings = settings,
                                       .rootfs = rootfs};
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(snprintf(mount_path, sizeof(mount_path), "/proc/%lld/root/scratch",
                    (long long)created.process.id) > 0);
    assert(statfs(mount_path, &filesystem) == 0);
    assert((unsigned long)filesystem.f_type == TMPFS_MAGIC);
    assert(snprintf(mounted_file, sizeof(mounted_file),
                    "/proc/%lld/root/etc/hosts",
                    (long long)created.process.id) > 0);
    descriptor = open(mounted_file, O_RDONLY);
    assert(descriptor >= 0);
    assert(read(descriptor, content, sizeof(content) - 1) == 8);
    assert(strcmp(content, "mount-ok") == 0);
    assert(close(descriptor) == 0);
    assert(terminate_process(created.process) == ERROR_NONE);
    assert(snprintf(mounted_file, sizeof(mounted_file), "%s/etc/hosts",
                    rootfs) > 0);
    assert(unlink(mounted_file) == 0);
    assert(snprintf(mount_path, sizeof(mount_path), "%s/scratch", rootfs) > 0);
    assert(rmdir(mount_path) == 0);
    assert(snprintf(mount_path, sizeof(mount_path), "%s/etc", rootfs) > 0);
    assert(rmdir(mount_path) == 0);
    assert(unlink(source) == 0);
    assert(rmdir(rootfs) == 0);
    assert(rmdir(temporary_root) == 0);
}

/** Verify mount destinations resolve symlinks inside the rootfs only. */
static void test_mount_destination_symlinks(void)
{
    char temporary_root[] = "/tmp/yaoci-symlink.XXXXXX";
    char rootfs[PATH_MAX];
    char path[PATH_MAX];
    char link[PATH_MAX];
    char child_path[PATH_MAX + 64];
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .mounts = {{.source = "tmpfs",
                    .destination = "/var/run/secrets",
                    .filesystem = "tmpfs"},
                   {.source = "tmpfs",
                    .destination = "/evil/yaoci-escape-probe",
                    .filesystem = "tmpfs"},
                   {.source = "tmpfs",
                    .destination = "/up/yaoci-up-probe",
                    .filesystem = "tmpfs"}},
        .mount_count = 3,
        .namespaces = DP_NAMESPACE_MOUNT};
    struct process_request request;
    struct process_result created;
    struct statfs filesystem;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    join_path(rootfs, sizeof(rootfs), temporary_root, "rootfs");
    assert(mkdir(rootfs, 0700) == 0);
    join_path(path, sizeof(path), rootfs, "var");
    assert(mkdir(path, 0755) == 0);
    join_path(path, sizeof(path), rootfs, "run");
    assert(mkdir(path, 0755) == 0);
    join_path(path, sizeof(path), rootfs, "etc");
    assert(mkdir(path, 0755) == 0);
    /* The common image layout: /var/run is an absolute link to /run. */
    join_path(link, sizeof(link), rootfs, "var/run");
    assert(symlink("/run", link) == 0);
    /* An absolute link to /etc and a link climbing out with "..". */
    join_path(link, sizeof(link), rootfs, "evil");
    assert(symlink("/etc", link) == 0);
    join_path(link, sizeof(link), rootfs, "up");
    assert(symlink("../../..", link) == 0);
    request = (struct process_request){.settings = settings,
                                       .rootfs = rootfs};

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(snprintf(child_path, sizeof(child_path),
                    "/proc/%lld/root/run/secrets",
                    (long long)created.process.id) > 0);
    assert(statfs(child_path, &filesystem) == 0);
    assert((unsigned long)filesystem.f_type == TMPFS_MAGIC);
    assert(snprintf(child_path, sizeof(child_path),
                    "/proc/%lld/root/etc/yaoci-escape-probe",
                    (long long)created.process.id) > 0);
    assert(statfs(child_path, &filesystem) == 0);
    assert((unsigned long)filesystem.f_type == TMPFS_MAGIC);
    assert(snprintf(child_path, sizeof(child_path),
                    "/proc/%lld/root/yaoci-up-probe",
                    (long long)created.process.id) > 0);
    assert(statfs(child_path, &filesystem) == 0);
    assert((unsigned long)filesystem.f_type == TMPFS_MAGIC);
    assert(terminate_process(created.process) == ERROR_NONE);

    /* The mount points were created inside the rootfs, not on the host. */
    assert(access("/etc/yaoci-escape-probe", F_OK) == -1 &&
           errno == ENOENT);
    join_path(path, sizeof(path), rootfs, "run/secrets");
    assert(rmdir(path) == 0);
    join_path(path, sizeof(path), rootfs, "etc/yaoci-escape-probe");
    assert(rmdir(path) == 0);
    join_path(path, sizeof(path), rootfs, "yaoci-up-probe");
    assert(rmdir(path) == 0);

    /* A dangling link cannot be followed, so it is rejected. */
    join_path(link, sizeof(link), rootfs, "dangling");
    assert(symlink("/nowhere", link) == 0);
    settings.mounts[0].destination = "/dangling/x";
    settings.mount_count = 1;
    request.settings = settings;
    assert(create_process(request).error == ERROR_MOUNT_DESTINATION);

    assert(unlink(link) == 0);
    join_path(link, sizeof(link), rootfs, "up");
    assert(unlink(link) == 0);
    join_path(link, sizeof(link), rootfs, "evil");
    assert(unlink(link) == 0);
    join_path(link, sizeof(link), rootfs, "var/run");
    assert(unlink(link) == 0);
    join_path(path, sizeof(path), rootfs, "var");
    assert(rmdir(path) == 0);
    join_path(path, sizeof(path), rootfs, "run");
    assert(rmdir(path) == 0);
    join_path(path, sizeof(path), rootfs, "etc");
    assert(rmdir(path) == 0);
    assert(rmdir(rootfs) == 0);
    assert(rmdir(temporary_root) == 0);
}

/** Verify a read-only bind keeps nosuid, nodev, and noexec from its source. */
static void test_bind_keeps_source_restrictions(void)
{
    char temporary_root[] = "/tmp/yaoci-bind-flags.XXXXXX";
    char rootfs[PATH_MAX];
    char source[PATH_MAX];
    char mount_path[PATH_MAX];
    char *bind_options[] = {"rbind", "ro"};
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .mounts = {{.source = source,
                    .destination = "/data",
                    .filesystem = "bind",
                    .options = bind_options,
                    .option_count = 2}},
        .mount_count = 1,
        .namespaces = DP_NAMESPACE_MOUNT};
    struct process_request request;
    struct process_result created;
    struct statvfs from_source;
    struct statvfs inside;
    unsigned long kept = ST_NOSUID | ST_NODEV | ST_NOEXEC;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(rootfs, sizeof(rootfs), "%s/rootfs", temporary_root) > 0);
    assert(snprintf(source, sizeof(source), "%s/data", temporary_root) > 0);
    assert(mkdir(rootfs, 0700) == 0);
    assert(mkdir(source, 0700) == 0);
    assert(statvfs(source, &from_source) == 0);
    request = (struct process_request){.settings = settings,
                                       .rootfs = rootfs};

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(snprintf(mount_path, sizeof(mount_path), "/proc/%lld/root/data",
                    (long long)created.process.id) > 0);
    assert(statvfs(mount_path, &inside) == 0);
    assert(inside.f_flag & ST_RDONLY);
    assert((inside.f_flag & kept) == (from_source.f_flag & kept));
    assert(terminate_process(created.process) == ERROR_NONE);

    assert(snprintf(mount_path, sizeof(mount_path), "%s/data", rootfs) > 0);
    assert(rmdir(mount_path) == 0);
    assert(rmdir(source) == 0);
    assert(rmdir(rootfs) == 0);
    assert(rmdir(temporary_root) == 0);
}

/** Create one regular fixture file with known contents. */
static void create_rule_file(const char *path) {
    int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);

    assert(descriptor >= 0);
    assert(write(descriptor, "visible", 7) == 7);
    assert(close(descriptor) == 0);
}

/** Verify path restrictions live only in the child's mount namespace. */
static void test_process_applies_path_rules(void)
{
    char root[] = "/tmp/yaoci-path-rules.XXXXXX";
    char secret[PATH_MAX];
    char hidden[PATH_MAX];
    char hidden_file[PATH_MAX];
    char readonly_file[PATH_MAX];
    char readonly_dir[PATH_MAX];
    char absent[PATH_MAX];
    char unsafe_link[PATH_MAX];
    char child_path[PATH_MAX + 64];
    char *masked[3];
    char *readonly[2];
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .masked_paths = masked,
        .masked_path_count = 3,
        .readonly_paths = readonly,
        .readonly_path_count = 2,
        .namespaces = DP_NAMESPACE_MOUNT};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;
    int descriptor;
    char content[8];

    settings.namespaces = 0;
    request.settings = settings;
    assert(create_process(request).error == ERROR_MOUNT_CONFIG);
    if (geteuid() != 0)
        return;
    settings.namespaces = DP_NAMESPACE_MOUNT;
    request.settings = settings;
    assert(mkdtemp(root) != NULL);
    assert(snprintf(secret, sizeof(secret), "%s/secret", root) > 0);
    assert(snprintf(hidden, sizeof(hidden), "%s/hidden", root) > 0);
    assert(snprintf(hidden_file, sizeof(hidden_file), "%s/file", hidden) > 0);
    assert(snprintf(readonly_file, sizeof(readonly_file), "%s/readonly", root) > 0);
    assert(snprintf(readonly_dir, sizeof(readonly_dir), "%s/protected", root) > 0);
    assert(snprintf(absent, sizeof(absent), "%s/absent", root) > 0);
    assert(snprintf(unsafe_link, sizeof(unsafe_link), "%s/link", root) > 0);
    /* Rules and in-container lookups use paths relative to the rootfs. */
    masked[0] = secret + strlen(root);
    masked[1] = hidden + strlen(root);
    masked[2] = absent + strlen(root);
    readonly[0] = readonly_file + strlen(root);
    readonly[1] = readonly_dir + strlen(root);
    request.rootfs = root;
    assert(mkdir(hidden, 0700) == 0);
    assert(mkdir(readonly_dir, 0700) == 0);
    create_rule_file(secret);
    create_rule_file(hidden_file);
    create_rule_file(readonly_file);
    assert(symlink("/etc/passwd", unsafe_link) == 0);
    masked[0] = unsafe_link + strlen(root);
    request.settings = settings;
    assert(create_process(request).error == ERROR_MOUNT_CONFIG);
    masked[0] = secret + strlen(root);

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(snprintf(child_path, sizeof(child_path), "/proc/%lld/root%s",
                    (long long)created.process.id, secret + strlen(root)) > 0);
    descriptor = open(child_path, O_RDONLY);
    if (descriptor >= 0) {
        assert(read(descriptor, content, sizeof(content)) == 0);
        assert(close(descriptor) == 0);
    } else {
        assert(errno == EACCES || errno == EPERM);
    }
    assert(snprintf(child_path, sizeof(child_path), "/proc/%lld/root%s/file",
                    (long long)created.process.id, hidden + strlen(root)) > 0);
    assert(access(child_path, F_OK) == -1 && errno == ENOENT);
    assert(snprintf(child_path, sizeof(child_path), "/proc/%lld/root%s",
                    (long long)created.process.id, readonly_file + strlen(root)) > 0);
    assert(open(child_path, O_WRONLY) == -1 && errno == EROFS);
    assert(snprintf(child_path, sizeof(child_path), "/proc/%lld/root%s/new",
                    (long long)created.process.id, readonly_dir + strlen(root)) > 0);
    assert(open(child_path, O_WRONLY | O_CREAT, 0600) == -1 && errno == EROFS);
    assert(terminate_process(created.process) == ERROR_NONE);

    descriptor = open(secret, O_RDONLY);
    assert(descriptor >= 0);
    assert(read(descriptor, content, 7) == 7);
    assert(memcmp(content, "visible", 7) == 0);
    assert(close(descriptor) == 0);
    descriptor = open(readonly_file, O_WRONLY);
    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    assert(unlink(secret) == 0);
    assert(unlink(unsafe_link) == 0);
    assert(unlink(hidden_file) == 0);
    assert(rmdir(hidden) == 0);
    assert(unlink(readonly_file) == 0);
    assert(rmdir(readonly_dir) == 0);
    assert(rmdir(root) == 0);
}

/** Verify a process handle never acts on a recycled or mismatched PID. */
static void test_process_handle_identity(void)
{
    pid_t child = fork();
    struct dp_process_info observed;
    struct dp_process_handle handle;
    struct process_identity identity;
    int status;

    assert(child >= 0);
    if (child == 0) {
        pause();
        _exit(0);
    }
    observed = dp_inspect_process(child);
    assert(observed.error == ERROR_NONE);
    identity = (struct process_identity){child, observed.started_at};

    /* The saved start time must match; a different one is another process. */
    handle = dp_open_process(child, observed.started_at + 1);
    assert(handle.error == ERROR_NONE && handle.state == DP_PROCESS_GONE &&
           handle.descriptor == -1);
    assert(signal_process((struct process_identity){child,
                                                    observed.started_at + 1},
                          "TERM") == ERROR_PROCESS_NOT_FOUND);
    assert(check_process((struct process_identity){child,
                                                   observed.started_at + 1})
               .status == PROCESS_GONE);
    assert(kill(child, 0) == 0);

    handle = dp_open_process(child, observed.started_at);
    assert(handle.error == ERROR_NONE && handle.state == DP_PROCESS_ALIVE);
    assert(check_process(identity).status == PROCESS_ALIVE);

    /* After exit and reaping, a signal through the handle reaches nobody. */
    assert(kill(child, SIGKILL) == 0);
    assert(dp_wait_handle_exit(&handle, 5000) == ERROR_NONE);
    assert(waitpid(child, &status, 0) == child);
    assert(dp_signal_handle(&handle, SIGTERM) == ERROR_PROCESS_NOT_FOUND);
    dp_close_process(&handle);
    assert(handle.descriptor == -1);
    assert(dp_open_process(child, observed.started_at).state ==
           DP_PROCESS_GONE);
    assert(signal_process(identity, "TERM") == ERROR_PROCESS_NOT_FOUND);
}

/** Verify forced termination of a process that is not our child. */
static void test_terminate_foreign_process(void)
{
    int channel[2];
    pid_t parent;
    pid_t target = 0;
    struct dp_process_info observed;
    struct process_identity identity;
    int status;

    assert(pipe(channel) == 0);
    parent = fork();
    assert(parent >= 0);
    if (parent == 0) {
        pid_t grandchild = fork();

        if (grandchild == 0) {
            pause();
            _exit(0);
        }
        assert(write(channel[1], &grandchild, sizeof(grandchild)) ==
               (ssize_t)sizeof(grandchild));
        pause();
        _exit(0);
    }
    assert(read(channel[0], &target, sizeof(target)) == (ssize_t)sizeof(target));
    observed = dp_inspect_process(target);
    assert(observed.error == ERROR_NONE);
    identity = (struct process_identity){target, observed.started_at};

    /* The target is a grandchild, so waitpid cannot be used to reap it. */
    assert(terminate_process(identity) == ERROR_NONE);
    assert(dp_wait_process_exit(target, 1000) == ERROR_NONE);

    assert(kill(parent, SIGKILL) == 0);
    assert(waitpid(parent, &status, 0) == parent);
    assert(close(channel[0]) == 0);
    assert(close(channel[1]) == 0);
}

/** Verify umask, scheduler, and I/O priority are applied before execution. */
static void test_process_applies_scheduling(void)
{
    char root[] = "/tmp/yaoci-sched.XXXXXX";
    char status_path[64];
    char line[256];
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .namespaces = DP_NAMESPACE_MOUNT,
        .umask_value = 027,
        .umask_configured = true,
        .scheduler = {.policy = "SCHED_BATCH", .nice = 5,
                      .nice_present = true, .configured = true},
        .io_priority = {.class_name = "IOPRIO_CLASS_BE", .priority = 3,
                        .configured = true}};
    struct process_request request;
    struct process_result created;
    FILE *status;
    bool found = false;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(root) != NULL);
    request = (struct process_request){.settings = settings, .rootfs = root};

    /* An invalid value is refused before any process starts. */
    request.settings.scheduler.policy = "SCHED_NOPE";
    assert(create_process(request).error == ERROR_PROCESS_SCHEDULER_CONFIG);
    request.settings.scheduler = settings.scheduler;
    request.settings.umask_value = 01000;
    assert(create_process(request).error == ERROR_PROCESS_UMASK_CONFIG);
    request.settings.umask_value = settings.umask_value;

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(sched_getscheduler(created.process.id) == SCHED_BATCH);
    errno = 0;
    assert(getpriority(PRIO_PROCESS, (id_t)created.process.id) == 5 &&
           errno == 0);
    assert(syscall(SYS_ioprio_get, 1, created.process.id) ==
           ((2 << 13) | 3));
    assert(snprintf(status_path, sizeof(status_path), "/proc/%lld/status",
                    (long long)created.process.id) > 0);
    status = fopen(status_path, "r");
    assert(status != NULL);
    while (fgets(line, sizeof(line), status) != NULL) {
        if (strncmp(line, "Umask:", 6) == 0) {
            assert(strtoul(line + 6, NULL, 8) == 027);
            found = true;
        }
    }
    assert(fclose(status) == 0);
    assert(found);
    assert(terminate_process(created.process) == ERROR_NONE);
    assert(rmdir(root) == 0);
}

/** Read the namespace identity "kind:[inode]" of a process. */
static void namespace_identity(char *out, size_t size, pid_t process,
                               const char *name)
{
    char path[64];
    ssize_t length;

    assert(snprintf(path, sizeof(path), "/proc/%lld/ns/%s",
                    (long long)process, name) > 0);
    length = readlink(path, out, size - 1);
    assert(length > 0);
    out[length] = '\0';
}

/**
 * Report whether this process can join a PID namespace and switch back. A
 * user-namespace test environment lacks the privilege over the original
 * namespace, so the PID part of the join test is skipped there.
 */
static bool can_restore_pid_namespace(const char *target_path)
{
    pid_t probe = fork();
    int status;

    assert(probe >= 0);
    if (probe == 0) {
        int saved = open("/proc/self/ns/pid_for_children", O_RDONLY);
        int target = open(target_path, O_RDONLY);

        if (saved < 0 || target < 0 || setns(target, CLONE_NEWPID) == -1)
            _exit(1);
        _exit(setns(saved, CLONE_NEWPID) == 0 ? 0 : 1);
    }
    assert(waitpid(probe, &status, 0) == probe);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/** Verify the container joins namespaces created outside of it. */
static void test_process_joins_namespaces(void)
{
    char root[] = "/tmp/yaoci-join.XXXXXX";
    char outer[5][64];
    char inner[64];
    char pid_before[64];
    char pid_after[64];
    char host_net[64];
    char *arguments[] = {"/not-started", NULL};
    char net_path[64];
    char uts_path[64];
    char ipc_path[64];
    char cgroup_path[64];
    char pid_path[64];
    const char *names[5] = {"net", "uts", "ipc", "cgroup", "pid"};
    int ready[2];
    pid_t helper;
    pid_t init = 0;
    pid_t owner;
    struct process_settings settings;
    struct process_request request;
    struct process_result created;
    size_t index;
    size_t checked = 4;
    int status;

    if (geteuid() != 0)
        return;
    assert(pipe(ready) == 0);
    helper = fork();
    assert(helper >= 0);
    if (helper == 0) {
        pid_t grandchild;

        if (unshare(CLONE_NEWNET | CLONE_NEWUTS | CLONE_NEWIPC |
                    CLONE_NEWCGROUP | CLONE_NEWPID) == -1)
            _exit(2);
        if (sethostname("joined-host", 11) == -1)
            _exit(3);
        grandchild = fork();
        if (grandchild == 0) {
            pause();
            _exit(0);
        }
        if (write(ready[1], &grandchild, sizeof(grandchild)) !=
            (ssize_t)sizeof(grandchild))
            _exit(4);
        pause();
        _exit(0);
    }
    assert(read(ready[0], &init, sizeof(init)) == (ssize_t)sizeof(init));
    owner = helper;
    /* net, uts, and ipc come from the helper; pid is its new namespace. */
    for (index = 0; index < 4; index++)
        namespace_identity(outer[index], sizeof(outer[index]), owner,
                           names[index]);
    namespace_identity(outer[4], sizeof(outer[4]), init, "pid");
    assert(snprintf(net_path, sizeof(net_path), "/proc/%lld/ns/net",
                    (long long)owner) > 0);
    assert(snprintf(uts_path, sizeof(uts_path), "/proc/%lld/ns/uts",
                    (long long)owner) > 0);
    assert(snprintf(ipc_path, sizeof(ipc_path), "/proc/%lld/ns/ipc",
                    (long long)owner) > 0);
    assert(snprintf(cgroup_path, sizeof(cgroup_path), "/proc/%lld/ns/cgroup",
                    (long long)owner) > 0);
    assert(snprintf(pid_path, sizeof(pid_path), "/proc/%lld/ns/pid",
                    (long long)init) > 0);

    assert(mkdtemp(root) != NULL);
    settings = (struct process_settings){
        .arguments = arguments,
        .directory = "/",
        .namespaces = DP_NAMESPACE_MOUNT,
        .joins = {{DP_NAMESPACE_NETWORK, net_path},
                  {DP_NAMESPACE_UTS, uts_path},
                  {DP_NAMESPACE_IPC, ipc_path},
                  {DP_NAMESPACE_CGROUP, cgroup_path},
                  {DP_NAMESPACE_PID, pid_path}},
        .join_count = 4};
    if (can_restore_pid_namespace(pid_path)) {
        settings.join_count = 5;
        checked = 5;
    }
    request = (struct process_request){.settings = settings, .rootfs = root};
    namespace_identity(pid_before, sizeof(pid_before), getpid(),
                       "pid_for_children");

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    for (index = 0; index < checked; index++) {
        namespace_identity(inner, sizeof(inner), created.process.id,
                           names[index]);
        assert(strcmp(inner, outer[index]) == 0);
    }
    /* The container does not share the namespaces it did not ask to join. */
    namespace_identity(host_net, sizeof(host_net), getpid(), "net");
    assert(strcmp(host_net, outer[0]) != 0);
    assert(terminate_process(created.process) == ERROR_NONE);

    /* Joining the PID namespace must not leave this process inside it. */
    namespace_identity(pid_after, sizeof(pid_after), getpid(),
                       "pid_for_children");
    assert(strcmp(pid_before, pid_after) == 0);

    /* A path of the wrong namespace kind is refused before any fork. */
    request.settings.joins[0].path = uts_path;
    assert(create_process(request).error == ERROR_NAMESPACE_CONFIG);
    request.settings.joins[0].path = net_path;
    /* A kind cannot be both created and joined. */
    request.settings.namespaces |= DP_NAMESPACE_NETWORK;
    assert(create_process(request).error == ERROR_NAMESPACE_CONFIG);

    assert(kill(init, SIGKILL) == 0);
    assert(kill(helper, SIGKILL) == 0);
    assert(waitpid(helper, &status, 0) == helper);
    assert(close(ready[0]) == 0);
    assert(close(ready[1]) == 0);
    assert(rmdir(root) == 0);
}

/** Join a process's mount namespace and report whether a path is visible. */
static int path_visible_in_namespace(pid_t process, const char *path)
{
    char namespace_path[64];
    pid_t helper = fork();
    int status;

    assert(helper >= 0);
    if (helper == 0) {
        int descriptor;

        assert(snprintf(namespace_path, sizeof(namespace_path),
                        "/proc/%lld/ns/mnt", (long long)process) > 0);
        descriptor = open(namespace_path, O_RDONLY | O_CLOEXEC);
        if (descriptor < 0 || setns(descriptor, CLONE_NEWNS) == -1)
            _exit(3);
        _exit(access(path, F_OK) == 0 ? 0 : (errno == ENOENT ? 1 : 4));
    }
    assert(waitpid(helper, &status, 0) == helper);
    assert(WIFEXITED(status));
    return WEXITSTATUS(status);
}

/** Verify pivot_root hides the host tree and --no-pivot still enters. */
static void test_process_enters_root_by_pivot(void)
{
    char root[] = "/tmp/yaoci-pivot.XXXXXX";
    char marker[PATH_MAX];
    char child_path[PATH_MAX + 64];
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .namespaces = DP_NAMESPACE_MOUNT};
    struct process_request request = {.settings = settings, .rootfs = root};
    struct process_result created;
    int descriptor;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(root) != NULL);
    assert(snprintf(marker, sizeof(marker), "%s/marker", root) > 0);
    descriptor = open(marker, O_WRONLY | O_CREAT, 0600);
    assert(descriptor >= 0);
    assert(close(descriptor) == 0);

    /* Default: the old host tree, including this directory, is unreachable. */
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(snprintf(child_path, sizeof(child_path), "/proc/%lld/root/marker",
                    (long long)created.process.id) > 0);
    assert(access(child_path, F_OK) == 0);
    assert(path_visible_in_namespace(created.process.id, root) == 1);
    assert(path_visible_in_namespace(created.process.id, "/marker") == 0);
    assert(terminate_process(created.process) == ERROR_NONE);

    /* --no-pivot still places the process in the new root. */
    request.no_pivot = true;
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(snprintf(child_path, sizeof(child_path), "/proc/%lld/root/marker",
                    (long long)created.process.id) > 0);
    assert(access(child_path, F_OK) == 0);
    assert(terminate_process(created.process) == ERROR_NONE);

    assert(unlink(marker) == 0);
    assert(rmdir(root) == 0);
}

/** Verify the exit wait returns only after a killed process has exited. */
static void test_wait_for_process_exit(void)
{
    pid_t child = fork();
    int status;

    assert(child >= 0);
    if (child == 0) {
        pause();
        _exit(0);
    }
    assert(dp_wait_process_exit(child, 50) == ERROR_PROCESS_TIMEOUT);
    assert(kill(child, SIGKILL) == 0);
    assert(dp_wait_process_exit(child, 5000) == ERROR_NONE);
    assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    assert(dp_wait_process_exit(child, 50) == ERROR_NONE);
}

/** Verify sysctls are written through the container's own /proc/sys. */
static void test_process_applies_sysctls(void)
{
    char root[] = "/tmp/yaoci-sysctl.XXXXXX";
    char proc[PATH_MAX];
    char *arguments[] = {"/not-started", NULL};
    char *names[] = {"net.ipv4.ip_unprivileged_port_start",
                     "net.ipv4.ping_group_range"};
    char *values[] = {"0", "0 0"};
    char *invalid[] = {"0", "not-a-range"};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .mounts = {{.source = "proc",
                    .destination = "/proc",
                    .filesystem = "proc"}},
        .mount_count = 1,
        .sysctl_names = names,
        .sysctl_values = values,
        .sysctl_count = 2,
        .namespaces = DP_NAMESPACE_MOUNT | DP_NAMESPACE_NETWORK |
                      DP_NAMESPACE_PID};
    struct process_request request = {.settings = settings, .rootfs = "/"};
    struct process_result created;

    /* A key outside its namespace is rejected before any process starts. */
    settings.namespaces &= ~DP_NAMESPACE_NETWORK;
    request.settings = settings;
    assert(create_process(request).error == ERROR_SYSCTL_CONFIG);
    settings.namespaces |= DP_NAMESPACE_NETWORK;
    if (geteuid() != 0)
        return;
    assert(mkdtemp(root) != NULL);
    assert(snprintf(proc, sizeof(proc), "%s/proc", root) > 0);
    assert(mkdir(proc, 0755) == 0);
    request.settings = settings;
    request.rootfs = root;

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(terminate_process(created.process) == ERROR_NONE);

    /* The kernel rejects the value, and CREATE reports the failure. */
    settings.sysctl_values = invalid;
    request.settings = settings;
    assert(create_process(request).error == ERROR_SYSCTL_APPLY);
    assert(rmdir(proc) == 0);
    assert(rmdir(root) == 0);
}

/** Verify a read-only rootfs leaves configured mounts writable. */
static void test_process_applies_readonly_root(void)
{
    char root[] = "/tmp/yaoci-readonly-root.XXXXXX";
    char scratch[PATH_MAX];
    char child_path[PATH_MAX + 64];
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .mounts = {{.source = "tmpfs",
                    .destination = "/scratch",
                    .filesystem = "tmpfs"}},
        .mount_count = 1,
        .root_readonly = true};
    struct process_request request = {.settings = settings, .rootfs = root};
    struct process_result created;
    int descriptor;

    settings.namespaces = 0;
    request.settings = settings;
    request.rootfs = "/";
    assert(create_process(request).error == ERROR_MOUNT_CONFIG);
    if (geteuid() != 0)
        return;
    settings.namespaces = DP_NAMESPACE_MOUNT;
    request.settings = settings;
    assert(mkdtemp(root) != NULL);
    request.rootfs = root;
    assert(snprintf(scratch, sizeof(scratch), "%s/scratch", root) > 0);
    assert(mkdir(scratch, 0755) == 0);

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(snprintf(child_path, sizeof(child_path), "/proc/%lld/root/new",
                    (long long)created.process.id) > 0);
    assert(open(child_path, O_WRONLY | O_CREAT, 0600) == -1 &&
           errno == EROFS);
    assert(snprintf(child_path, sizeof(child_path),
                    "/proc/%lld/root/scratch/new",
                    (long long)created.process.id) > 0);
    descriptor = open(child_path, O_WRONLY | O_CREAT, 0600);
    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    assert(terminate_process(created.process) == ERROR_NONE);

    /* The host's view of the rootfs must stay writable. */
    assert(snprintf(child_path, sizeof(child_path), "%s/host-write", root) > 0);
    descriptor = open(child_path, O_WRONLY | O_CREAT, 0600);
    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    assert(unlink(child_path) == 0);
    assert(rmdir(scratch) == 0);
    assert(rmdir(root) == 0);
}

static void test_process_reports_mount_failure_context(void)
{
    char temporary_root[] = "/tmp/yaoci-mount-error.XXXXXX";
    char destination[PATH_MAX];
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments,
        .directory = "/",
        .mounts = {{.source = "none",
                    .destination = "/broken",
                    .filesystem = "yaoci-missing-filesystem"}},
        .mount_count = 1,
        .namespaces = DP_NAMESPACE_MOUNT};
    struct process_request request;
    struct process_result created;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    request = (struct process_request){.settings = settings,
                                       .rootfs = temporary_root};
    created = create_process(request);
    assert(created.error == ERROR_MOUNT_APPLY);
    assert(strcmp(created.detail.operation, "mount") == 0);
    assert(strcmp(created.detail.subject, "/broken") == 0);
    assert(created.detail.system_errno == ENODEV);
    assert(snprintf(destination, sizeof(destination), "%s/broken",
                    temporary_root) > 0);
    assert(rmdir(destination) == 0);
    assert(rmdir(temporary_root) == 0);
}

/** Create configured FIFO nodes safely and roll back a partial operation. */
static void test_configured_device_nodes(void)
{
    char root[] = "/tmp/yaoci-devices.XXXXXX";
    char directory[PATH_MAX];
    char first[PATH_MAX];
    char second[PATH_MAX];
    struct device_settings devices[] = {
        {.path = "/devices/first",
         .mode = 0600,
         .uid = 0,
         .gid = 0,
         .type = DEVICE_NODE_FIFO},
        {.path = "/devices/second",
         .mode = 0640,
         .uid = 0,
         .gid = 0,
         .type = DEVICE_NODE_FIFO}};
    struct stat metadata;
    int descriptor;
    int root_descriptor;

    assert(mkdtemp(root) != NULL);
    root_descriptor = open(root, O_PATH | O_DIRECTORY | O_CLOEXEC);
    assert(root_descriptor >= 0);
    devices[0].uid = devices[1].uid = getuid();
    devices[0].gid = devices[1].gid = getgid();
    assert(dp_create_devices(-1, devices, 2) == ERROR_INVALID_ARGUMENT);
    assert(dp_create_devices(root_descriptor, NULL, 1) ==
           ERROR_INVALID_ARGUMENT);
    assert(dp_create_devices(root_descriptor, devices, 2) == ERROR_NONE);
    assert(snprintf(directory, sizeof(directory), "%s/devices", root) > 0);
    assert(snprintf(first, sizeof(first), "%s/first", directory) > 0);
    assert(snprintf(second, sizeof(second), "%s/second", directory) > 0);
    assert(lstat(first, &metadata) == 0 && S_ISFIFO(metadata.st_mode));
    assert((metadata.st_mode & 07777) == 0600);
    assert(lstat(second, &metadata) == 0 && S_ISFIFO(metadata.st_mode));
    assert(unlink(first) == 0);
    assert(unlink(second) == 0);
    descriptor = open(second, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    assert(dp_create_devices(root_descriptor, devices, 2) ==
           ERROR_DEVICE_CREATE);
    assert(access(first, F_OK) == -1 && errno == ENOENT);
    assert(unlink(second) == 0);
    assert(close(root_descriptor) == 0);
    assert(rmdir(directory) == 0);
    assert(rmdir(root) == 0);
}

/** Verify one compatibility link without following its target. */
static void assert_device_link(const char *directory, const char *name,
                               const char *expected)
{
    char path[PATH_MAX];
    char target[PATH_MAX];
    struct stat metadata;
    ssize_t length;

    assert(snprintf(path, sizeof(path), "%s/%s", directory, name) > 0);
    assert(lstat(path, &metadata) == 0 && S_ISLNK(metadata.st_mode));
    length = readlink(path, target, sizeof(target));
    assert(length == (ssize_t)strlen(expected));
    assert(memcmp(target, expected, (size_t)length) == 0);
}

/** Create exact /dev links and reject conflicts with transactional rollback. */
static void test_standard_device_links(void)
{
    static const struct {
        const char *name;
        const char *target;
    } links[] = {{"ptmx", "pts/ptmx"},
                 {"fd", "/proc/self/fd"},
                 {"stdin", "/proc/self/fd/0"},
                 {"stdout", "/proc/self/fd/1"},
                 {"stderr", "/proc/self/fd/2"}};
    char root[] = "/tmp/yaoci-device-links.XXXXXX";
    char directory[PATH_MAX];
    char path[PATH_MAX];
    struct stat metadata;
    int descriptor;
    int root_descriptor;
    size_t index;

    assert(mkdtemp(root) != NULL);
    assert(snprintf(directory, sizeof(directory), "%s/dev", root) > 0);
    assert(mkdir(directory, 0755) == 0);
    root_descriptor = open(root, O_PATH | O_DIRECTORY | O_CLOEXEC);
    assert(root_descriptor >= 0);
    assert(dp_create_standard_device_links(-1) == ERROR_INVALID_ARGUMENT);
    assert(dp_create_standard_device_links(root_descriptor) == ERROR_NONE);
    assert(dp_create_standard_device_links(root_descriptor) == ERROR_NONE);
    for (index = 0; index < sizeof(links) / sizeof(links[0]); index++)
        assert_device_link(directory, links[index].name, links[index].target);

    for (index = 0; index < sizeof(links) / sizeof(links[0]); index++) {
        assert(snprintf(path, sizeof(path), "%s/%s", directory,
                        links[index].name) > 0);
        assert(unlink(path) == 0);
    }
    assert(snprintf(path, sizeof(path), "%s/stderr", directory) > 0);
    assert(symlink("/unexpected", path) == 0);
    assert(dp_create_standard_device_links(root_descriptor) ==
           ERROR_DEVICE_LINK);
    for (index = 0; index + 1 < sizeof(links) / sizeof(links[0]); index++) {
        assert(snprintf(path, sizeof(path), "%s/%s", directory,
                        links[index].name) > 0);
        assert(lstat(path, &metadata) == -1 && errno == ENOENT);
    }
    assert_device_link(directory, "stderr", "/unexpected");
    assert(snprintf(path, sizeof(path), "%s/stderr", directory) > 0);
    assert(unlink(path) == 0);

    descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    assert(dp_create_standard_device_links(root_descriptor) ==
           ERROR_DEVICE_LINK);
    assert(lstat(path, &metadata) == 0 && S_ISREG(metadata.st_mode));
    assert(unlink(path) == 0);
    assert(close(root_descriptor) == 0);
    assert(rmdir(directory) == 0);
    assert(rmdir(root) == 0);
}

/** Read a small file into text; returns its length or -1. */
static ssize_t read_text(const char *path, char *text, size_t size)
{
    int descriptor = open(path, O_RDONLY);
    ssize_t length;

    if (descriptor < 0)
        return -1;
    length = read(descriptor, text, size - 1);
    assert(close(descriptor) == 0);
    if (length >= 0)
        text[length] = '\0';
    return length;
}

/** Exercise dp_run_hook: stdin, environment, exit status, timeout. */
static void test_run_hook(void)
{
    char directory[] = "/tmp/yaoci-hook.XXXXXX";
    char output[PATH_MAX];
    char script[PATH_MAX + 64];
    char text[256];
    char *copy_args[] = {"/bin/sh", "-c", script, NULL};
    char *env[] = {"FOO=bar", NULL};
    char big[128 * 1024];
    struct hook_settings hook = {.path = "/bin/sh", .args = copy_args};
    time_t started;

    assert(mkdtemp(directory) != NULL);
    assert(snprintf(output, sizeof(output), "%s/out", directory) > 0);

    /* stdin carries the input and a zero exit succeeds. */
    assert(snprintf(script, sizeof(script), "cat > %s", output) > 0);
    assert(dp_run_hook(&hook, "state-json", 10) == ERROR_NONE);
    assert(read_text(output, text, sizeof(text)) == 10);
    assert(strcmp(text, "state-json") == 0);

    /* The environment is exactly what was configured. */
    assert(snprintf(script, sizeof(script), "printf %%s \"${FOO:-unset}\" > %s",
                    output) > 0);
    assert(dp_run_hook(&hook, "", 0) == ERROR_NONE);
    assert(read_text(output, text, sizeof(text)) >= 0);
    assert(strcmp(text, "unset") == 0);
    hook.env = env;
    assert(dp_run_hook(&hook, "", 0) == ERROR_NONE);
    assert(read_text(output, text, sizeof(text)) >= 0);
    assert(strcmp(text, "bar") == 0);
    hook.env = NULL;

    /* A non-zero exit, a missing program and a relative path all fail. */
    assert(snprintf(script, sizeof(script), "exit 3") > 0);
    assert(dp_run_hook(&hook, "", 0) == ERROR_HOOK_FAILED);
    assert(dp_run_hook(&(struct hook_settings){.path = "/nonexistent-hook"}, "",
                       0) == ERROR_HOOK_FAILED);
    assert(dp_run_hook(&(struct hook_settings){.path = "relative"}, "", 0) ==
           ERROR_INVALID_ARGUMENT);

    /* A hook that never reads its input neither blocks nor kills us. */
    memset(big, 'x', sizeof(big));
    assert(snprintf(script, sizeof(script), "exit 0") > 0);
    assert(dp_run_hook(&hook, big, sizeof(big)) == ERROR_NONE);

    /* A hook that outlives its timeout is killed. */
    assert(snprintf(script, sizeof(script), "exec sleep 30") > 0);
    hook.timeout = 1;
    started = time(NULL);
    assert(dp_run_hook(&hook, "", 0) == ERROR_HOOK_TIMEOUT);
    assert(time(NULL) - started < 10);

    assert(unlink(output) == 0);
    assert(rmdir(directory) == 0);
}

/** Point a hook at "/bin/sh -c script"; argv storage is supplied by the caller. */
static void script_hook(struct hook_list *list, char *(*argv)[4],
                        const char *script, unsigned timeout)
{
    size_t index = list->count++;

    (*argv)[0] = "/bin/sh";
    (*argv)[1] = "-c";
    (*argv)[2] = (char *)script;
    (*argv)[3] = NULL;
    list->hooks[index] = (struct hook_settings){
        .path = "/bin/sh", .args = *argv, .timeout = timeout};
}

/** Verify prestart, createRuntime and createContainer hooks and their order. */
static void test_create_runs_hooks(void)
{
    char directory[] = "/tmp/yaoci-hooks.XXXXXX";
    char rootfs[PATH_MAX];
    char path[PATH_MAX];
    char text[512];
    char expected[64];
    char own_mount[64];
    char hook_mount[64];
    char scripts[3][PATH_MAX + 128];
    char *argv[4][4];
    char *arguments[] = {"/not-started", NULL};
    struct process_request request = {0};
    struct process_result created;
    ssize_t length;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(directory) != NULL);
    join_path(rootfs, sizeof(rootfs), directory, "rootfs");
    assert(mkdir(rootfs, 0700) == 0);
    request.rootfs = rootfs;
    request.id = "hook-test";
    request.bundle = "/tmp/hook-bundle";
    request.settings = (struct process_settings){
        .arguments = arguments, .directory = "/",
        .namespaces = DP_NAMESPACE_MOUNT};
    assert(snprintf(scripts[0], sizeof(scripts[0]),
                    "cat > %s/prestart.json; echo prestart >> %s/order",
                    directory, directory) > 0);
    assert(snprintf(scripts[1], sizeof(scripts[1]),
                    "cat > %s/runtime.json; echo runtime >> %s/order",
                    directory, directory) > 0);
    assert(snprintf(scripts[2], sizeof(scripts[2]),
                    "echo container >> %s/order; "
                    "readlink /proc/self/ns/mnt > %s/container.mnt",
                    directory, directory) > 0);
    script_hook(&request.settings.hooks.stages[HOOK_PRESTART], &argv[0],
                scripts[0], 0);
    script_hook(&request.settings.hooks.stages[HOOK_CREATE_RUNTIME], &argv[1],
                scripts[1], 0);
    script_hook(&request.settings.hooks.stages[HOOK_CREATE_CONTAINER],
                &argv[2], scripts[2], 0);

    created = create_process(request);
    assert(created.error == ERROR_NONE);
    join_path(path, sizeof(path), directory, "order");
    assert(read_text(path, text, sizeof(text)) > 0);
    assert(strcmp(text, "prestart\nruntime\ncontainer\n") == 0);
    /* The hook's stdin is the OCI state with the container's host PID. */
    join_path(path, sizeof(path), directory, "runtime.json");
    assert(read_text(path, text, sizeof(text)) > 0);
    assert(strstr(text, "\"id\":\"hook-test\"") != NULL);
    assert(strstr(text, "\"status\":\"creating\"") != NULL);
    assert(strstr(text, "\"bundle\":\"/tmp/hook-bundle\"") != NULL);
    assert(snprintf(expected, sizeof(expected), "\"pid\":%lld",
                    (long long)created.process.id) > 0);
    assert(strstr(text, expected) != NULL);
    /* createContainer ran inside the container's mount namespace. */
    join_path(path, sizeof(path), directory, "container.mnt");
    length = read_text(path, hook_mount, sizeof(hook_mount));
    assert(length > 0);
    hook_mount[strcspn(hook_mount, "\n")] = '\0';
    length = readlink("/proc/self/ns/mnt", own_mount, sizeof(own_mount) - 1);
    assert(length > 0);
    own_mount[length] = '\0';
    assert(strcmp(hook_mount, own_mount) != 0);
    assert(terminate_process(created.process) == ERROR_NONE);

    /* A failing createRuntime hook fails CREATE and createContainer never runs. */
    assert(unlink(path) == 0);
    join_path(path, sizeof(path), directory, "order");
    assert(unlink(path) == 0);
    request.settings.hooks.stages[HOOK_PRESTART].count = 0;
    request.settings.hooks.stages[HOOK_CREATE_RUNTIME].count = 0;
    script_hook(&request.settings.hooks.stages[HOOK_CREATE_RUNTIME], &argv[3],
                "exit 5", 0);
    created = create_process(request);
    assert(created.error == ERROR_HOOK_FAILED);
    assert(access(path, F_OK) == -1 && errno == ENOENT);

    /* A failing createContainer hook fails CREATE too. */
    request.settings.hooks.stages[HOOK_CREATE_RUNTIME].count = 0;
    request.settings.hooks.stages[HOOK_CREATE_CONTAINER].count = 0;
    script_hook(&request.settings.hooks.stages[HOOK_CREATE_CONTAINER],
                &argv[3], "exit 6", 0);
    assert(create_process(request).error == ERROR_HOOK_FAILED);

    /* A hook that exceeds its timeout is killed and fails CREATE. */
    request.settings.hooks.stages[HOOK_CREATE_CONTAINER].count = 0;
    script_hook(&request.settings.hooks.stages[HOOK_CREATE_RUNTIME], &argv[3],
                "exec sleep 30", 1);
    assert(create_process(request).error == ERROR_HOOK_TIMEOUT);

    join_path(path, sizeof(path), directory, "prestart.json");
    assert(unlink(path) == 0);
    join_path(path, sizeof(path), directory, "runtime.json");
    assert(unlink(path) == 0);
    assert(rmdir(rootfs) == 0);
    assert(rmdir(directory) == 0);
}

/** Read the first number after a "Uid:" style label in /proc/<pid>/status. */
static long status_id(long long process, const char *label)
{
    char path[64];
    char text[2048];
    char *line;

    assert(snprintf(path, sizeof(path), "/proc/%lld/status", process) > 0);
    assert(read_text(path, text, sizeof(text)) > 0);
    line = strstr(text, label);
    assert(line != NULL);
    return strtol(line + strlen(label), NULL, 10);
}

/** Create a container in a new user namespace and inspect what the kernel saw. */
static void check_user_namespace(struct id_mapping map, long expected_host_id)
{
    char root[] = "/tmp/yaoci-userns.XXXXXX";
    char path[PATH_MAX];
    char text[256];
    char own_user[64];
    char child_user[64];
    char *dev_options[] = {"nosuid", "mode=755", "size=65536"};
    char *arguments[] = {"/not-started", NULL};
    struct process_request request = {0};
    struct process_result created;
    struct stat metadata;
    unsigned container;
    unsigned host;
    unsigned size;
    ssize_t length;

    assert(mkdtemp(root) != NULL);
    /* Container root is host user map.host, which must own its rootfs. */
    assert(chown(root, map.host, map.host) == 0);
    request.rootfs = root;
    request.settings = (struct process_settings){
        .arguments = arguments,
        .directory = "/",
        .mounts = {{.source = "tmpfs",
                    .destination = "/dev",
                    .filesystem = "tmpfs",
                    .options = dev_options,
                    .option_count = 3}},
        .mount_count = 1,
        .namespaces = DP_NAMESPACE_MOUNT | DP_NAMESPACE_USER,
        .uid_maps = {map},
        .uid_map_count = 1,
        .gid_maps = {map},
        .gid_map_count = 1,
        /* Docker sets this; it must survive becoming the namespace's root. */
        .oom_score_adj = 300,
        .oom_score_adj_configured = true};
    created = create_process(request);
    if (created.error != ERROR_NONE)
        fprintf(stderr, "user namespace map %u->%u x%u failed: %s (%s %s, errno %d)\n",
                map.container, map.host, map.size, error_message(created.error),
                created.detail.operation, created.detail.subject,
                created.detail.system_errno);
    assert(created.error == ERROR_NONE);

    /* The kernel holds exactly the table the parent wrote. */
    assert(snprintf(path, sizeof(path), "/proc/%lld/uid_map",
                    (long long)created.process.id) > 0);
    assert(read_text(path, text, sizeof(text)) > 0);
    assert(sscanf(text, "%u %u %u", &container, &host, &size) == 3);
    assert(container == map.container && host == map.host && size == map.size);
    assert(snprintf(path, sizeof(path), "/proc/%lld/gid_map",
                    (long long)created.process.id) > 0);
    assert(read_text(path, text, sizeof(text)) > 0);
    assert(sscanf(text, "%u %u %u", &container, &host, &size) == 3);
    assert(host == map.host);
    /* The child is its own user namespace's root, as the host sees it. */
    assert(snprintf(path, sizeof(path), "/proc/%lld/ns/user",
                    (long long)created.process.id) > 0);
    length = readlink(path, child_user, sizeof(child_user) - 1);
    assert(length > 0);
    child_user[length] = '\0';
    length = readlink("/proc/self/ns/user", own_user, sizeof(own_user) - 1);
    assert(length > 0);
    own_user[length] = '\0';
    assert(strcmp(child_user, own_user) != 0);
    assert(status_id(created.process.id, "Uid:") == expected_host_id);
    assert(status_id(created.process.id, "Gid:") == expected_host_id);
    assert(snprintf(path, sizeof(path), "/proc/%lld/oom_score_adj",
                    (long long)created.process.id) > 0);
    assert(read_text(path, text, sizeof(text)) > 0);
    assert(atoi(text) == 300);
    /* mknod is refused here, so /dev/null is the host node bound in. */
    assert(snprintf(path, sizeof(path), "/proc/%lld/root/dev/null",
                    (long long)created.process.id) > 0);
    assert(stat(path, &metadata) == 0 && S_ISCHR(metadata.st_mode));
    assert(major(metadata.st_rdev) == 1 && minor(metadata.st_rdev) == 3);
    assert(terminate_process(created.process) == ERROR_NONE);

    assert(snprintf(path, sizeof(path), "%s/dev", root) > 0);
    assert(rmdir(path) == 0);
    assert(rmdir(root) == 0);
}

/** Whether this unprivileged user may create user and mount namespaces. */
static bool can_create_user_namespace(void)
{
    pid_t probe = fork();
    int status;

    assert(probe >= 0);
    if (probe == 0)
        _exit(unshare(CLONE_NEWUSER | CLONE_NEWNS) == 0 ? 0 : 1);
    assert(waitpid(probe, &status, 0) == probe);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/** User namespace creation, ID mapping and its validation rules. */
static void test_process_creates_user_namespace(void)
{
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/", .namespaces = DP_NAMESPACE_USER};
    struct process_request request = {.settings = settings, .rootfs = "/"};

    if (geteuid() != 0) {
        /* Rootless: map container root onto our own unprivileged user. */
        if (can_create_user_namespace())
            check_user_namespace((struct id_mapping){0, geteuid(), 1},
                                 (long)geteuid());
        return;
    }
    /* Container root is our own root, so this works in a nested namespace too. */
    check_user_namespace((struct id_mapping){0, 0, 1}, 0);
    if (running_in_initial_user_namespace())
        check_user_namespace((struct id_mapping){0, 100000, 65536}, 100000);

    /* A user namespace needs both maps, and maps need a user namespace. */
    assert(create_process(request).error == ERROR_NAMESPACE_CONFIG);
    request.settings.namespaces = DP_NAMESPACE_MOUNT;
    request.settings.uid_maps[0] = (struct id_mapping){0, 0, 1};
    request.settings.uid_map_count = 1;
    request.settings.gid_maps[0] = (struct id_mapping){0, 0, 1};
    request.settings.gid_map_count = 1;
    assert(create_process(request).error == ERROR_NAMESPACE_CONFIG);
    request.settings.namespaces = DP_NAMESPACE_USER;
    request.settings.gid_map_count = 0;
    assert(create_process(request).error == ERROR_NAMESPACE_CONFIG);
    /* Joined namespaces would belong to the wrong user namespace. */
    request.settings.gid_map_count = 1;
    request.settings.joins[0] = (struct namespace_join){
        DP_NAMESPACE_NETWORK, "/proc/self/ns/net"};
    request.settings.join_count = 1;
    assert(create_process(request).error == ERROR_NAMESPACE_CONFIG);
}

/** Write one text value to a proc file; used by a helper process. */
static void write_proc_text(const char *path, const char *text)
{
    int descriptor = open(path, O_WRONLY);

    if (descriptor < 0 || write(descriptor, text, strlen(text)) < 0)
        _exit(3);
    close(descriptor);
}

/** A container may join a user namespace that already exists. */
static void test_process_joins_user_namespace(void)
{
    char root[] = "/tmp/yaoci-userjoin.XXXXXX";
    char path[PATH_MAX];
    char map[64];
    char helper_user[64];
    char child_user[64];
    char own_user[64];
    char *arguments[] = {"/not-started", NULL};
    struct process_request request = {0};
    struct process_result created;
    int ready[2];
    pid_t helper;
    ssize_t length;
    char byte;

    if (geteuid() != 0 && !can_create_user_namespace())
        return;
    assert(pipe(ready) == 0);
    helper = fork();
    assert(helper >= 0);
    if (helper == 0) {
        /* Read our IDs first: they read as 65534 once the namespace is new. */
        unsigned uid = (unsigned)geteuid();
        unsigned gid = (unsigned)getegid();

        /* Create a namespace that maps its root onto our own identity. */
        if (unshare(CLONE_NEWUSER) == -1)
            _exit(2);
        write_proc_text("/proc/self/setgroups", "deny");
        snprintf(map, sizeof(map), "0 %u 1\n", uid);
        write_proc_text("/proc/self/uid_map", map);
        snprintf(map, sizeof(map), "0 %u 1\n", gid);
        write_proc_text("/proc/self/gid_map", map);
        if (write(ready[1], "x", 1) != 1)
            _exit(4);
        pause();
        _exit(0);
    }
    /* Drop our copy so a helper that dies early ends the read instead of hanging. */
    assert(close(ready[1]) == 0);
    assert(read(ready[0], &byte, 1) == 1);
    assert(mkdtemp(root) != NULL);
    assert(snprintf(path, sizeof(path), "/proc/%lld/ns/user",
                    (long long)helper) > 0);
    request.rootfs = root;
    request.settings = (struct process_settings){
        .arguments = arguments,
        .directory = "/",
        .namespaces = DP_NAMESPACE_MOUNT,
        .joins = {{DP_NAMESPACE_USER, path}},
        .join_count = 1};
    created = create_process(request);
    assert(created.error == ERROR_NONE);

    /* The container sits in the helper's namespace, as its root. */
    length = readlink(path, helper_user, sizeof(helper_user) - 1);
    assert(length > 0);
    helper_user[length] = '\0';
    assert(snprintf(path, sizeof(path), "/proc/%lld/ns/user",
                    (long long)created.process.id) > 0);
    length = readlink(path, child_user, sizeof(child_user) - 1);
    assert(length > 0);
    child_user[length] = '\0';
    length = readlink("/proc/self/ns/user", own_user, sizeof(own_user) - 1);
    assert(length > 0);
    own_user[length] = '\0';
    assert(strcmp(child_user, helper_user) == 0);
    assert(strcmp(child_user, own_user) != 0);
    assert(status_id(created.process.id, "Uid:") == (long)geteuid());
    assert(terminate_process(created.process) == ERROR_NONE);

    assert(kill(helper, SIGKILL) == 0);
    assert(waitpid(helper, NULL, 0) == helper);
    assert(close(ready[0]) == 0);
    assert(rmdir(root) == 0);
}

void test_process_suite(void)
{
    test_run_hook();
    test_create_runs_hooks();
    test_process_creates_user_namespace();
    test_process_joins_user_namespace();
    assert(dp_check_kernel_support() == ERROR_NONE);
    assert(error_message(ERROR_KERNEL_UNSUPPORTED) != NULL);
    test_process_operations_complete_the_lifecycle();
    test_process_rejects_invalid_systemd_scope();
    test_process_rejects_shared_hostname();
    test_process_applies_hostname();
    test_process_enters_rootfs();
    test_missing_process_directory_is_reported();
    test_process_applies_directory_and_environment();
    test_process_applies_user_and_groups();
    test_process_applies_limits_and_privileges();
    test_process_reports_setup_failure_detail();
    test_process_applies_oom_score_adjustment();
    test_process_applies_capabilities();
    test_process_applies_nonroot_capabilities();
    test_terminal_process_is_created();
    test_process_uses_standard_device_links();
    test_process_inherits_standard_output();
    test_process_preserves_requested_descriptors();
    test_process_reports_execution_failure();
    test_pid_namespace_process_reaches_created_state();
    test_process_applies_filesystem_mounts();
    test_bind_keeps_source_restrictions();
    test_mount_destination_symlinks();
    test_process_applies_path_rules();
    test_process_applies_readonly_root();
    test_process_applies_sysctls();
    test_wait_for_process_exit();
    test_process_handle_identity();
    test_terminate_foreign_process();
    test_process_enters_root_by_pivot();
    test_process_joins_namespaces();
    test_process_applies_scheduling();
    test_process_reports_mount_failure_context();
    test_configured_device_nodes();
    test_standard_device_links();
}
