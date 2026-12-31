#include <cstring>

#include "harness.hpp"

// Usage: stone_tests [name prefix]
int main(int argc, char** argv) {
    const char* prefix = argc > 1 ? argv[1] : "";
    int ran = 0;
    int failed = 0;
    for (harness::Test* t = harness::first_test(); t != nullptr; t = t->next) {
        if (std::strncmp(t->name, prefix, std::strlen(prefix)) != 0) continue;
        const int before = harness::failures();
        std::printf("RUN  %s\n", t->name);
        std::fflush(stdout);
        t->run();
        ++ran;
        if (harness::failures() != before) {
            ++failed;
            std::printf("FAIL %s\n", t->name);
        }
    }
    std::printf("%d tests, %d failed\n", ran, failed);
    return ran == 0 || failed != 0 ? 1 : 0;
}
