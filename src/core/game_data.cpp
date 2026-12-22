#include "core/game_data.h"

#include "core/iso9660.h"
#include "core/log.h"
#include "core/sha256.h"

#include <array>
#include <fstream>
#include <sstream>

namespace sr
{
    namespace
    {
        // SLUS_213.31 hash/CRC were taken from a user dump with VER=1.00 and
        // should be cross-checked against redump.org before being treated as canonical.
        constexpr std::array<KnownBuild, 2> kBuilds{{
            {"SLUS_213.31", "USA (NTSC-U)",
             "888e8395e80a294598b32f47c73fbeca552a2b003fe986b9b9dcef8517fbab83",
             0x00100008u, 0x0E2997B9u, true},
            {"SLES_539.55", "Europe (PAL)", "", 0u, 0u, false},
        }};

        std::string readText(const std::filesystem::path &p)
        {
            std::ifstream f(p, std::ios::binary);
            std::stringstream ss;
            ss << f.rdbuf();
            return ss.str();
        }

        // "BOOT2 = cdrom0:\SLUS_213.31;1" -> "SLUS_213.31"
        std::string bootSerial(const std::string &cnf)
        {
            std::istringstream in(cnf);
            std::string line;
            while (std::getline(in, line))
            {
                const auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                std::string key = line.substr(0, eq);
                key.erase(key.find_last_not_of(" \t") + 1);
                key.erase(0, key.find_first_not_of(" \t"));
                if (key != "BOOT2") continue;
                std::string v = line.substr(eq + 1);
                if (auto c = v.find(':'); c != std::string::npos) v = v.substr(c + 1);
                v.erase(0, v.find_first_not_of(" \t\\/"));
                if (auto s = v.find(';'); s != std::string::npos) v.resize(s);
                v.erase(v.find_last_not_of(" \t\r\n") + 1);
                return v;
            }
            return {};
        }
    }

    const KnownBuild *findKnownBuild(std::string_view serial)
    {
        for (const auto &b : kBuilds)
            if (serial == b.serial) return &b;
        return nullptr;
    }

    ValidationResult validateGameDir(const std::filesystem::path &gameDir, bool checkHash)
    {
        using S = ValidationResult::Status;
        ValidationResult r;
        const auto cnf = gameDir / "SYSTEM.CNF";
        if (!std::filesystem::exists(cnf))
        {
            r.message = "SYSTEM.CNF not found in " + gameDir.string();
            return r;
        }
        r.serial = bootSerial(readText(cnf));
        r.elfPath = gameDir / r.serial;
        if (r.serial.empty() || !std::filesystem::exists(r.elfPath))
        {
            r.message = "boot ELF '" + r.serial + "' not found in " + gameDir.string();
            return r;
        }
        const KnownBuild *b = findKnownBuild(r.serial);
        if (!b)
        {
            r.status = S::Unsupported;
            r.message = r.serial + " is not Sonic Riders. Supported: SLUS_213.31 (USA).";
            return r;
        }
        if (!b->supported)
        {
            r.status = S::Unsupported;
            r.message = r.serial + " (" + b->region + ") is planned but not supported yet. Use SLUS_213.31.";
            return r;
        }
        if (!checkHash)
        {
            r.status = S::Ok;
            r.message = r.serial + " found (hash check skipped).";
            return r;
        }
        r.elfSha256 = Sha256::ofFile(r.elfPath).value_or("");
        if (b->elfSha256[0] == '\0')
        {
            r.status = S::UnpinnedRevision;
            r.message = r.serial + " recognised; no reference hash pinned.";
        }
        else if (r.elfSha256 == b->elfSha256)
        {
            r.status = S::Ok;
            r.message = r.serial + " " + b->region + " verified (SHA-256 match).";
        }
        else
        {
            r.status = S::HashMismatch;
            r.message = r.serial + " SHA-256 " + r.elfSha256.substr(0, 16) +
                        "... differs from the known dump: different revision or modified/bad dump. "
                        "Run with --no-verify to try anyway.";
        }
        return r;
    }

    bool extractIso(const std::filesystem::path &iso, const std::filesystem::path &gameDir, std::string *error)
    {
        Iso9660 disc;
        if (!disc.open(iso, error)) return false;
        log::info("Disc volume '" + disc.volumeId() + "', " + std::to_string(disc.entries().size()) + " entries");
        if (!disc.find("SYSTEM.CNF"))
        {
            if (error) *error = "SYSTEM.CNF missing: not a PS2 game disc";
            return false;
        }
        for (const auto &e : disc.entries())
        {
            if (e.isDir) continue;
            const auto dst = gameDir / e.path;
            std::error_code ec;
            if (std::filesystem::exists(dst, ec) && std::filesystem::file_size(dst, ec) == e.size)
                continue;
            log::info("  extracting " + e.path + " (" + std::to_string(e.size >> 10) + " KiB)");
            if (!disc.extract(e, dst, error)) return false;
        }
        return true;
    }
}
