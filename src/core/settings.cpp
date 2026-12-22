#include "core/settings.h"

#include <charconv>
#include <fstream>
#include <map>
#include <sstream>

// Minimal TOML subset reader/writer: [section], key = "string" | int | bool,
// '#' comments. Enough for settings.toml; unknown keys are ignored so files
// written by newer builds still load.

namespace sr
{
    namespace
    {
        std::string trim(std::string s)
        {
            const auto b = s.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return {};
            const auto e = s.find_last_not_of(" \t\r\n");
            return s.substr(b, e - b + 1);
        }

        std::string unquote(const std::string &v)
        {
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
            {
                std::string out;
                for (size_t i = 1; i + 1 < v.size(); ++i)
                {
                    if (v[i] == '\\' && i + 2 < v.size())
                    {
                        ++i;
                        out += v[i] == 'n' ? '\n' : v[i];
                    }
                    else
                        out += v[i];
                }
                return out;
            }
            return v;
        }

        std::string quote(const std::string &s)
        {
            std::string out = "\"";
            for (char c : s)
            {
                if (c == '"' || c == '\\') out += '\\';
                out += c;
            }
            return out + "\"";
        }

        using Table = std::map<std::string, std::string>; // "section.key" -> raw value

        void getStr(const Table &t, const char *k, std::string &out)
        {
            if (auto it = t.find(k); it != t.end()) out = unquote(it->second);
        }
        void getInt(const Table &t, const char *k, int &out)
        {
            if (auto it = t.find(k); it != t.end())
            {
                int v = 0;
                const auto &s = it->second;
                if (std::from_chars(s.data(), s.data() + s.size(), v).ec == std::errc{}) out = v;
            }
        }
        void getBool(const Table &t, const char *k, bool &out)
        {
            if (auto it = t.find(k); it != t.end())
            {
                if (it->second == "true") out = true;
                else if (it->second == "false") out = false;
            }
        }
    }

    bool Settings::load(const std::filesystem::path &file, std::string *error)
    {
        std::ifstream f(file);
        if (!f)
        {
            if (error) *error = "cannot open " + file.string();
            return false;
        }
        Table t;
        std::string line, section;
        while (std::getline(f, line))
        {
            // strip comments outside quotes
            bool inStr = false;
            for (size_t i = 0; i < line.size(); ++i)
            {
                if (line[i] == '"' && (i == 0 || line[i - 1] != '\\')) inStr = !inStr;
                if (line[i] == '#' && !inStr) { line.resize(i); break; }
            }
            line = trim(line);
            if (line.empty()) continue;
            if (line.front() == '[' && line.back() == ']')
            {
                section = trim(line.substr(1, line.size() - 2));
                continue;
            }
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            t[section + "." + trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
        }

        getStr(t, "paths.iso", paths.isoPath);
        getStr(t, "paths.game_dir", paths.gameDir);
        getInt(t, "video.width", video.windowWidth);
        getInt(t, "video.height", video.windowHeight);
        getBool(t, "video.fullscreen", video.fullscreen);
        getBool(t, "video.vsync", video.vsync);
        getBool(t, "video.widescreen", video.widescreen);
        getBool(t, "video.gpu", video.gpu);
        getInt(t, "video.internal_scale", video.internalScale);
        getBool(t, "boot.skip_fmv", boot.skipFmv);
        getBool(t, "boot.verify_dump_hash", boot.verifyDumpHash);
        getStr(t, "ui.language", ui.language);
        getBool(t, "ui.menu_hint", ui.menuHint);

        // Clamp obviously broken values instead of failing to boot.
        if (video.windowWidth < 320 || video.windowWidth > 16384) video.windowWidth = Video{}.windowWidth;
        if (video.windowHeight < 240 || video.windowHeight > 16384) video.windowHeight = Video{}.windowHeight;
        if (video.internalScale < 0 || video.internalScale > 4) video.internalScale = Video{}.internalScale;
        return true;
    }

    bool Settings::save(const std::filesystem::path &file, std::string *error) const
    {
        std::ostringstream o;
        o << "# Sonic Riders Recomp settings. Delete this file or run with --safe-mode to reset.\n\n"
          << "[paths]\n"
          << "iso = " << quote(paths.isoPath) << "\n"
          << "game_dir = " << quote(paths.gameDir) << "\n\n"
          << "[video]\n"
          << "width = " << video.windowWidth << "\n"
          << "height = " << video.windowHeight << "\n"
          << "fullscreen = " << (video.fullscreen ? "true" : "false") << "\n"
          << "vsync = " << (video.vsync ? "true" : "false") << "\n"
          << "widescreen = " << (video.widescreen ? "true" : "false") << "      # races fill a wide window; false: always 4:3\n"
          << "gpu = " << (video.gpu ? "true" : "false") << "            # false: draw on the CPU (native resolution)\n"
          << "internal_scale = " << video.internalScale << "     # 1 to 4 times the console's 640x448; 0: match the monitor\n\n"
          << "[boot]\n"
          << "skip_fmv = " << (boot.skipFmv ? "true" : "false") << "\n"
          << "verify_dump_hash = " << (boot.verifyDumpHash ? "true" : "false") << "\n\n"
          << "[ui]\n"
          << "language = " << quote(ui.language) << "     # of the menu: auto, pt or en\n"
          << "menu_hint = " << (ui.menuHint ? "true" : "false") << "\n";

        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        const auto tmp = std::filesystem::path(file).concat(".tmp");
        {
            std::ofstream f(tmp, std::ios::trunc);
            if (!f)
            {
                if (error) *error = "cannot write " + tmp.string();
                return false;
            }
            f << o.str();
            f.flush();
            if (!f)
            {
                if (error) *error = "write failed: " + tmp.string();
                return false;
            }
        }
        std::filesystem::rename(tmp, file, ec); // atomic replace on NTFS/POSIX
        if (ec)
        {
            if (error) *error = "rename failed: " + ec.message();
            return false;
        }
        return true;
    }
}
