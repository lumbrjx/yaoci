#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static void test_invalid_oci_config_is_rejected(void)
{
    oci_config *config = NULL;
    assert(load_oci_config("/path/that/does/not/exist", &config) ==
           ERROR_BUNDLE_OPEN);
    assert(config == NULL);
}

static void test_oci_config_is_loaded(void)
{
    oci_config *config = NULL;
    assert(load_oci_config("tests/fixtures", &config) == ERROR_NONE);
    assert(strcmp(oci_version(config), "1.0.2") == 0);
    assert(strcmp(oci_rootfs(config), "rootfs") == 0);
    assert(validate_oci_config(config) == ERROR_NONE);

    free_oci_config(config);
}

static void test_incomplete_oci_config_is_rejected(void)
{
    oci_config *config = NULL;
    assert(load_oci_config("tests/fixtures/missing-process", &config) ==
           ERROR_NONE);
    assert(validate_oci_config(config) == ERROR_PROCESS_REQUIRED);

    free_oci_config(config);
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
    struct process_identity process;
    enum process_status status;

    assert(create_process(arguments, &process) == ERROR_NONE);
    assert(check_process(&process, &status) == ERROR_NONE);
    assert(status == PROCESS_ALIVE);
    assert(start_process(&process) == ERROR_NONE);
    assert(signal_process(&process, "not-a-signal") == ERROR_SIGNAL_INVALID);
    assert(signal_process(&process, "TERM") == ERROR_NONE);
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
    test_invalid_oci_config_is_rejected();
    test_oci_config_is_loaded();
    test_incomplete_oci_config_is_rejected();
    test_container_state_round_trip();
    test_process_operations_complete_the_lifecycle();
    test_commands_complete_the_container_lifecycle();
    return 0;
}
