#include "test_runner.h"

#include <cstdio>

int main() {
    Tests tests;
    run_storage_alert_tests(tests);
    run_protocol_tests(tests);
    run_ipc_tests(tests);
    std::printf("%d checks passed, %d failed\n", tests.checks - tests.failures, tests.failures);
    return tests.failures ? 1 : 0;
}
