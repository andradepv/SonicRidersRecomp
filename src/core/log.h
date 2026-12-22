#pragma once
#include <filesystem>
#include <string_view>

namespace sr::log
{
    enum class Level { Debug, Info, Warn, Error };

    // Opens logs/<timestamp>.log in addition to stderr. Safe to skip.
    void openFile(const std::filesystem::path &dir);
    void write(Level level, std::string_view msg);

    inline void info(std::string_view m) { write(Level::Info, m); }
    inline void warn(std::string_view m) { write(Level::Warn, m); }
    inline void error(std::string_view m) { write(Level::Error, m); }
    inline void debug(std::string_view m) { write(Level::Debug, m); }
}
