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
#include "yaoci/dp.h"
#include "state.h"
#include "yaoci/errors.h"
#include "yaoci/oci_config.h"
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
    assert(init_state(&written, "test-container", "/tmp/bundle", process, 7) ==
           ERROR_NONE);
    assert(add_state(temporary_root, &written) == ERROR_NONE);
    assert(load_state(temporary_root, "test-container", &loaded) == ERROR_NONE);
    assert(loaded.status == CONTAINER_CREATED);
    assert(loaded.process.id == 123);
    assert(loaded.execution_channel == 7);
    assert(!sync_state(&loaded, PROCESS_ALIVE));
    assert(sync_state(&loaded, PROCESS_GONE));
    assert(loaded.status == CONTAINER_STOPPED);
    assert(save_state(temporary_root, &loaded) == ERROR_NONE);
    assert(remove_state(temporary_root, "test-container") == ERROR_NONE);
    assert(load_state(temporary_root, "../invalid", &loaded) == ERROR_STATE_ID);
    assert(rmdir(temporary_root) == 0);
}

void test_basic_suite(void)
{
    test_version_is_available();
    test_command_parsing();
    test_invalid_config_is_rejected();
    test_config_is_loaded();
    test_rootfs_cannot_escape_bundle();
    test_incomplete_config_is_rejected();
    test_container_state_round_trip();
}
