#include "yaoci/dp.h"
#include "process_resources.h"

/** Open the configured rootfs directory for the child. */
static int open_rootfs(const char *path) {
  struct dp_fd_result result = dp_open_root(path);

  return result.error ? -1 : result.descriptor;
}

/** Open the close-on-exec channel used to report child setup errors. */
static enum error_code open_error_pipe(int descriptors[2]) {
  struct dp_pipe_result result = dp_make_pipe();

  if (result.error)
    return result.error;
  descriptors[0] = result.read_end;
  descriptors[1] = result.write_end;
  return ERROR_NONE;
}

/** Open the gate that holds a prepared child until START. */
static enum error_code open_start_gate(int descriptors[2]) {
  struct dp_pipe_result result = dp_make_pipe();

  if (result.error)
    return result.error;
  descriptors[0] = result.read_end;
  descriptors[1] = result.write_end;
  return ERROR_NONE;
}

/** Add a PTY pair to the resources needed by a terminal child. */
static enum error_code open_terminal(struct creation_files *files) {
  struct dp_terminal_pair pair = dp_open_terminal();

  if (pair.error)
    return pair.error;
  files->terminal_master = pair.master;
  files->terminal_slave = pair.slave;
  return ERROR_NONE;
}

void close_creation_files(struct creation_files files) {
  dp_close(files.rootfs);
  dp_close(files.errors[0]);
  dp_close(files.errors[1]);
  dp_close(files.start_gate[0]);
  dp_close(files.start_gate[1]);
  dp_close(files.hook_gate[0]);
  dp_close(files.hook_gate[1]);
  dp_close_terminal(files.terminal_master);
  dp_close_terminal(files.terminal_slave);
}

struct creation_files open_creation_files(const char *rootfs, bool terminal,
                                          bool hook_gate) {
  struct creation_files files = {
      -1, {-1, -1}, {-1, -1}, {-1, -1}, -1, -1, ERROR_NONE};

  files.error = dp_prepare_standard_io();
  if (files.error)
    return files;
  files.rootfs = open_rootfs(rootfs);
  if (files.rootfs == -1) {
    files.error = ERROR_ROOTFS_ENTER;
    return files;
  }
  files.error = open_error_pipe(files.errors);
  if (files.error) {
    close_creation_files(files);
    return files;
  }
  files.error = open_start_gate(files.start_gate);
  if (files.error) {
    close_creation_files(files);
    return files;
  }
  if (hook_gate)
    files.error = open_start_gate(files.hook_gate);
  if (!files.error && terminal)
    files.error = open_terminal(&files);
  if (files.error)
    close_creation_files(files);
  return files;
}
