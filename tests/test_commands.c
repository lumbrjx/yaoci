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
#include "parse.h"
#include "yaoci/dp.h"
#include "state.h"
#include "yaoci/errors.h"
#include "yaoci/oci_config.h"
#include "yaoci/process.h"
#include "yaoci/runtime.h"

#include "tests.h"

static void test_commands_complete_the_container_lifecycle(void)
{
    char temporary_root[] = "/tmp/yaoci-commands.XXXXXX";
    char debug_path[PATH_MAX];
    struct global_options global = {0};
    struct create_options create = {
        .bundle = "tests/fixtures/sleep", .container_id = "command-test"};
    struct start_options start = {"command-test"};
    struct kill_options kill = {"command-test", "TERM"};
    struct delete_options delete = {"command-test", false};

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(debug_path, sizeof(debug_path), "%s/debug", temporary_root) >
           0);
    assert(configure_debug_capture(debug_path, 0, NULL) == ERROR_NONE);
    assert(unlink(debug_path) == 0);
    assert(mkdir(debug_path, 0700) == 0);
    global.root = temporary_root;
    if (geteuid() != 0) {
        assert(cmd_create(&global, &create) == 125);
        assert(rmdir(debug_path) == 0);
        assert(rmdir(temporary_root) == 0);
        return;
    }
    assert(cmd_create(&global, &create) == 0);
    assert(cmd_start(&global, &start) == 0);
    assert(cmd_delete(&global, &delete) == 125);
    assert(cmd_kill(&global, &kill) == 0);
    delete.force = true;
    assert(cmd_delete(&global, &delete) == 0);
    assert(rmdir(debug_path) == 0);
    assert(rmdir(temporary_root) == 0);
}

static void test_start_keeps_failed_execution_out_of_running_state(void)
{
    char temporary_root[] = "/tmp/yaoci-start-failure.XXXXXX";
    char *arguments[] = {"/yaoci-executable-that-does-not-exist", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/"};
    struct process_request request = {settings, "/"};
    struct global_options global = {0};
    struct start_options start = {"failed-start"};
    struct process_result created;
    struct container_state state;
    struct state_session session;

    if (geteuid() != 0)
        return;
    assert(mkdtemp(temporary_root) != NULL);
    global.root = temporary_root;
    created = create_process(request);
    assert(created.error == ERROR_NONE);
    assert(init_state(&state, start.container_id, "/tmp/bundle",
                      created.process, created.execution_channel) ==
           ERROR_NONE);
    assert(add_state(global.root, &state) == ERROR_NONE);
    assert(cmd_start(&global, &start) == 125);
    session = open_state(global.root, start.container_id);
    assert(session.error == ERROR_NONE);
    assert(session.state.status == CONTAINER_STOPPED);
    assert(delete_state(&session) == ERROR_NONE);
    close_state(&session);
    assert(rmdir(temporary_root) == 0);
}

void test_command_suite(void)
{
    test_commands_complete_the_container_lifecycle();
    test_start_keeps_failed_execution_out_of_running_state();
}
