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
    char invalid_root[PATH_MAX];
    char pid_path[PATH_MAX];
    char pidfd_path[PATH_MAX];
    char pid_text[32] = {0};
    struct global_options global = {0};
    struct create_options create = {
        .bundle = "tests/fixtures/sleep", .container_id = "command-test"};
    struct start_options start = {"command-test"};
    struct kill_options kill = {.container_id = "command-test",
                                .signal = "TERM"};
    struct delete_options delete = {"command-test", false};
    struct dp_socket_result listener;
    struct dp_socket_result connection;
    struct dp_descriptor_result pidfd;
    struct pollfd event;

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(debug_path, sizeof(debug_path), "%s/debug", temporary_root) >
           0);
    assert(snprintf(invalid_root, sizeof(invalid_root), "%s/not-a-directory",
                    temporary_root) > 0);
    assert(snprintf(pid_path, sizeof(pid_path), "%s/container.pid",
                    temporary_root) > 0);
    assert(snprintf(pidfd_path, sizeof(pidfd_path), "%s/pidfd.sock",
                    temporary_root) > 0);
    create.pid_file = pid_path;
    assert(configure_debug_capture(debug_path, 0, NULL) == ERROR_NONE);
    assert(unlink(debug_path) == 0);
    assert(mkdir(debug_path, 0700) == 0);
    global.root = temporary_root;
    if (geteuid() != 0) {
        assert(cmd_create(&global, &create) == 125);
        assert(access(pid_path, F_OK) == -1 && errno == ENOENT);
        assert(rmdir(debug_path) == 0);
        assert(rmdir(temporary_root) == 0);
        return;
    }
    create.pidfd_socket = pidfd_path;
    assert(cmd_create(&global, &create) == 125);
    assert(access(pid_path, F_OK) == -1 && errno == ENOENT);
    listener = dp_socket_listen((struct dp_socket_options){
        .path = pidfd_path, .permissions = 0600});
    assert(listener.error == ERROR_NONE);
    assert(cmd_create(&global, &create) == 0);
    connection = dp_socket_accept(listener.socket);
    assert(connection.error == ERROR_NONE);
    pidfd = dp_socket_receive_fd(connection.socket);
    assert(pidfd.error == ERROR_NONE);
    assert(strcmp(pidfd.name, "init") == 0);
    event = (struct pollfd){.fd = pidfd.descriptor, .events = POLLIN};
    assert(poll(&event, 1, 0) == 0);
    assert(close(pidfd.descriptor) == 0);
    assert(dp_socket_close(connection.socket) == ERROR_NONE);
    assert(dp_socket_close(listener.socket) == ERROR_NONE);
    create.pidfd_socket = NULL;
    {
        struct state_session session =
            open_state(global.root, create.container_id);
        int descriptor = open(pid_path, O_RDONLY);

        assert(session.error == ERROR_NONE);
        assert(descriptor >= 0);
        assert(read(descriptor, pid_text, sizeof(pid_text) - 1) > 0);
        assert(strtol(pid_text, NULL, 10) == (long)session.state.process.id);
        assert(close(descriptor) == 0);
        close_state(&session);
    }
    /* A created container that never started deletes without --force. */
    assert(cmd_delete(&global, &delete) == 0);
    assert(unlink(pid_path) == 0);
    assert(cmd_create(&global, &create) == 0);
    assert(cmd_start(&global, &start) == 0);
    assert(cmd_delete(&global, &delete) == 125);
    assert(cmd_kill(&global, &kill) == 0);
    delete.force = true;
    assert(cmd_delete(&global, &delete) == 0);
    assert(unlink(pid_path) == 0);
    {
        int descriptor = open(invalid_root, O_WRONLY | O_CREAT | O_EXCL, 0600);

        assert(descriptor >= 0);
        assert(close(descriptor) == 0);
    }
    global.root = invalid_root;
    assert(cmd_create(&global, &create) == 125);
    assert(access(pid_path, F_OK) == -1 && errno == ENOENT);
    assert(unlink(invalid_root) == 0);
    assert(rmdir(debug_path) == 0);
    assert(rmdir(temporary_root) == 0);
}

static void test_start_keeps_failed_execution_out_of_running_state(void)
{
    char temporary_root[] = "/tmp/yaoci-start-failure.XXXXXX";
    char *arguments[] = {"/yaoci-executable-that-does-not-exist", NULL};
    struct process_settings settings = {
        .arguments = arguments, .directory = "/"};
    struct process_request request = {.settings = settings, .rootfs = "/"};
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
                      created.process, created.cgroup,
                      created.execution_channel) ==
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

/** Read the single-letter state of a process from /proc, or '?' if gone. */
static char process_state_letter(long process)
{
    char path[64];
    char text[256] = {0};
    char *close_paren;
    int descriptor;

    assert(snprintf(path, sizeof(path), "/proc/%ld/stat", process) > 0);
    descriptor = open(path, O_RDONLY);
    if (descriptor < 0)
        return '?';
    assert(read(descriptor, text, sizeof(text) - 1) > 0);
    assert(close(descriptor) == 0);
    close_paren = strrchr(text, ')');
    return close_paren != NULL ? close_paren[2] : '?';
}

/** Forced DELETE must clean up descendants that outlive the container's init. */
static void test_delete_cleans_up_after_init_exits(void)
{
    char temporary_root[] = "/tmp/yaoci-orphan.XXXXXX";
    const char *cgroup_path = "/sys/fs/cgroup/yaoci-orphan-test";
    char procs[PATH_MAX];
    char byte;
    struct global_options global = {0};
    struct create_options create = {
        .bundle = "tests/fixtures/orphan", .container_id = "orphan-test"};
    struct start_options start = {"orphan-test"};
    struct delete_options delete = {"orphan-test", true};
    struct state_session session;
    long init;
    int descriptor;
    int waited;

    if (geteuid() != 0 || !running_in_initial_user_namespace())
        return;
    assert(mkdtemp(temporary_root) != NULL);
    global.root = temporary_root;
    assert(cmd_create(&global, &create) == 0);
    session = open_state(global.root, create.container_id);
    assert(session.error == ERROR_NONE);
    init = (long)session.state.process.id;
    close_state(&session);
    assert(cmd_start(&global, &start) == 0);

    /* Init backgrounds a sleep and exits; wait until it is a zombie. */
    for (waited = 0; waited < 100 && process_state_letter(init) != 'Z';
         waited++)
        usleep(20000);
    assert(process_state_letter(init) == 'Z');
    assert(snprintf(procs, sizeof(procs), "%s/cgroup.procs", cgroup_path) > 0);
    descriptor = open(procs, O_RDONLY);
    assert(descriptor >= 0);
    assert(read(descriptor, &byte, 1) == 1); /* the orphaned sleep remains */
    assert(close(descriptor) == 0);

    assert(cmd_delete(&global, &delete) == 0);
    assert(access(cgroup_path, F_OK) == -1 && errno == ENOENT);
    assert(process_state_letter(init) == '?');
    assert(rmdir(temporary_root) == 0);
}

void test_command_suite(void)
{
    test_commands_complete_the_container_lifecycle();
    test_start_keeps_failed_execution_out_of_running_state();
    test_delete_cleans_up_after_init_exits();
}
