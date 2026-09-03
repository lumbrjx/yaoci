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
    struct socket_options options = {.permissions = 0600};
    struct socket_result listener;
    struct socket_result client;
    struct socket_result peer;
    struct socket_result configured;
    struct socket_io io;
    struct descriptor_result descriptor;
    struct stat metadata;
    int transfer[2];

    assert(mkdtemp(temporary_root) != NULL);
    assert(snprintf(socket_path, sizeof(socket_path), "%s/control",
                    temporary_root) > 0);
    options.path = socket_path;
    listener = socket_listen(options);
    if (listener.error && geteuid() == 0 && !socket_namespace_is_available()) {
        assert(rmdir(temporary_root) == 0);
        return;
    }
    assert(listener.error == ERROR_NONE);
    assert(stat(socket_path, &metadata) == 0);
    assert((metadata.st_mode & 0777) == 0600);
    client = socket_connect(options);
    assert(client.error == ERROR_NONE);
    peer = socket_accept(listener.socket);
    assert(peer.error == ERROR_NONE);
    io = socket_write(client.socket, "socket-ok", 9);
    assert(io.error == ERROR_NONE && io.size == 9);
    io = socket_read(peer.socket, received, sizeof(received));
    assert(io.error == ERROR_NONE && io.size == 9);
    received[io.size] = '\0';
    assert(strcmp(received, "socket-ok") == 0);
    configured = socket_set_nonblocking(peer.socket, true);
    assert(configured.error == ERROR_NONE);
    assert(configured.socket.nonblocking);
    io = socket_read(configured.socket, received, sizeof(received));
    assert(io.error == ERROR_SOCKET_IO);
    configured = socket_set_nonblocking(configured.socket, false);
    assert(configured.error == ERROR_NONE);
    assert(!configured.socket.nonblocking);
    peer.socket = configured.socket;
    assert(pipe2(transfer, O_CLOEXEC) == 0);
    assert(socket_send_descriptor(client.socket, transfer[1]) == ERROR_NONE);
    descriptor = socket_receive_descriptor(peer.socket);
    assert(descriptor.error == ERROR_NONE);
    assert(close(transfer[1]) == 0);
    assert(write(descriptor.descriptor, "x", 1) == 1);
    assert(read(transfer[0], &descriptor_byte, 1) == 1);
    assert(descriptor_byte == 'x');
    assert(close(descriptor.descriptor) == 0);
    assert(close(transfer[0]) == 0);
    assert(socket_close(client.socket) == ERROR_NONE);
    assert(socket_close(peer.socket) == ERROR_NONE);
    assert(socket_close(listener.socket) == ERROR_NONE);
    assert(access(socket_path, F_OK) == -1 && errno == ENOENT);
    assert(rmdir(temporary_root) == 0);
}

void test_socket_suite(void)
{
    test_socket_manager();
}
