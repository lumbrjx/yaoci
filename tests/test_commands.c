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
        /* The capture path lives on this stack; stop using it before returning. */
    assert(configure_debug_capture(NULL, 0, NULL) == ERROR_NONE);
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
    /* No cgroup and no PID namespace: forced DELETE cannot prove cleanup. */
    delete.force = true;
    assert(cmd_delete(&global, &delete) == 125);
    {
        struct state_session kept = open_state(global.root, delete.container_id);

        assert(kept.error == ERROR_NONE);
        assert(check_process(kept.state.process).status == PROCESS_ALIVE);
        close_state(&kept);
    }
    assert(cmd_kill(&global, &kill) == 0);
    {
        struct state_session gone = open_state(global.root, delete.container_id);
        int waited;

        assert(gone.error == ERROR_NONE);
        for (waited = 0; waited < 100 &&
             check_process(gone.state.process).status != PROCESS_GONE;
             waited++)
            usleep(20000);
        close_state(&gone);
    }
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
    /* The capture path lives on this stack; stop using it before returning. */
    assert(configure_debug_capture(NULL, 0, NULL) == ERROR_NONE);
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

/** Write a bundle whose hooks append their name to <directory>/log. */
static void write_hook_bundle(const char *bundle, const char *directory,
                              const char *start_container_script,
                              const char *poststart_script)
{
    char path[PATH_MAX];
    char config[4096];
    int length;
    int descriptor;

    char start_expanded[512];
    char poststart_expanded[512];

    assert(snprintf(start_expanded, sizeof(start_expanded),
                    start_container_script, directory) > 0);
    assert(snprintf(poststart_expanded, sizeof(poststart_expanded),
                    poststart_script, directory) > 0);
    assert(snprintf(path, sizeof(path), "%s/config.json", bundle) > 0);
    length = snprintf(
        config, sizeof(config),
        "{\"ociVersion\":\"1.0.2\","
        "\"process\":{\"terminal\":false,\"args\":[\"/bin/sleep\",\"30\"],"
        "\"cwd\":\"/\"},\"root\":{\"path\":\"/\"},\"hooks\":{"
        "\"createRuntime\":[{\"path\":\"/bin/sh\",\"args\":[\"sh\",\"-c\","
        "\"echo createRuntime >> %s/log\"]}],"
        "\"startContainer\":[{\"path\":\"/bin/sh\",\"args\":[\"sh\",\"-c\","
        "\"%s\"]}],"
        "\"poststart\":[{\"path\":\"/bin/sh\",\"args\":[\"sh\",\"-c\","
        "\"%s\"]}],"
        "\"poststop\":[{\"path\":\"/bin/sh\",\"args\":[\"sh\",\"-c\","
        "\"echo poststop >> %s/log\"]}]}}",
        directory, start_expanded, poststart_expanded, directory);
    assert(length > 0 && (size_t)length < sizeof(config));
    descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(descriptor >= 0);
    assert(write(descriptor, config, (size_t)length) == length);
    assert(close(descriptor) == 0);
}

/** Wait until the container's init has exited and been collected. */
static void wait_until_gone(const char *root, const char *id)
{
    struct state_session session = open_state(root, id);
    int waited;

    assert(session.error == ERROR_NONE);
    for (waited = 0; waited < 100 &&
         check_process(session.state.process).status != PROCESS_GONE;
         waited++)
        usleep(20000);
    close_state(&session);
}

/** Read a whole small file, or return an empty string when it is missing. */
static void read_log(const char *directory, char *text, size_t size)
{
    char path[PATH_MAX];
    int descriptor;
    ssize_t length;

    assert(snprintf(path, sizeof(path), "%s/log", directory) > 0);
    text[0] = '\0';
    descriptor = open(path, O_RDONLY);
    if (descriptor < 0)
        return;
    length = read(descriptor, text, size - 1);
    assert(length >= 0);
    text[length] = '\0';
    assert(close(descriptor) == 0);
}

/** Lifecycle hooks run at the right commands and in the right order. */
static void test_commands_run_lifecycle_hooks(void)
{
    char directory[] = "/tmp/yaoci-hook-commands.XXXXXX";
    char bundle[PATH_MAX];
    char log_path[PATH_MAX];
    char text[256];
    struct global_options global = {0};
    struct create_options create = {.container_id = "hooked"};
    struct start_options start = {"hooked"};
    struct kill_options kill = {.container_id = "hooked", .signal = "TERM"};
    struct delete_options delete = {"hooked", false};

    if (geteuid() != 0)
        return;
    assert(mkdtemp(directory) != NULL);
    assert(snprintf(bundle, sizeof(bundle), "%s/bundle", directory) > 0);
    assert(snprintf(log_path, sizeof(log_path), "%s/log", directory) > 0);
    assert(mkdir(bundle, 0700) == 0);
    global.root = directory;
    create.bundle = bundle;

    /* Every hook runs once, in lifecycle order. */
    write_hook_bundle(bundle, directory, "echo startContainer >> %s/log",
                      "echo poststart >> %s/log");
    assert(cmd_create(&global, &create) == 0);
    assert(cmd_start(&global, &start) == 0);
    assert(cmd_kill(&global, &kill) == 0);
    wait_until_gone(global.root, "hooked");
    assert(cmd_delete(&global, &delete) == 0);
    read_log(directory, text, sizeof(text));
    assert(strcmp(text, "createRuntime\nstartContainer\npoststart\npoststop\n") ==
           0);
    assert(unlink(log_path) == 0);

    /* A failing startContainer hook fails START and stops the container. */
    write_hook_bundle(bundle, directory, "exit 1", "echo poststart >> %s/log");
    assert(cmd_create(&global, &create) == 0);
    assert(cmd_start(&global, &start) == 125);
    read_log(directory, text, sizeof(text));
    assert(strcmp(text, "createRuntime\n") == 0);
    assert(cmd_delete(&global, &delete) == 0);
    assert(unlink(log_path) == 0);

    /* A failing poststart hook is reported but START still succeeds. */
    write_hook_bundle(bundle, directory, "echo startContainer >> %s/log",
                      "exit 1");
    assert(cmd_create(&global, &create) == 0);
    assert(cmd_start(&global, &start) == 0);
    assert(cmd_kill(&global, &kill) == 0);
    wait_until_gone(global.root, "hooked");
    assert(cmd_delete(&global, &delete) == 0);
    assert(unlink(log_path) == 0);

    assert(snprintf(log_path, sizeof(log_path), "%s/config.json", bundle) > 0);
    assert(unlink(log_path) == 0);
    assert(rmdir(bundle) == 0);
    assert(rmdir(directory) == 0);
}

void test_command_suite(void)
{
    test_commands_complete_the_container_lifecycle();
    test_start_keeps_failed_execution_out_of_running_state();
    test_delete_cleans_up_after_init_exits();
    test_commands_run_lifecycle_hooks();
}
