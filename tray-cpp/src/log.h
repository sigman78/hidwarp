// Minimal logger: a file (and stderr when a console is attached). The tray app has no
// console, so the log file is the place to look when something goes wrong.
#pragma once
#include <filesystem>
#include <format>
#include <string>

// Starts logging to `path`. A log over 1 MB is rotated to `<path>.old` first.
void log_init(const std::filesystem::path& path, bool echo_stderr);
void log_line(const std::string& msg);

// logln("fmt", args...): one timestamped (UTC) line.
template <class... A>
void logln(std::format_string<A...> fmt, A&&... a) {
    log_line(std::format(fmt, std::forward<A>(a)...));
}
