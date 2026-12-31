// A test registry and checks, so no test dependency exists at all.
#pragma once

#include <cstdio>
#include <string>
#include <string_view>

namespace harness {

struct Test {
    const char* name;
    void (*run)();
    Test* next;
};

inline Test*& first_test() {
    static Test* head = nullptr;
    return head;
}

inline int& failures() {
    static int count = 0;
    return count;
}

struct Register {
    Test test;
    Register(const char* name, void (*run)()) : test{name, run, first_test()} { first_test() = &test; }
};

inline void fail(const char* file, int line, const std::string& what) {
    ++failures();
    std::printf("  %s:%d: %s\n", file, line, what.c_str());
}

}  // namespace harness

#define STONE_TEST(suite, name)                                                        \
    static void suite##_##name();                                                      \
    static const harness::Register register_##suite##_##name(#suite "." #name, suite##_##name); \
    static void suite##_##name()

#define CHECK(condition) \
    do { if (!(condition)) harness::fail(__FILE__, __LINE__, "CHECK(" #condition ")"); } while (false)
#define CHECK_MSG(condition, message) \
    do { if (!(condition)) harness::fail(__FILE__, __LINE__, std::string("CHECK(" #condition "): ") + (message)); } while (false)
#define REQUIRE(condition) \
    do { if (!(condition)) { harness::fail(__FILE__, __LINE__, "REQUIRE(" #condition ")"); return; } } while (false)
