#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "logging.h"
#include "ops.h"
#include "parse.h"
#include "state.h"
#include "yaoci/errors.h"
#include "yaoci/oci_config.h"
#include "yaoci/runtime.h"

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
    char *delete_argv[] = {"yaoci", "delete", "--force", "id"};
    char *docker_create_argv[] = {
        "yaoci", "--root", "/run/containerd/runc/moby", "--log",
        "/run/containerd/log.json", "--log-format", "json", "create",
        "--bundle", "bundle", "--pid-file", "/run/containerd/pid", "id"};

    assert(parse_command_line(5, create_argv, &request, &error) == 0);
    assert(request.command == COMMAND_CREATE);
    assert(strcmp(request.global.root, "/run/yaoci") == 0);
    assert(strcmp(request.options.create.bundle, "bundle") == 0);
    assert(strcmp(request.options.create.container_id, "id") == 0);

    assert(parse_command_line(13, docker_create_argv, &request, &error) == 0);
    assert(request.command == COMMAND_CREATE);
    assert(strcmp(request.global.root, "/run/containerd/runc/moby") == 0);
    assert(strcmp(request.global.log_path, "/run/containerd/log.json") == 0);
    assert(strcmp(request.global.log_format, "json") == 0);
    assert(strcmp(request.options.create.bundle, "bundle") == 0);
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

    assert(parse_command_line(4, delete_argv, &request, &error) == 0);
    assert(request.command == COMMAND_DELETE);
    assert(request.options.delete.force);

    assert(parse_command_line(1, create_argv, &request, &error) == 0);
    assert(request.command == COMMAND_HELP);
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

static void test_container_state_round_trip(void)
{
    char temporary_root[] = "/tmp/yaoci-state.XXXXXX";
    struct process_identity process = {123, 456};
    struct container_state written;
    struct container_state loaded;

    assert(mkdtemp(temporary_root) != NULL);
    assert(init_state(&written, "test-container", "/tmp/bundle", process) ==
           ERROR_NONE);
    assert(add_state(temporary_root, &written) == ERROR_NONE);
    assert(load_state(temporary_root, "test-container", &loaded) == ERROR_NONE);
    assert(loaded.status == CONTAINER_CREATED);
    assert(loaded.process.id == 123);
    assert(!sync_state(&loaded, PROCESS_ALIVE));
    assert(sync_state(&loaded, PROCESS_GONE));
    assert(loaded.status == CONTAINER_STOPPED);
    assert(save_state(temporary_root, &loaded) == ERROR_NONE);
    assert(remove_state(temporary_root, "test-container") == ERROR_NONE);
    assert(load_state(temporary_root, "../invalid", &loaded) == ERROR_STATE_ID);
    assert(rmdir(temporary_root) == 0);
}

static void test_process_operations_complete_the_lifecycle(void)
{
    char *arguments[] = {"/bin/sleep", "30", NULL};
    struct process_settings settings = {
        .arguments = arguments, .environment = NULL, .directory = "/"};
    struct process_identity process;
    enum process_status status;

    if (geteuid() != 0) {
        assert(create_process(settings, "/", &process) ==
               ERROR_ROOTFS_ENTER);
        return;
    }

    assert(create_process(settings, "/", &process) == ERROR_NONE);
    assert(check_process(&process, &status) == ERROR_NONE);
    assert(status == PROCESS_ALIVE);
    assert(start_process(&process) == ERROR_NONE);
    assert(signal_process(&process, "not-a-signal") == ERROR_SIGNAL_INVALID);
    assert(signal_process(&process, "TERM") == ERROR_NONE);
    assert(terminate_process(&process) == ERROR_NONE);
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
    struct process_identity process;
    ssize_t length;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    assert(create_process(settings, temporary_root, &process) == ERROR_NONE);
    assert(snprintf(process_root, sizeof(process_root), "/proc/%lld/root",
                    (long long)process.id) > 0);
    length = readlink(process_root, observed_root, sizeof(observed_root) - 1);
    assert(length > 0);
    observed_root[length] = '\0';
    assert(realpath(temporary_root, expected_root) != NULL);
    assert(strcmp(observed_root, expected_root) == 0);
    assert(terminate_process(&process) == ERROR_NONE);
    assert(rmdir(temporary_root) == 0);
}

