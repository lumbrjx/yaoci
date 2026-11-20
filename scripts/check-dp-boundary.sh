#!/bin/sh

set -eu

calls='(^|[^[:alnum:]_])(accept|accept4|access|bind|chdir|chmod|chroot|clock_gettime|clone|close|connect|dup2|epoll_wait|execve|execvp|fchdir|fcntl|fclose|fdopen|flock|fopen|fork|fprintf|fstat|fstatat|fsync|ftruncate|getegid|geteuid|getgid|getpid|getuid|grantpt|ioctl|kill|link|linkat|listen|lseek|lstat|mkdir|mkdirat|mknod|mmap|mount|munmap|nanosleep|open|openat|pipe2|pivot_root|pidfd_open|pidfd_send_signal|poll|pread|posix_openpt|prctl|printf|ptsname|puts|read|readlink|realpath|recv|recvmsg|renameat|rmdir|select|send|sendmsg|setsid|setgid|setgroups|setns|setuid|sigaction|sigprocmask|socket|socketpair|stat|statfs|statvfs|symlink|syscall|truncate|umount2|unlink|unlinkat|unlockpt|umask|unshare|waitpid|write)[[:space:]]*\('
sources=$(find src -type f -name '*.c' ! -name 'dp_*.c' -print)
violations=$(grep -En "$calls" $sources || true)
violations=$(printf '%s\n' "$violations" |
  grep -Ev '^[^:]+:[0-9]+:[[:space:]]*(/\*|\*|//)' || true)

if [ -n "$violations" ]; then
  printf '%s\n' 'Raw platform calls must remain in src/dp_*.c:' >&2
  printf '%s\n' "$violations" >&2
  exit 1
fi
