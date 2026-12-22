// Self-contained tests for sr_core (no game data required).
#include "core/settings.h"
#include "core/sha256.h"
#include "sr_ipu_csc.h"
#include "sr_save_store.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

static int g_fail = 0;
#define CHECK(cond)                                                     \
    do                                                                  \
    {                                                                   \
        if (!(cond)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); ++g_fail; } \
    } while (0)

// Memory card storage (runtime_patches/include/sr_save_store.h).
// Movie colours: the SIMD conversion must equal the reference for every chroma pair, over all luma values.
static void testIpuColours()
{
    uint8_t luma[256], cb[64], cr[64], want[1024], got[1024];
    int bad = 0;
    for (int pass = 0; pass < 16; ++pass)
    {
        const uint32_t th0 = pass & 1 ? 16u + pass * 31u : 0u, th1 = pass & 2 ? 40u + pass * 31u : 0u;
        for (int pair = 0; pair < 65536; pair += 64)
        {
            for (int i = 0; i < 64; ++i)
                cb[i] = static_cast<uint8_t>((pair + i) >> 8), cr[i] = static_cast<uint8_t>(pair + i);
            for (int i = 0; i < 256; ++i)
                luma[i] = static_cast<uint8_t>(i * 167 + pair / 64 * 91 + pass * 53);
            sr::ipu::cscRgb32Scalar(luma, cb, cr, th0, th1, want);
            sr::ipu::cscRgb32(luma, cb, cr, th0, th1, got);
            bad += std::memcmp(want, got, sizeof(got)) != 0;
        }
    }
    CHECK(bad == 0);
}

