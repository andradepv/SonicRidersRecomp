#include "core/log.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>

namespace sr::log
{
    namespace
    {
        std::mutex g_mutex;
        std::ofstream g_file;

        const char *tag(Level l)
        {
            switch (l)
            {
            case Level::Debug: return "DBG";
            case Level::Info: return "INF";
            case Level::Warn: return "WRN";
            case Level::Error: return "ERR";
            }
            return "???";
        }

        std::string stamp(const char *fmt)
        {
            const std::time_t t = std::time(nullptr);
            std::tm tm{};
#ifdef _WIN32
            localtime_s(&tm, &t);
#else
            localtime_r(&t, &tm);
#endif
            char buf[64];
            std::strftime(buf, sizeof(buf), fmt, &tm);
            return buf;
        }
    }

    void openFile(const std::filesystem::path &dir)
    {
        std::lock_guard lock(g_mutex);
        const auto path = dir / ("sr_" + stamp("%Y%m%d_%H%M%S") + ".log");
        g_file.open(path, std::ios::out | std::ios::trunc);
    }

    void write(Level level, std::string_view msg)
    {
        std::lock_guard lock(g_mutex);
        const std::string line = "[" + stamp("%H:%M:%S") + "][SR][" + tag(level) + "] " + std::string(msg);
        (level >= Level::Warn ? std::cerr : std::cout) << line << '\n';
        if (g_file.is_open())
            g_file << line << '\n' << std::flush;
    }
}
