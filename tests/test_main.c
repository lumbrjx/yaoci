#include "tests.h"

int main(void)
{
    test_basic_suite();
    test_process_suite();
    test_socket_suite();
    test_cgroup_suite();
    test_command_suite();
    return 0;
}
