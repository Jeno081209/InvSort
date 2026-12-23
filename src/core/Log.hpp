// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// 极简文件日志：一行一条，互斥，失败静默。
// 不碰游戏线程的格式化陷阱（只在调用点拼好字符串再进来）。

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

namespace invsort {

class Log {
public:
    void open(const std::string &path) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_path = path;
    }

    void line(const char *fmt, ...) {
        char buf[512];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_path.empty()) return;
        FILE *f = std::fopen(m_path.c_str(), "a");
        if (!f) return;
        std::fprintf(f, "%s\n", buf);
        std::fclose(f);
    }

private:
    std::string m_path;
    std::mutex m_mutex;
};

inline Log &log() {
    static Log instance;
    return instance;
}

} // namespace invsort
