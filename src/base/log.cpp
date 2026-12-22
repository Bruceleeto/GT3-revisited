#include "base/log.h"

#include <cstdio>

namespace gt3r {

static LogLevel g_level = LogLevel::Info;
static LogSink g_sink = nullptr;

void log_set_level(LogLevel level) { g_level = level; }
void log_set_sink(LogSink sink) { g_sink = sink; }

void log_message(LogLevel level, const char* fmt, ...) {
    if (level < g_level) return;
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const char* tag = level == LogLevel::Warn ? "WARNING: " : level == LogLevel::Error ? "ERROR: " : "";
    std::fprintf(stderr, "%s%s\n", tag, buf);
    if (g_sink) g_sink(level, buf);
}

} // namespace gt3r
