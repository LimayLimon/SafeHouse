#pragma once
// V060: diagnostics only. No change to world, AI, particle or animation logic.
#include <cstdio>
#include <cstdarg>
namespace venice_trace {
inline bool IsCustom(int oid) { return oid >= 400000 && oid < 404000; }
inline bool IsNativeGroup(int id) { return id == 19815 || id == 19874 || id == 13048 || id == 13075 || id == 13073; }
inline void Log(const char* fmt, ...) {
    static std::FILE* file = std::fopen("Venice_load_trace.log", "w");
    std::FILE* out = file ? file : stderr;
    va_list ap; va_start(ap, fmt); std::vfprintf(out, fmt, ap); va_end(ap);
    std::fputc('\n', out); std::fflush(out);
}
}
