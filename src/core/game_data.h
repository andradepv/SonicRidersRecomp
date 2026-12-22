#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace sr
{
    // Builds this port knows about. Hashes are of the boot ELF.
    struct KnownBuild
    {
        const char *serial;     // file name on disc, e.g. "SLUS_213.31"
        const char *region;
        const char *elfSha256;  // empty = recognised but not pinned
        uint32_t entry;         // ELF e_entry
        uint32_t crc32;         // CRC32 of the whole ELF (PS2Recomp override key)
        bool supported;         // primary target ready for boot
    };

    const KnownBuild *findKnownBuild(std::string_view serial);

    struct ValidationResult
    {
        enum class Status { Ok, UnpinnedRevision, HashMismatch, Unsupported, Missing } status = Status::Missing;
        std::string serial;
        std::string elfSha256;
        std::filesystem::path elfPath;
        std::string message;
        bool bootable() const { return status == Status::Ok || status == Status::UnpinnedRevision; }
    };

    // Reads SYSTEM.CNF in gameDir, locates the boot ELF and checks it.
    ValidationResult validateGameDir(const std::filesystem::path &gameDir, bool checkHash);

    // Extracts the full disc to gameDir (skips files already present with the right size).
    bool extractIso(const std::filesystem::path &iso, const std::filesystem::path &gameDir, std::string *error);
}
