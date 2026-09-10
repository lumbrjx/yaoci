#ifndef YAOCI_PROCESS_CHILD_H
#define YAOCI_PROCESS_CHILD_H

#include <sys/types.h>

#include "process_resources.h"
#include "yaoci/process.h"

/** Run child setup and execute the configured program. */
_Noreturn void run_process_child(struct process_settings settings,
                                 struct creation_files files,
                                 const char *rootfs);

#endif /* YAOCI_PROCESS_CHILD_H */