static void test_missing_process_directory_is_reported(void)
{
    char temporary_root[] = "/tmp/yaoci-cwd.XXXXXX";
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments, .environment = NULL, .directory = "/missing"};
    struct process_identity process;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    assert(create_process(settings, temporary_root, &process) ==
           ERROR_PROCESS_CWD);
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
    struct process_identity process;
    enum process_status status = PROCESS_ALIVE;
    enum error_code error;
    FILE *stream;
    ssize_t length;
    int attempt;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    assert(setenv("YAOCI_PARENT_ONLY", "not-inherited", 1) == 0);
    error = create_process(settings, "/", &process);
    assert(unsetenv("YAOCI_PARENT_ONLY") == 0);
    assert(error == ERROR_NONE);
    assert(snprintf(process_cwd, sizeof(process_cwd), "/proc/%lld/cwd",
                    (long long)process.id) > 0);
    length = readlink(process_cwd, observed_cwd, sizeof(observed_cwd) - 1);
    assert(length > 0);
    observed_cwd[length] = '\0';
    assert(strcmp(observed_cwd, temporary_root) == 0);
    assert(start_process(&process) == ERROR_NONE);
    for (attempt = 0; attempt < 500 && status == PROCESS_ALIVE; attempt++) {
        assert(check_process(&process, &status) == ERROR_NONE);
        if (status == PROCESS_ALIVE)
            assert(nanosleep(&pause, NULL) == 0);
    }
    assert(status == PROCESS_GONE);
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
    struct process_identity process;
    enum error_code error;

    if (geteuid() != 0)
        return;
    error = create_process(settings, "/", &process);
    if (!groups_can_be_set()) {
        assert(error == ERROR_PROCESS_GROUPS);
        return;
    }
    assert(error == ERROR_NONE);
    assert_process_user(process.id);
    assert(terminate_process(&process) == ERROR_NONE);
}

static void test_terminal_is_rejected(void)
{
    char *arguments[] = {"/not-started", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/", .terminal = true};
    struct process_identity process;

    assert(create_process(settings, "/", &process) ==
           ERROR_TERMINAL_UNSUPPORTED);
}

static void test_process_inherits_standard_output(void)
{
    char output[64];
    char *arguments[] = {"/bin/sh", "-c", "printf pipe-ok", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/"};
    struct process_identity process;
    struct pollfd ready = {0};
    int output_pipe[2];
    int saved_stdout;
    enum error_code error;
    ssize_t length;

    if (geteuid() != 0)
        return;
    assert(pipe2(output_pipe, O_CLOEXEC) == 0);
    saved_stdout = dup(STDOUT_FILENO);
    assert(saved_stdout != -1);
    assert(dup2(output_pipe[1], STDOUT_FILENO) == STDOUT_FILENO);
    assert(fcntl(STDOUT_FILENO, F_SETFD, FD_CLOEXEC) == 0);
    assert(close(output_pipe[1]) == 0);
    error = create_process(settings, "/", &process);
    assert(dup2(saved_stdout, STDOUT_FILENO) == STDOUT_FILENO);
    assert(close(saved_stdout) == 0);
    assert(error == ERROR_NONE);
    assert(start_process(&process) == ERROR_NONE);
    ready.fd = output_pipe[0];
    ready.events = POLLIN;
    assert(poll(&ready, 1, 5000) == 1);
    length = read(output_pipe[0], output, sizeof(output) - 1);
    assert(length > 0);
    output[length] = '\0';
    assert(strcmp(output, "pipe-ok") == 0);
    assert(close(output_pipe[0]) == 0);
    assert(terminate_process(&process) == ERROR_NONE);
}

static void test_commands_complete_the_container_lifecycle(void)
{
    char temporary_root[] = "/tmp/yaoci-commands.XXXXXX";
    char debug_path[PATH_MAX];
    struct global_options global = {0};
    struct create_options create = {"tests/fixtures/sleep", "command-test"};
    struct start_options start = {"command-test"};
    struct kill_options kill = {"command-test", "TERM"};
    struct delete_options delete = {"command-test", false};

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(debug_path, sizeof(debug_path), "%s/debug", temporary_root) >
           0);
    assert(configure_debug_capture(debug_path, 0, NULL) == 0);
    assert(unlink(debug_path) == 0);
    assert(mkdir(debug_path, 0700) == 0);
    global.root = temporary_root;
    if (geteuid() != 0) {
        assert(create_command(&global, &create) == 125);
        assert(rmdir(debug_path) == 0);
        assert(rmdir(temporary_root) == 0);
        return;
    }
    assert(create_command(&global, &create) == 0);
    assert(start_command(&global, &start) == 0);
    assert(delete_command(&global, &delete) == 125);
    assert(kill_command(&global, &kill) == 0);
    delete.force = true;
    assert(delete_command(&global, &delete) == 0);
    assert(rmdir(debug_path) == 0);
    assert(rmdir(temporary_root) == 0);
}

int main(void)
{
    test_version_is_available();
    test_command_parsing();
    test_invalid_config_is_rejected();
    test_config_is_loaded();
    test_rootfs_cannot_escape_bundle();
    test_incomplete_config_is_rejected();
    test_container_state_round_trip();
    test_process_operations_complete_the_lifecycle();
    test_process_enters_rootfs();
    test_missing_process_directory_is_reported();
    test_process_applies_directory_and_environment();
    test_process_applies_user_and_groups();
    test_terminal_is_rejected();
    test_process_inherits_standard_output();
    test_commands_complete_the_container_lifecycle();
    return 0;
}
