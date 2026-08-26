#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
    enum error_code error = ERROR_NONE;

    assert(oci_config_load_bundle("/path/that/does/not/exist", &config,
                                  &error) == -1);
    assert(config == NULL);
    assert(error == ERROR_BUNDLE_OPEN);
}

static void test_oci_config_is_loaded(void)
{
    oci_config *config = NULL;
    enum error_code error = ERROR_NONE;

    assert(oci_config_load_bundle("tests/fixtures", &config, &error) == 0);
    assert(error == ERROR_NONE);
    assert(strcmp(oci_config_version(config), "1.0.2") == 0);
    assert(strcmp(oci_config_rootfs(config), "rootfs") == 0);
    assert(oci_config_validate_linux(config, &error) == 0);
    assert(error == ERROR_NONE);

    oci_config_free(config);
}

static void test_incomplete_oci_config_is_rejected(void)
{
    oci_config *config = NULL;
    enum error_code error = ERROR_NONE;

    assert(oci_config_load_bundle("tests/fixtures/missing-process", &config,
                                  &error) == 0);
    assert(oci_config_validate_linux(config, &error) == -1);
    assert(error == ERROR_PROCESS_REQUIRED);

    oci_config_free(config);
}

static void test_container_state_round_trip(void)
{
    char temporary_root[] = "/tmp/yaoci-state.XXXXXX";
    struct container_state written;
    struct container_state loaded;
    bool changed;

    assert(mkdtemp(temporary_root) != NULL);
    container_state_init(&written);
    written.id = "test-container";
    written.bundle = "/tmp/bundle";
    written.pid = 0;
    written.status = CONTAINER_STOPPED;
    assert(container_state_create(temporary_root, &written) == 0);

    container_state_init(&loaded);
    assert(container_state_load(temporary_root, "test-container", &loaded) == 0);
    assert(loaded.status == CONTAINER_STOPPED);
    assert(loaded.pid == 0);
    assert(strcmp(loaded.bundle, "/tmp/bundle") == 0);
    assert(container_state_reconcile(&loaded, &changed) == 0);
    assert(!changed);
    assert(container_state_delete(temporary_root, "test-container") == 0);
    assert(rmdir(temporary_root) == 0);
    container_state_reset(&loaded);

    errno = 0;
    assert(container_state_load(temporary_root, "../invalid", &loaded) == -1);
    assert(errno == EINVAL);
}

int main(void)
{
    test_version_is_available();
    test_command_parsing();
    test_invalid_oci_config_is_rejected();
    test_oci_config_is_loaded();
    test_incomplete_oci_config_is_rejected();
    test_container_state_round_trip();
    return 0;
}
