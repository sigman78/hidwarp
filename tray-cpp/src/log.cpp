#include "log.h"

#include <chrono>
#include <cstdio>
#include <mutex>

static std::mutex g_mu;
static FILE* g_file = nullptr;
static bool g_stderr = false;

void log_init(const std::filesystem::path& path, bool echo_stderr) {
    std::error_code ec;
    if (std::filesystem::file_size(path, ec) > 1'000'000 && !ec) {
        auto old = path;
        std::filesystem::rename(path, old.replace_extension("log.old"), ec);
    }
    std::filesystem::create_directories(path.parent_path(), ec);
    std::lock_guard lk(g_mu);
    g_file = _wfsopen(path.c_str(), L"ab", 0x20 /* _SH_DENYWR */);
    g_stderr = echo_stderr;
}

void log_line(const std::string& msg) {
    auto now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    auto text = std::format("{:%T} {}\n",
                            std::chrono::hh_mm_ss(now - std::chrono::floor<std::chrono::days>(now)), msg);
    std::lock_guard lk(g_mu);
    if (g_file) {
        std::fputs(text.c_str(), g_file);
        std::fflush(g_file);
    }
    if (g_stderr) std::fputs(text.c_str(), stderr);
}
