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

/** Return whether the current user namespace permits socket creation. */
static bool socket_namespace_is_available(void)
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

static void test_socket_manager(void)
{
    char temporary_root[] = "/tmp/yaoci-socket.XXXXXX";
    char socket_path[PATH_MAX];
    char received[16];
    char descriptor_byte;
    struct dp_socket_options options = {.permissions = 0600};
    struct dp_socket_result listener;
    struct dp_socket_result client;
    struct dp_socket_result peer;
    struct dp_socket_result configured;
    struct dp_socket_io io;
    struct dp_descriptor_result descriptor;
    struct stat metadata;
    int transfer[2];

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(socket_path, sizeof(socket_path), "%s/control",
                    temporary_root) > 0);
    options.path = socket_path;
    listener = dp_socket_listen(options);
    if (listener.error && geteuid() == 0 && !socket_namespace_is_available()) {
        assert(rmdir(temporary_root) == 0);
        return;
    }
    assert(listener.error == ERROR_NONE);
    assert(stat(socket_path, &metadata) == 0);
    assert((metadata.st_mode & 0777) == 0600);
    client = dp_socket_connect(options);
    assert(client.error == ERROR_NONE);
    peer = dp_socket_accept(listener.socket);
    assert(peer.error == ERROR_NONE);
    io = dp_socket_write(client.socket, "socket-ok", 9);
    assert(io.error == ERROR_NONE && io.size == 9);
    io = dp_socket_read(peer.socket, received, sizeof(received));
    assert(io.error == ERROR_NONE && io.size == 9);
    received[io.size] = '\0';
    assert(strcmp(received, "socket-ok") == 0);
    configured = dp_socket_set_nonblocking(peer.socket, true);
    assert(configured.error == ERROR_NONE);
    assert(configured.socket.nonblocking);
    io = dp_socket_read(configured.socket, received, sizeof(received));
    assert(io.error == ERROR_SOCKET_IO);
    configured = dp_socket_set_nonblocking(configured.socket, false);
    assert(configured.error == ERROR_NONE);
    assert(!configured.socket.nonblocking);
    peer.socket = configured.socket;
    assert(pipe2(transfer, O_CLOEXEC) == 0);
    assert(dp_socket_send_fd(client.socket, transfer[1], "test") ==
           ERROR_NONE);
    descriptor = dp_socket_receive_fd(peer.socket);
    assert(descriptor.error == ERROR_NONE);
    assert(strcmp(descriptor.name, "test") == 0);
    assert(close(transfer[1]) == 0);
    assert(write(descriptor.descriptor, "x", 1) == 1);
    assert(read(transfer[0], &descriptor_byte, 1) == 1);
    assert(descriptor_byte == 'x');
    assert(close(descriptor.descriptor) == 0);
    assert(close(transfer[0]) == 0);
    assert(dp_socket_close(client.socket) == ERROR_NONE);
    assert(dp_socket_close(peer.socket) == ERROR_NONE);
    assert(dp_socket_close(listener.socket) == ERROR_NONE);
    assert(access(socket_path, F_OK) == -1 && errno == ENOENT);
    assert(rmdir(temporary_root) == 0);
}

void test_socket_suite(void)
{
    test_socket_manager();
}
