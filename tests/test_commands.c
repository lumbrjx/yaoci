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
#include "socket_manager.h"
#include "state.h"
#include "yaoci/errors.h"
#include "yaoci/oci_config.h"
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

void test_command_suite(void)
{
    test_commands_complete_the_container_lifecycle();
}
