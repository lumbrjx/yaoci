#ifndef YAOCI_TESTS_H
#define YAOCI_TESTS_H

/** Run configuration, parsing, state, and version tests. */
void test_basic_suite(void);

/** Run process creation and control tests. */
void test_process_suite(void);

/** Run local socket manager tests. */
void test_socket_suite(void);

/** Run filesystem-managed cgroup data-plane tests. */
void test_cgroup_suite(void);

/** Run complete command lifecycle tests. */
void test_command_suite(void);

#endif /* YAOCI_TESTS_H */
