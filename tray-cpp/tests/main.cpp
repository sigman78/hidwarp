// Runs every TEST (or those whose name contains argv[1]).
#include <chrono>
#include <cstdio>
#include <cstring>

#include "test.h"

int main(int argc, char** argv) {
    int run = 0, failed = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (auto& t : test_registry()) {
        if (argc > 1 && !std::strstr(t.name, argv[1])) continue;
        run++;
        try {
            t.fn();
            std::printf("ok    %s\n", t.name);
        } catch (const TestFailure& f) {
            failed++;
            std::printf("FAIL  %s\n      %s\n", t.name, f.what.c_str());
        } catch (const std::exception& e) {
            failed++;
            std::printf("FAIL  %s\n      exception: %s\n", t.name, e.what());
        }
    }
    auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("\n%d passed, %d failed (%.0f ms)\n", run - failed, failed, ms);
    return failed ? 1 : 0;
}
