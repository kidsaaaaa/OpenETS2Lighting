#pragma once
#include <string>

namespace ol {

class Logger {
public:
    static void Init(const std::wstring& dllDir);
    static void Shutdown();
    static void Info(const char* fmt, ...);
    static void Warn(const char* fmt, ...);
    static void Error(const char* fmt, ...);
};

} // namespace ol
