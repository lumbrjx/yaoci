#ifndef YAOCI_PTY_MANAGER_H
#define YAOCI_PTY_MANAGER_H

#include "yaoci/errors.h"

/** PTY pair returned by the terminal manager. */
struct pty_pair {
  int master;
  int slave;
  enum error_code error;
};

/** Create a close-on-exec PTY master and slave pair. */
struct pty_pair pty_open(void);

/** Close one PTY descriptor when it is valid. */
enum error_code pty_close(int descriptor);

#endif /* YAOCI_PTY_MANAGER_H */
