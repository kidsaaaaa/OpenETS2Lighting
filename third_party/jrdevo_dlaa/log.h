// Lightweight log adapter bridging JRDevo's dlaa.cpp Log()/LogErr() into OpenETS2Lighting ol::Logger.
// Preserves PolyForm Noncommercial 1.0.0 attribution: Required Notice: Copyright (c) 2026 JRDevo
#pragma once
#include "../../src/logger.h"
#include <cstdarg>
#include <cstdio>

inline void Log(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ol::Logger::Info("[DLAA/DLSS] %s", buf);
}

inline void LogErr(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ol::Logger::Error("[DLAA/DLSS] %s", buf);
}

inline void LogWarn(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ol::Logger::Warn("[DLAA/DLSS] %s", buf);
}

namespace CpuProf {
enum Bucket { kBNgx = 0 };
struct Block { explicit Block(Bucket) {} };
}
