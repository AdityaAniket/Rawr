#include "diagnostics/logging/InAppLogBuffer.h"

#include <android/log.h>
#include <time.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>

namespace {

constexpr size_t kMaxInAppLogLines = 2500;
constexpr size_t kMaxFormattedMessageBytes = 4096;

std::mutex& logMutex() {
    static std::mutex m;
    return m;
}

std::deque<std::string>& logLines() {
    static std::deque<std::string> lines;
    return lines;
}

char priorityChar(int prio) noexcept {
    switch (prio) {
        case ANDROID_LOG_VERBOSE: return 'V';
        case ANDROID_LOG_DEBUG: return 'D';
        case ANDROID_LOG_INFO: return 'I';
        case ANDROID_LOG_WARN: return 'W';
        case ANDROID_LOG_ERROR: return 'E';
        case ANDROID_LOG_FATAL: return 'F';
        default: return 'I';
    }
}

void appendThreadtimeLine(int prio, const char* tag, const char* msg) {
    if (!msg) return;
    struct timespec ts {};
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tmNow {};
    localtime_r(&ts.tv_sec, &tmNow);

    const pid_t pid = getpid();
    const pid_t tid = gettid();
    const char level = priorityChar(prio);
    const char* safeTag = (tag && tag[0] != '\0') ? tag : "RawrCamNative";
    const int ms = static_cast<int>(ts.tv_nsec / 1000000L);

    char prefix[128];
    const int prefixLen = std::snprintf(
        prefix, sizeof(prefix),
        "%02d-%02d %02d:%02d:%02d.%03d %5d %5d %c %s: ",
        tmNow.tm_mon + 1, tmNow.tm_mday, tmNow.tm_hour, tmNow.tm_min, tmNow.tm_sec, ms,
        static_cast<int>(pid), static_cast<int>(tid), level, safeTag);
    if (prefixLen <= 0) return;

    std::string line;
    line.reserve(static_cast<size_t>(prefixLen) + 96);
    line.append(prefix, static_cast<size_t>(prefixLen));
    line.append(msg);
    // Strip trailing newlines so each deque entry is a single clean line.
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.pop_back();
    }

    std::lock_guard<std::mutex> lock(logMutex());
    auto& q = logLines();
    if (q.size() >= kMaxInAppLogLines) {
        q.pop_front();
    }
    q.push_back(std::move(line));
}

}  // namespace

extern "C" int __wrap___android_log_print(int prio, const char* tag, const char* fmt, ...) {
    char stackBuf[1024];
    va_list ap;
    va_start(ap, fmt);
    va_list apCopy;
    va_copy(apCopy, ap);
    const int n = std::vsnprintf(stackBuf, sizeof(stackBuf), fmt ? fmt : "", ap);
    va_end(ap);

    int result = 0;
    if (n >= 0 && static_cast<size_t>(n) < sizeof(stackBuf)) {
        result = __android_log_write(prio, tag, stackBuf);
        appendThreadtimeLine(prio, tag, stackBuf);
        va_end(apCopy);
        return result;
    }

    if (n > 0) {
        const size_t cap = static_cast<size_t>(n) < kMaxFormattedMessageBytes
                               ? static_cast<size_t>(n) + 1
                               : kMaxFormattedMessageBytes;
        std::string heapBuf(cap, '\0');
        std::vsnprintf(heapBuf.data(), heapBuf.size(), fmt ? fmt : "", apCopy);
        va_end(apCopy);
        result = __android_log_write(prio, tag, heapBuf.c_str());
        appendThreadtimeLine(prio, tag, heapBuf.c_str());
        return result;
    }

    va_end(apCopy);
    return 0;
}

namespace rawrcam::diagnostics {

std::string copyInAppLogcat() {
    std::lock_guard<std::mutex> lock(logMutex());
    const auto& q = logLines();
    if (q.empty()) return {};
    std::string out;
    out.reserve(q.size() * 128);
    for (const auto& line : q) {
        out.append(line);
        out.push_back('\n');
    }
    return out;
}

}  // namespace rawrcam::diagnostics
