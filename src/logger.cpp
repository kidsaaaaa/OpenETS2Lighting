#include "logger.h"
#include <cstdio>
#include <cstdarg>
#include <mutex>
#include <windows.h>

namespace ol {

namespace {
std::mutex g_logMutex;
FILE* g_logFile = nullptr;

void WriteLog(const char* level, const char* fmt, va_list args) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logFile) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(g_logFile, "[%02u:%02u:%02u.%03u] [%s] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level);
    vfprintf(g_logFile, fmt, args);
    fprintf(g_logFile, "\n");
    fflush(g_logFile);
}
} // namespace

void Logger::Init(const std::wstring& dllDir) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) return;
    std::wstring path = dllDir + L"\\open_lighting.log";
    g_logFile = _wfopen(path.c_str(), L"w");
    if (g_logFile) {
        fprintf(g_logFile, "=== OpenETS2Lighting v1.0 Log ===\n");
        fflush(g_logFile);
    }
}

void Logger::Shutdown() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        fprintf(g_logFile, "=== OpenETS2Lighting Shutdown ===\n");
        fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void Logger::Info(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteLog("INFO", fmt, args);
    va_end(args);
}

void Logger::Warn(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteLog("WARN", fmt, args);
    va_end(args);
}

void Logger::Error(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WriteLog("ERR ", fmt, args);
    va_end(args);
}

} // namespace ol
