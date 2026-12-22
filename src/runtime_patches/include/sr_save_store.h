// Safe storage for the memory card folder (used by runtime_patches/MemoryCard.cpp and tests/core_tests.cpp).
//
// The game empties its save file and then writes the new one, so a crash in between would lose the save. Here every
// write goes to a file in "<card>.pending" that replaces the real one only when it is complete and on the disk.
// Before a save changes, is deleted or the card is formatted, the save's whole folder is copied to
// "backups/<card>/<date>-<time>_<folder>"; the newest kBackups of each folder are kept. To restore one, copy it back
// over the folder in the card and drop the date from its name.
#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace sr::save
{
    namespace fs = std::filesystem;
    inline constexpr size_t kBackups = 20;
    inline void (*g_log)(bool problem, const std::string &message) = nullptr; // set by main.cpp

    inline void log(bool problem, const std::string &message)
    {
        if (g_log) g_log(problem, message);
    }

    // Names on the card are ASCII; anything else in the folder was put there by the user and is not for the game.
    inline std::string cardName(const fs::path &path)
    {
        std::string name;
        const fs::path file = path.filename(); // named: the loop needs it alive
        for (const auto c : file.native())
        {
            if (c < 0x20 || c > 0x7E) return {};
            name.push_back(static_cast<char>(c));
        }
        return name;
    }

    inline fs::path sibling(const fs::path &card, const char *suffix)
    {
        fs::path p = card;
        p += suffix;
        return p;
    }
    inline fs::path pendingDir(const fs::path &card) { return sibling(card, ".pending"); }
    inline fs::path backupsDir(const fs::path &card) { return card.parent_path() / "backups" / card.filename(); }

    inline std::FILE *open(const fs::path &path, const char *mode)
    {
#ifdef _WIN32
        return _wfopen(path.c_str(), fs::path(mode).c_str()); // the user's folder may have any letters
#else
        return std::fopen(path.c_str(), mode);
#endif
    }

    inline bool toDisk(std::FILE *file)
    {
#ifdef _WIN32
        return std::fflush(file) == 0 && _commit(_fileno(file)) == 0;
#else
        return std::fflush(file) == 0 && fsync(fileno(file)) == 0;
#endif
    }

    inline bool replace(const fs::path &from, const fs::path &to)
    {
        std::error_code ec;
        for (int attempt = 0; attempt < 20; ++attempt) // an antivirus or a sync program may hold the file for a moment
        {
            fs::rename(from, to, ec);
            if (!ec) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        log(true, "could not replace " + cardName(to) + ": " + ec.message());
        return false;
    }

    inline bool sameContent(const fs::path &a, const fs::path &b)
    {
        std::error_code ea, eb;
        const auto size = fs::file_size(a, ea);
        if (size != fs::file_size(b, eb) || ea || eb) return false;
        std::FILE *fa = open(a, "rb"), *fb = open(b, "rb");
        bool same = fa && fb;
        for (int ca = 0; same && ca != EOF;)
        {
            ca = std::fgetc(fa);
            same = ca == std::fgetc(fb);
        }
        if (fa) std::fclose(fa);
        if (fb) std::fclose(fb);
        return same;
    }

    // Copies the save folder that holds `path` (or is it) to the backups. A save is several files written in a row:
    // `burst` joins them, so that the copy holds the folder as it was before the first one.
    inline bool backup(const fs::path &card, const fs::path &path, bool burst = true)
    {
        const fs::path relative = path.lexically_relative(card);
        if (relative.empty() || *relative.begin() == ".." || *relative.begin() == ".") return false;
        const fs::path folder = *relative.begin(), source = card / folder;
        std::error_code ec;
        if (!fs::exists(source, ec)) return true;

        static std::map<fs::path, std::chrono::steady_clock::time_point> last;
        const auto now = std::chrono::steady_clock::now();
        const auto it = last.find(source);
        const bool recent = it != last.end() && now - it->second < std::chrono::seconds(5);
        last[source] = now;
        if (burst && recent) return true;

        const std::time_t t = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        const fs::path dir = backupsDir(card);
        fs::create_directories(dir, ec);
        fs::path target;
        for (int n = 99; n >= 0; --n) // several in the same second: after the last one, so that names sort by age
        {
            char stamp[32];
            std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d-%02d_", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, n);
            fs::path candidate = dir / stamp;
            candidate += folder;
            if (fs::exists(candidate, ec)) break;
            target = candidate;
        }
        if (target.empty())
        {
            log(true, "too many backups in one second");
            return false;
        }
        const fs::path partial = sibling(target, ".partial");
        fs::remove_all(partial, ec);
        ec.clear();
        fs::copy(source, partial, fs::copy_options::recursive, ec);
        if (!ec) fs::rename(partial, target, ec);
        if (ec)
        {
            log(true, "could not copy the save to the backups: " + ec.message());
            fs::remove_all(partial, ec);
            return false;
        }

        std::vector<fs::path> all;
        const size_t prefix = target.filename().native().size() - folder.native().size();
        for (const auto &e : fs::directory_iterator(dir, ec))
        {
            const auto name = e.path().filename().native();
            if (name.size() == target.filename().native().size() && name.compare(prefix, fs::path::string_type::npos, folder.native()) == 0)
                all.push_back(e.path());
        }
        std::sort(all.begin(), all.end());
        for (size_t i = 0; i + kBackups < all.size(); ++i) fs::remove_all(all[i], ec);
        return true;
    }

    struct Backup
    {
        fs::path path;
        std::string folder;  // the save it is a copy of
        std::string stamp;   // YYYYMMDD-HHMMSS-NN
    };

    // Newest first.
    inline std::vector<Backup> backups(const fs::path &card)
    {
        std::vector<Backup> all;
        std::error_code ec;
        for (const auto &e : fs::directory_iterator(backupsDir(card), ec))
        {
            const std::string name = cardName(e.path());
            std::error_code e1;
            const bool stamped = name.size() > 19 && name[8] == '-' && name[15] == '-' && name[18] == '_' &&
                                 name.find_first_not_of("0123456789-") == 18;
            if (stamped && !name.ends_with(".partial") && e.is_directory(e1)) all.push_back({e.path(), name.substr(19), name.substr(0, 18)});
        }
        std::sort(all.begin(), all.end(), [](const Backup &a, const Backup &b) { return a.stamp != b.stamp ? a.stamp > b.stamp : a.folder < b.folder; });
        return all;
    }

    // Puts a backup back on the card; what it replaces goes to the backups first. Only with the game stopped: it keeps
    // its progress in memory and would write it over the restored save.
    inline bool restore(const fs::path &card, const Backup &from)
    {
        std::error_code ec;
        const fs::path target = card / from.folder, incoming = pendingDir(card) / "restore", outgoing = pendingDir(card) / "replaced";
        fs::create_directories(card, ec);
        fs::create_directories(pendingDir(card), ec);
        fs::remove_all(incoming, ec);
        fs::remove_all(outgoing, ec);
        ec.clear();
        fs::copy(from.path, incoming, fs::copy_options::recursive, ec); // first: the backup below may drop the oldest one
        bool ok = !ec && backup(card, target, false);
        const bool had = fs::exists(target, ec);
        if (ok && had) ok = replace(target, outgoing);
        if (ok && !replace(incoming, target))
        {
            ok = false;
            if (had) replace(outgoing, target);
        }
        fs::remove_all(incoming, ec);
        if (ok) fs::remove_all(outgoing, ec);
        log(!ok, ok ? "restored " + from.stamp + "_" + from.folder : "could not restore the copy; the save is as it was");
        return ok;
    }

    // Moves everything on the card to the backups (format).
    inline bool empty(const fs::path &card)
    {
        std::error_code ec;
        fs::create_directories(card, ec);
        std::vector<fs::path> entries;
        for (const auto &e : fs::directory_iterator(card, ec)) entries.push_back(e.path());
        for (const fs::path &p : entries)
        {
            if (!backup(card, p, false)) return false;
            fs::remove_all(p, ec);
            if (ec) return false;
        }
        return !ec;
    }

    // Drops what a crash left half written. Files another running game has open cannot be removed and stay.
    inline void clearPending(const fs::path &card)
    {
        std::error_code ec;
        std::vector<fs::path> left;
        for (const auto &e : fs::directory_iterator(pendingDir(card), ec)) left.push_back(e.path());
        for (const fs::path &p : left)
            if (fs::remove(p, ec)) log(true, "dropped an unfinished save (" + cardName(p) + "); the previous one is intact");
        // A save that never got its first file leaves an empty folder, which the game lists as damaged.
        left.clear();
        for (const auto &e : fs::directory_iterator(card, ec)) left.push_back(e.path());
        for (const fs::path &p : left)
            if (fs::is_directory(p, ec) && fs::is_empty(p, ec) && !ec) fs::remove(p, ec);
    }

    // A file of the card opened for writing.
    class Writer
    {
    public:
        // keep: start from the current content (no truncation).
        std::FILE *open(const fs::path &card, const fs::path &target, bool keep, bool append)
        {
            static uint32_t counter = 0;
            std::error_code ec;
            fs::create_directories(pendingDir(card), ec);
#ifdef _WIN32
            const int process = _getpid();
#else
            const int process = getpid();
#endif
            m_card = card;
            m_target = target;
            m_temp = pendingDir(card) / (std::to_string(process) + "_" + std::to_string(++counter) + "_");
            m_temp += target.filename();
            keep = keep && fs::exists(target, ec);
            m_changed = !keep;
            if (keep)
            {
                fs::copy_file(target, m_temp, fs::copy_options::overwrite_existing, ec);
                if (ec) return nullptr;
            }
            return m_file = sr::save::open(m_temp, append ? "a+b" : keep ? "r+b" : "w+b");
        }

        bool active() const { return !m_temp.empty(); }
        void fail() { m_failed = true; }
        void wrote() { m_changed = true; }

        // Makes what was written so far the real file (flush); the file stays open.
        bool snapshot()
        {
            if (m_failed || !toDisk(m_file)) return false;
            if (!m_changed) return true;
            const fs::path copy = sibling(m_temp, ".flush");
            std::error_code ec;
            fs::copy_file(m_temp, copy, fs::copy_options::overwrite_existing, ec);
            std::FILE *f = ec ? nullptr : sr::save::open(copy, "r+b");
            const bool ok = f && toDisk(f);
            if (f) std::fclose(f);
            return ok && publish(copy);
        }

        // Closes the file; the real one is replaced only if everything was written.
        bool commit()
        {
            bool ok = !m_failed && toDisk(m_file);
            ok = std::fclose(m_file) == 0 && ok;
            m_file = nullptr;
            if (ok && m_changed) ok = publish(m_temp);
            else if (ok) // the game also opens its save for writing only to read it: leave the file and its date alone
            {
                std::error_code ec;
                fs::remove(m_temp, ec);
            }
            if (!ok)
            {
                std::error_code ec;
                fs::remove(m_temp, ec);
                log(true, "could not save " + cardName(m_target) + "; the previous one is intact");
            }
            m_temp.clear();
            return ok;
        }

        void discard()
        {
            std::error_code ec;
            if (m_file) std::fclose(m_file);
            m_file = nullptr;
            fs::remove(m_temp, ec);
            m_temp.clear();
        }

    private:
        bool publish(const fs::path &from)
        {
            std::error_code ec;
            const bool same = sameContent(from, m_target);
            if (!same) backup(m_card, m_target);
            const auto size = fs::file_size(from, ec);
            if (!replace(from, m_target)) return false;
            log(false, "saved " + cardName(m_target) + " (" + std::to_string(size) + " bytes" + (same ? ", no change)" : ")"));
            return true;
        }

        fs::path m_card, m_target, m_temp;
        std::FILE *m_file = nullptr;
        bool m_failed = false, m_changed = false;
    };

    // Copies saves made by earlier versions, which kept them in the game's folder. Once: `card` may be emptied later
    // by the user on purpose. The originals are not touched.
    inline int importOnce(const fs::path &oldCard, const fs::path &card)
    {
        std::error_code ec;
        const fs::path marker = sibling(card, ".imported");
        if (fs::exists(marker, ec) || !fs::is_directory(oldCard, ec)) return 0;
        fs::create_directories(card, ec);
        int copied = 0;
        for (const auto &e : fs::directory_iterator(oldCard, ec))
        {
            std::error_code e1;
            const fs::path target = card / e.path().filename();
            if (!e.is_directory(e1) || fs::exists(target, e1)) continue;
            const fs::path partial = pendingDir(card) / e.path().filename();
            fs::create_directories(pendingDir(card), e1);
            fs::remove_all(partial, e1);
            e1.clear();
            fs::copy(e.path(), partial, fs::copy_options::recursive, e1);
            if (!e1) fs::rename(partial, target, e1);
            if (e1)
            {
                log(true, "could not import " + cardName(e.path()) + ": " + e1.message());
                return copied; // no marker: try again next time
            }
            ++copied;
        }
        if (copied)
            if (std::FILE *f = open(marker, "wb")) std::fclose(f);
        return copied;
    }
}
