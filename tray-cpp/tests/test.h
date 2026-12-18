// A minimal test harness: TEST(name) { CHECK(...); }, run by tests/main.cpp.
#pragma once
#include <format>
#include <string>
#include <vector>

struct TestCase {
    const char* name;
    void (*fn)();
};

inline std::vector<TestCase>& test_registry() {
    static std::vector<TestCase> r;
    return r;
}

struct TestFailure {
    std::string what;
};

#define TEST(name)                                                                          \
    static void name();                                                                     \
    static const bool name##_registered = (test_registry().push_back({#name, name}), true); \
    static void name()

#define CHECK_MSG(cond, ...)                                                                           \
    do {                                                                                               \
        if (!(cond))                                                                                   \
            throw TestFailure{std::format("{}:{}: {}", __FILE__, __LINE__, std::format(__VA_ARGS__))}; \
    } while (0)

#define CHECK(cond) CHECK_MSG(cond, "CHECK({}) failed", #cond)
#define CHECK_EQ(a, b) CHECK_MSG((a) == (b), "CHECK_EQ({}, {}) failed", #a, #b)