static void testSaves()
{
    namespace fs = std::filesystem;
    namespace sv = sr::save;
    const fs::path root = fs::temp_directory_path() / fs::path(L"sr_save_test_\u00e7\u65e5"); // letters outside the code page
    fs::remove_all(root);
    const fs::path card = root / "mc0", folder = card / "GAME01", file = folder / "GAME01";
    fs::create_directories(folder);
    auto read = [](const fs::path &p) {
        std::string s;
        if (std::FILE *f = sv::open(p, "rb")) { for (int ch; (ch = std::fgetc(f)) != EOF;) s.push_back(static_cast<char>(ch)); std::fclose(f); }
        return s;
    };
    auto count = [](const fs::path &p) { std::error_code ec; size_t n = 0; for (const auto &e : fs::directory_iterator(p, ec)) { (void)e; ++n; } return n; };
    auto write = [&](const char *text, bool keep) {
        sv::Writer w;
        std::FILE *f = w.open(card, file, keep, false);
        w.wrote();
        return f && std::fputs(text, f) >= 0 && w.commit();
    };

    CHECK(write("first", false));
    CHECK(read(file) == "first");
    CHECK(write("SEC", true)); // no truncation: the rest of the old content stays
    CHECK(read(file) == "SECst");
    CHECK(count(sv::pendingDir(card)) == 0);

    { // a crash: the file is never closed; the old save stays and the leftover goes away on the next start
        sv::Writer w;
        std::FILE *f = w.open(card, file, false, false);
        CHECK(f != nullptr);
        std::fputs("half", f);
        std::fflush(f);
        CHECK(read(file) == "SECst" && count(sv::pendingDir(card)) == 1);
        std::fclose(f);
        fs::create_directories(card / "GAME02"); // a new save that never got a file
        sv::clearPending(card);
        CHECK(count(sv::pendingDir(card)) == 0 && read(file) == "SECst" && !fs::exists(card / "GAME02"));
    }
    { // opened for writing but only read: the file is not touched
        const auto date = fs::last_write_time(file) - std::chrono::hours(24);
        fs::last_write_time(file, date);
        sv::Writer w;
        CHECK(w.open(card, file, true, false) != nullptr && w.commit());
        CHECK(fs::last_write_time(file) == date && read(file) == "SECst" && count(sv::pendingDir(card)) == 0);
    }
    { // a failed write (disk full) never replaces the save
        sv::Writer w;
        std::FILE *f = w.open(card, file, false, false);
        CHECK(f != nullptr);
        std::fputs("bad", f);
        w.fail();
        CHECK(!w.commit() && read(file) == "SECst" && count(sv::pendingDir(card)) == 0);
    }
    { // flush publishes, and the file can go on
        sv::Writer w;
        std::FILE *f = w.open(card, file, false, false);
        CHECK(f != nullptr);
        std::fputs("one", f);
        CHECK(w.snapshot() && read(file) == "one");
        std::fputs("two", f);
        CHECK(w.commit() && read(file) == "onetwo");
    }

    // Backups: files of one save share a copy, the copy is the state before it, and old ones go away.
    fs::remove_all(root / "backups");
    CHECK(sv::backup(card, file, false) && sv::backup(card, file) && count(sv::backupsDir(card)) == 1);
    for (const auto &e : fs::directory_iterator(sv::backupsDir(card))) CHECK(read(e.path() / "GAME01") == "onetwo");
    for (int i = 0; i < 30; ++i) CHECK(sv::backup(card, file, false));
    CHECK(write("newest", false) && sv::backup(card, file, false)); // the newest copy is never the one dropped
    { fs::path newest; for (const auto &e : fs::directory_iterator(sv::backupsDir(card))) newest = std::max(newest, e.path()); CHECK(read(newest / "GAME01") == "newest"); }
    CHECK(count(sv::backupsDir(card)) == sv::kBackups);
    CHECK(!sv::backup(card, root / "other", false)); // never outside the card

    // Restore: the oldest copy comes back although making room for a copy of the current save drops it.
    {
        const auto all = sv::backups(card);
        CHECK(all.size() == sv::kBackups && all.front().stamp > all.back().stamp && all.back().folder == "GAME01");
        CHECK(read(file) == "newest" && sv::restore(card, all.back()) && read(file) == "onetwo");
        CHECK(!fs::exists(all.back().path) && read(sv::backups(card).front().path / "GAME01") == "newest");
        CHECK(count(sv::pendingDir(card)) == 0 && count(sv::backupsDir(card)) == sv::kBackups);
        CHECK(!sv::restore(card, all.back()) && read(file) == "onetwo"); // the copy is gone: nothing changes
        const auto left = sv::backups(card);
        fs::remove_all(folder);
        CHECK(sv::restore(card, left.front()) && read(file) == "newest"); // no save on the card
    }

    // Format: the card is empty and the save is in the backups.
    fs::remove_all(root / "backups");
    CHECK(sv::empty(card) && count(card) == 0 && count(sv::backupsDir(card)) == 1);

    // Import: once, without touching the originals or saves already there.
    const fs::path old = root / "game" / "mc0";
    fs::create_directories(old / "GAME01");
    if (std::FILE *f = sv::open(old / "GAME01" / "GAME01", "wb")) { std::fputs("old", f); std::fclose(f); }
    CHECK(sv::importOnce(old, card) == 1 && read(file) == "old" && read(old / "GAME01" / "GAME01") == "old");
    CHECK(write("new", false) && sv::importOnce(old, card) == 0 && read(file) == "new");
    CHECK(sv::empty(card) && sv::importOnce(old, card) == 0 && count(card) == 0);
    CHECK(sv::cardName(fs::path(L"\u65e5")).empty() && sv::cardName("GAME01") == "GAME01");
    fs::remove_all(root);
}

int main()
{
    testSaves();
    // SHA-256 known-answer tests (FIPS 180-2 vectors).
    CHECK(sr::Sha256::ofBuffer("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sr::Sha256::ofBuffer("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(sr::Sha256::ofBuffer(two.data(), two.size()) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    // CRC32 check value.
    CHECK(sr::crc32("123456789", 9) == 0xCBF43926u);

    // Settings round trip + atomic save.
    const auto file = std::filesystem::temp_directory_path() / "sr_settings_test.toml";
    sr::Settings a;
    a.paths.isoPath = R"(C:\Games\Sonic "Riders".iso)";
    a.video.windowWidth = 2560;
    a.video.windowHeight = 1080;
    a.video.fullscreen = true;
    a.boot.skipFmv = true;
    a.ui.language = "pt";
    a.ui.menuHint = false;
    CHECK(a.save(file));
    sr::Settings b;
    CHECK(b.load(file));
    CHECK(b.paths.isoPath == a.paths.isoPath);
    CHECK(b.video.windowWidth == 2560 && b.video.windowHeight == 1080);
    CHECK(b.video.fullscreen && b.boot.skipFmv);
    CHECK(b.ui.language == "pt" && !b.ui.menuHint);
    b.resetVideo();
    CHECK(b.video.windowWidth == 1280 && !b.video.fullscreen);
    std::filesystem::remove(file);

    testIpuColours();

    std::printf(g_fail ? "%d test(s) failed\n" : "all core tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
