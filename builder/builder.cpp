// SonicRidersBuilder: takes the player's own Sonic Riders (USA) disc image and builds the native game.
//
// This program holds no game data. It reads the image the player gives it, translates that image's
// executable to C++ with PS2Recomp, and compiles the result with the C++ tools installed on this
// computer. What it produces (generated/, build/, SonicRiders/) derives from the disc: for personal use only.
//
//   SonicRidersBuilder.exe [disc.iso] [--yes] [--jobs N]
//   --yes: no questions (never installs, deletes or starts anything)

#include "core/iso9660.h"
#include "core/sha256.h"

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
    constexpr const char *kSerial = "SLUS_213.31";
    constexpr const char *kElfSha256 = "888e8395e80a294598b32f47c73fbeca552a2b003fe986b9b9dcef8517fbab83";
    constexpr uint64_t kGiB = 1ull << 30;
    constexpr uint64_t kSpaceNeeded = 12 * kGiB;
    constexpr size_t kMaxRoot = 90; // the downloaded libraries have long paths of their own

    bool g_portuguese = false;
    bool g_yes = false;
    fs::path g_root;
    std::ofstream g_log;
    std::map<std::wstring, std::wstring, std::less<>> g_env; // of the programs started here (names in upper case)
    HANDLE g_job = nullptr;

    const char *T(const char *pt, const char *en) { return g_portuguese ? pt : en; }

    std::string utf8(const std::wstring &w)
    {
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }
    std::string utf8(const fs::path &p) { return utf8(p.wstring()); }

    void say(const std::string &s)
    {
        std::printf("%s\n", s.c_str());
        std::fflush(stdout);
        g_log << s << std::endl;
    }
    void title(int step, const char *text) { say("\n[" + std::to_string(step) + "/6] " + text); }

    [[noreturn]] void fail(const std::string &s) { throw std::runtime_error(s); }

    bool ask(const std::string &question)
    {
        if (g_yes)
            return false;
        std::printf("%s %s ", question.c_str(), T("[S/N]", "[Y/N]"));
        std::fflush(stdout);
        char line[64]{};
        if (!std::fgets(line, sizeof(line), stdin))
            return false;
        const char c = line[0];
        return c == 's' || c == 'S' || c == 'y' || c == 'Y';
    }

    std::wstring upper(std::wstring s)
    {
        CharUpperBuffW(s.data(), static_cast<DWORD>(s.size()));
        return s;
    }

    // ---- running programs ----------------------------------------------------------------------

    std::wstring quote(const std::wstring &a)
    {
        if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos)
            return a;
        std::wstring o = L"\"";
        size_t slashes = 0;
        for (wchar_t c : a)
        {
            if (c == L'\\')
            {
                ++slashes;
                continue;
            }
            o.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
            slashes = 0;
            o += c;
        }
        o.append(slashes * 2, L'\\');
        return o + L"\"";
    }

    std::wstring environmentBlock()
    {
        std::wstring b;
        for (const auto &[k, v] : g_env)
            b += k + L"=" + v + L'\0';
        return b + L'\0';
    }

    // Runs `command` and hands its output (stdout and stderr) to `sink` as it comes. Returns the exit code.
    int run(std::wstring command, const std::function<void(const char *, size_t)> &sink)
    {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE rd = nullptr, wr = nullptr;
        if (!CreatePipe(&rd, &wr, &sa, 1 << 16))
            fail("CreatePipe");
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
        HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = nul;
        si.hStdOutput = si.hStdError = wr;
        PROCESS_INFORMATION pi{};
        std::wstring env = environmentBlock();
        const BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                       env.data(), g_root.c_str(), &si, &pi);
        const DWORD error = GetLastError();
        CloseHandle(wr);
        CloseHandle(nul);
        if (!ok)
        {
            CloseHandle(rd);
            fail(T("Não consegui iniciar: ", "Could not start: ") + utf8(command) + " (" + std::to_string(error) + ")");
        }
        AssignProcessToJobObject(g_job, pi.hProcess); // closing this window stops the build
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        char buffer[8192];
        DWORD n = 0;
        while (ReadFile(rd, buffer, sizeof(buffer), &n, nullptr) && n)
            sink(buffer, n);
        CloseHandle(rd);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        return static_cast<int>(code);
    }

    std::wstring commandLine(const std::vector<std::wstring> &args)
    {
        std::wstring c;
        for (const auto &a : args)
            c += (c.empty() ? L"" : L" ") + quote(a);
        return c;
    }

    void progress(int done, int total, std::chrono::steady_clock::time_point since)
    {
        const auto s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - since).count();
        const int cells = total > 0 ? done * 30 / total : 0;
        std::string bar(static_cast<size_t>(cells), '#');
        bar.resize(30, '-');
        std::printf("\r    [%s] %3d%%  %d/%d  %02lld:%02lld ", bar.c_str(), total > 0 ? static_cast<int>(100ll * done / total) : 0, done, total,
                    static_cast<long long>(s / 60), static_cast<long long>(s % 60));
        std::fflush(stdout);
    }

    // Runs a step of the build: everything goes to the log, the screen gets Ninja's "[n/m]" as a bar.
    void step(const std::vector<std::wstring> &args, const char *what)
    {
        g_log << "\n> " << utf8(commandLine(args)) << std::endl;
        const auto t0 = std::chrono::steady_clock::now();
        std::string line;
        std::vector<std::string> tail, errors;
        bool bar = false;
        const auto handle = [&]
        {
            if (line.empty())
                return;
            g_log << line << '\n';
            int done = 0, total = 0;
            if (std::sscanf(line.c_str(), "[%d/%d]", &done, &total) == 2 && total > 0)
            {
                progress(done, total, t0);
                bar = true;
            }
            if (errors.size() < 6 && (line.find("error C") != std::string::npos || line.find("error LNK") != std::string::npos ||
                                      line.find("fatal error") != std::string::npos || line.find("CMake Error") != std::string::npos ||
                                      line.find("fatal: ") != std::string::npos))
                errors.push_back(line);
            tail.push_back(line);
            if (tail.size() > 12)
                tail.erase(tail.begin());
            line.clear();
        };
        const int code = run(commandLine(args), [&](const char *p, size_t n)
                             {
                                 for (size_t i = 0; i < n; ++i)
                                     if (p[i] == '\n' || p[i] == '\r')
                                         handle();
                                     else
                                         line += p[i];
                             });
        handle();
        g_log.flush();
        if (bar)
            std::printf("\n");
        if (code == 0)
            return;
        std::string m = std::string(T("Falhou: ", "Failed: ")) + what + "\n";
        for (const auto &l : errors.empty() ? tail : errors)
            m += "    " + l.substr(0, 300) + "\n";
        fail(m);
    }

    // ---- tools ---------------------------------------------------------------------------------

    void setEnv(const std::wstring &name, const std::wstring &value) { g_env[upper(name)] = value; }

    void readOwnEnvironment()
    {
        g_env.clear();
        wchar_t *block = GetEnvironmentStringsW();
        for (const wchar_t *p = block; *p; p += std::wcslen(p) + 1)
        {
            const std::wstring e = p;
            const size_t eq = e.find(L'=', 1);
            if (eq != std::wstring::npos)
                g_env[upper(e.substr(0, eq))] = e.substr(eq + 1);
        }
        FreeEnvironmentStringsW(block);
    }

    // What the installers wrote to the registry: a program installed a minute ago is not in our own PATH.
    std::wstring registryPath(HKEY hive, const wchar_t *key)
    {
        DWORD bytes = 0;
        if (RegGetValueW(hive, key, L"Path", RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS)
            return {};
        std::wstring s(bytes / sizeof(wchar_t), L'\0');
        if (RegGetValueW(hive, key, L"Path", RRF_RT_REG_SZ, nullptr, s.data(), &bytes) != ERROR_SUCCESS)
            return {};
        s.resize(std::wcslen(s.c_str()));
        return s;
    }

    fs::path onPath(const wchar_t *exe)
    {
        const auto it = g_env.find(L"PATH");
        if (it == g_env.end())
            return {};
        wchar_t found[MAX_PATH * 4];
        const DWORD n = SearchPathW(it->second.c_str(), exe, nullptr, static_cast<DWORD>(std::size(found)), found, nullptr);
        return n && n < std::size(found) ? fs::path(found) : fs::path();
    }

    fs::path installerDir()
    {
        const auto it = g_env.find(L"PROGRAMFILES(X86)");
        return (it == g_env.end() ? fs::path(L"C:\\Program Files (x86)") : fs::path(it->second)) / L"Microsoft Visual Studio" / L"Installer";
    }

    fs::path findVisualStudio()
    {
        const fs::path vswhere = installerDir() / L"vswhere.exe";
        if (!fs::exists(vswhere))
            return {};
        std::string out;
        run(commandLine({vswhere.wstring(), L"-latest", L"-products", L"*", L"-requires", L"Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                         L"-property", L"installationPath", L"-utf8"}),
            [&](const char *p, size_t n) { out.append(p, n); });
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
            out.pop_back();
        if (out.empty())
            return {};
        const fs::path vs = fs::u8path(out);
        return fs::exists(vs / L"Common7" / L"Tools" / L"VsDevCmd.bat") ? vs : fs::path();
    }

    // Takes over the environment of the Visual Studio command prompt.
    void loadVisualStudio(const fs::path &vs)
    {
        setEnv(L"PATH", installerDir().wstring() + L";" + g_env[L"PATH"]);
        std::string raw;
        run(L"cmd.exe /u /d /s /c \"\"" + (vs / L"Common7" / L"Tools" / L"VsDevCmd.bat").wstring() +
                L"\" -arch=x64 -host_arch=x64 -no_logo >nul 2>nul && set\"",
            [&](const char *p, size_t n) { raw.append(p, n); });
        std::wstring text(raw.size() / 2, L'\0');
        std::memcpy(text.data(), raw.data(), text.size() * 2);
        std::wistringstream in(text);
        std::wstring line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == L'\r')
                line.pop_back();
            const size_t eq = line.find(L'=', 1);
            if (eq != std::wstring::npos)
                g_env[upper(line.substr(0, eq))] = line.substr(eq + 1);
        }
        if (onPath(L"cl.exe").empty())
            fail(T("O compilador do Visual Studio não respondeu. Abra o Visual Studio Installer e confira \"Desenvolvimento para desktop com C++\".",
                   "The Visual Studio compiler did not answer. Open the Visual Studio Installer and check \"Desktop development with C++\"."));
    }

    struct Tool
    {
        const char *name;
        std::wstring winget; // arguments after "winget install"
        bool missing;
    };

    std::vector<Tool> checkTools(fs::path &vs)
    {
        readOwnEnvironment();
        g_env[L"PATH"] += L";" + registryPath(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment") + L";" +
                          registryPath(HKEY_CURRENT_USER, L"Environment");
        vs = findVisualStudio();
        if (!vs.empty())
            loadVisualStudio(vs);
        return {
            {"Visual Studio Build Tools 2022 (C++)",
             L"--id Microsoft.VisualStudio.2022.BuildTools -e --override \"--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended\"",
             vs.empty()},
            {"CMake", L"--id Kitware.CMake -e", onPath(L"cmake.exe").empty()},
            {"Ninja", L"--id Ninja-build.Ninja -e", onPath(L"ninja.exe").empty()},
            {"Git", L"--id Git.Git -e", onPath(L"git.exe").empty()},
        };
    }

    void prepareTools()
    {
        fs::path vs;
        std::vector<Tool> tools = checkTools(vs);
        const auto anyMissing = [&] { return std::any_of(tools.begin(), tools.end(), [](const Tool &t) { return t.missing; }); };
        for (const Tool &t : tools)
            say(std::string("    ") + (t.missing ? T("falta ", "missing ") : "ok    ") + t.name);
        if (!anyMissing())
            return;
        say(T("\n    São programas gratuitos dos próprios fabricantes. O maior (Visual Studio Build Tools) ocupa cerca de 7 GB.",
              "\n    These are free programs from their own makers. The largest (Visual Studio Build Tools) takes about 7 GB."));
        if (!ask(T("    Instalar o que falta agora, pelo winget? Ao aceitar, você concorda com a licença de cada um.",
                   "    Install what is missing now, with winget? By accepting you agree to each one's licence.")))
        {
            std::string m = T("Instale o que falta e abra este programa de novo:\n", "Install what is missing and start this program again:\n");
            for (const Tool &t : tools)
                if (t.missing)
                    m += "    winget install " + utf8(t.winget) + "\n";
            fail(m);
        }
        for (const Tool &t : tools)
        {
            if (!t.missing)
                continue;
            say(std::string("\n    ") + t.name + "...");
            // In this same window: winget shows its progress and Windows may ask for permission.
            std::wstring command = L"winget.exe install " + t.winget;
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
                fail(T("O winget não está neste Windows. Instale o \"Instalador de Aplicativo\" pela Microsoft Store.",
                       "winget is not on this Windows. Install \"App Installer\" from the Microsoft Store."));
            CloseHandle(pi.hThread);
            WaitForSingleObject(pi.hProcess, INFINITE);
            CloseHandle(pi.hProcess);
        }
        tools = checkTools(vs);
        for (const Tool &t : tools)
            if (t.missing)
                fail(std::string(t.name) + T(" ainda não foi encontrado. Reinicie o computador e abra este programa de novo.",
                                             " is still not found. Restart the computer and start this program again."));
    }

    // ---- the disc ------------------------------------------------------------------------------

    fs::path chooseIso()
    {
        wchar_t file[4096]{};
        OPENFILENAMEW o{};
        o.lStructSize = sizeof(o);
        o.lpstrFilter = L"PS2 (*.iso)\0*.iso\0*.*\0*.*\0";
        o.lpstrFile = file;
        o.nMaxFile = static_cast<DWORD>(std::size(file));
        o.lpstrTitle = g_portuguese ? L"Escolha a ISO do seu Sonic Riders (USA)" : L"Choose the ISO of your Sonic Riders (USA)";
        o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
        return GetOpenFileNameW(&o) ? fs::path(file) : fs::path();
    }

    std::vector<uint8_t> openDisc(sr::Iso9660 &disc, const fs::path &iso)
    {
        std::string error;
        if (!disc.open(iso, &error))
            fail(T("Este arquivo não é uma imagem de disco ISO válida.", "This file is not a valid ISO disc image."));
        const auto *elf = disc.find(kSerial);
        if (!elf)
            fail(disc.find("SLES_539.55")
                     ? T("Esta é a versão europeia. Por enquanto só a americana (SLUS-21331) funciona.",
                         "This is the European version. Only the American one (SLUS-21331) works for now.")
                     : T("Este disco não é o Sonic Riders americano de PS2 (SLUS-21331).", "This disc is not the American PS2 Sonic Riders (SLUS-21331)."));
        const auto data = disc.read(*elf);
        if (!data || sr::Sha256::ofBuffer(data->data(), data->size()) != kElfSha256)
            fail(T("O executável desta ISO é diferente do esperado: outra revisão, imagem modificada ou cópia com defeito.",
                   "This ISO's executable differs from the expected one: another revision, a modified image or a bad dump."));
        for (const auto &e : disc.entries())
            if (e.path.find("..") != std::string::npos || e.path.find(':') != std::string::npos || e.path.find('\\') != std::string::npos)
                fail(T("Esta ISO tem nomes de arquivo inválidos.", "This ISO holds invalid file names."));
        return *data;
    }

    void extractDisc(sr::Iso9660 &disc, const fs::path &to)
    {
        uint64_t total = 0, done = 0;
        for (const auto &e : disc.entries())
            total += e.isDir ? 0 : e.size;
        const auto t0 = std::chrono::steady_clock::now();
        for (const auto &e : disc.entries())
        {
            if (e.isDir)
                continue;
            const fs::path file = to / e.path;
            std::error_code ec;
            if (!(fs::exists(file, ec) && fs::file_size(file, ec) == e.size))
            {
                std::string error;
                if (!disc.extract(e, file, &error) || fs::file_size(file, ec) != e.size)
                    fail(T("Não consegui extrair ", "Could not extract ") + e.path + ". " + error);
            }
            done += e.size;
            progress(static_cast<int>(done >> 20), static_cast<int>(total >> 20), t0);
        }
        std::printf("\n");
    }

    // ---- translation ---------------------------------------------------------------------------

    std::string readText(const fs::path &p)
    {
        std::ifstream f(p, std::ios::binary);
        if (!f)
            fail(T("Arquivo do projeto ausente: ", "Project file missing: ") + utf8(p) + T(". Baixe a pasta completa.", ". Download the whole folder."));
        std::ostringstream s;
        s << f.rdbuf();
        return s.str();
    }

    bool sameFile(const fs::path &a, const fs::path &b)
    {
        std::error_code ec;
        if (!fs::exists(b, ec) || fs::file_size(a) != fs::file_size(b))
            return false;
        return readText(a) == readText(b);
    }

    // Unchanged files keep their time stamps, so that a second run compiles only what changed.
    size_t sync(const fs::path &from, const fs::path &to)
    {
        fs::create_directories(to);
        std::set<std::wstring> names;
        for (const auto &e : fs::directory_iterator(from))
        {
            if (!e.is_regular_file())
                continue;
            const fs::path name = e.path().filename();
            names.insert(name.wstring());
            if (!sameFile(e.path(), to / name))
            {
                fs::remove(to / name);
                fs::rename(e.path(), to / name);
            }
        }
        std::vector<fs::path> stale;
        for (const auto &e : fs::directory_iterator(to))
            if (e.is_regular_file() && !names.count(e.path().filename().wstring()))
                stale.push_back(e.path());
        for (const auto &p : stale)
            fs::remove(p);
        fs::remove_all(from);
        return names.size();
    }

    void replaceAll(std::string &s, const std::string &what, const std::string &with)
    {
        for (size_t at = 0; (at = s.find(what, at)) != std::string::npos; at += with.size())
            s.replace(at, what.size(), with);
    }

    std::string slashes(const fs::path &p) { return utf8(p.generic_wstring()); }

    void translateGame(const fs::path &elf, const fs::path &build)
    {
        fs::path recomp;
        for (const auto &e : fs::recursive_directory_iterator(build / "ps2recomp_tools"))
            if (e.path().filename() == "ps2_recomp.exe")
                recomp = e.path();
        if (recomp.empty())
            fail("ps2_recomp.exe");
        const fs::path out = g_root / "build" / "recomp_out", config = g_root / "build" / "recomp.toml";
        fs::remove_all(out);
        fs::create_directories(out);
        std::string text = readText(g_root / "config" / "recomp.toml");
        replaceAll(text, "@ELF@", slashes(elf));
        replaceAll(text, "@OUTPUT@", slashes(out));
        replaceAll(text, "@FUNCTIONS@", slashes(g_root / "config" / "functions.csv"));
        std::ofstream(config, std::ios::binary) << text;
        step({recomp.wstring(), config.wstring()}, T("traduzir o programa do disco", "translating the disc's program"));
        const size_t n = sync(out, g_root / "generated");
        if (n < 1000 || !fs::exists(g_root / "generated" / "register_functions.cpp"))
            fail(T("A tradução do programa saiu incompleta.", "The translation of the program is incomplete."));
        say("    " + std::to_string(n) + T(" arquivos gerados", " files generated"));
    }

    // Same as hashCode() in src/runtime_patches/sr_vu1_fast.h.
    uint64_t imageHash(const std::vector<uint8_t> &image)
    {
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < image.size(); i += 8)
        {
            uint64_t w;
            std::memcpy(&w, &image[i], 8);
            h = (h ^ w) * 1099511628211ull;
        }
        return h;
    }

    // The graphics microprograms are also inside the disc's program. config/vu1_images.txt only says where each piece
    // is; the bytes come from the player's disc and vu1_replay turns them into C++ (generated/vu1_aot).
    void translateGraphics(const std::vector<uint8_t> &elf, const fs::path &build)
    {
        const fs::path images = g_root / "build" / "vu1_images", aot = g_root / "build" / "vu1_out";
        fs::remove_all(images);
        fs::remove_all(aot);
        fs::create_directories(images);
        fs::create_directories(aot);
        std::vector<std::wstring> args = {(build / "vu1_replay.exe").wstring(), L"-translate", aot.wstring()};
        std::istringstream in(readText(g_root / "config" / "vu1_images.txt"));
        std::string line;
        size_t count = 0;
        while (std::getline(in, line))
        {
            if (line.empty() || line[0] == '#' || line[0] == '\r')
                continue;
            std::istringstream l(line);
            std::string hash, entries, piece;
            l >> hash >> entries;
            std::vector<uint8_t> image(0x4000);
            while (l >> piece)
            {
                unsigned to = 0, from = 0, size = 0;
                if (std::sscanf(piece.c_str(), "%x:%x:%x", &to, &from, &size) != 3 || size > image.size() || to > image.size() - size ||
                    size > elf.size() || from > elf.size() - size)
                    fail("config/vu1_images.txt");
                std::memcpy(&image[to], &elf[from], size);
            }
            if (imageHash(image) != std::strtoull(hash.c_str(), nullptr, 16))
                fail("config/vu1_images.txt: " + hash);
            std::replace(entries.begin(), entries.end(), ',', ' ');
            std::ofstream(aot / ("vu1_aot_" + hash + ".cpp"), std::ios::binary) << "// entries: " << entries << "\n";
            const fs::path bin = images / (hash + ".bin");
            std::ofstream(bin, std::ios::binary).write(reinterpret_cast<const char *>(image.data()), static_cast<std::streamsize>(image.size()));
            args.push_back(bin.lexically_relative(g_root).wstring());
            ++count;
        }
        const std::wstring path = g_env[L"PATH"];
        g_env[L"PATH"] = (build / "ThirdParty" / "ffmpeg-prefix" / "src" / "ffmpeg_external" / "bin").wstring() + L";" + path;
        step(args, T("traduzir os microprogramas gráficos", "translating the graphics microprograms"));
        g_env[L"PATH"] = path;
        for (const auto &e : fs::directory_iterator(aot))
            if (e.file_size() < 1000 && e.path().extension() == ".cpp")
                fail(T("Microprograma gráfico sem tradução: ", "Graphics microprogram not translated: ") + utf8(e.path().filename()));
        sync(aot, g_root / "generated" / "vu1_aot");
        fs::remove_all(images);
        say("    " + std::to_string(count) + T(" microprogramas gráficos", " graphics microprograms"));
    }

    // ---- everything ----------------------------------------------------------------------------

    void copyGame(const fs::path &build, const fs::path &out)
    {
        fs::create_directories(out);
        for (const auto &e : fs::directory_iterator(build))
            if (e.is_regular_file() && (e.path().extension() == ".dll" || e.path().filename() == "SonicRidersRecomp.exe"))
                fs::copy_file(e.path(), out / e.path().filename(), fs::copy_options::overwrite_existing);
        // The C++ runtime of the compiler used, so that the game does not depend on what Windows has installed.
        if (const auto redist = g_env.find(L"VCTOOLSREDISTDIR"); redist != g_env.end())
        {
            std::error_code ec;
            for (const auto &dir : fs::directory_iterator(fs::path(redist->second) / L"x64", ec))
                if (dir.path().extension() == L".CRT")
                    for (const auto &e : fs::directory_iterator(dir.path()))
                        fs::copy_file(e.path(), out / e.path().filename(), fs::copy_options::overwrite_existing);
        }
        std::ofstream(out / "Jogar.bat", std::ios::binary)
            << "@echo off\r\ncd /d \"%~dp0\"\r\nstart \"\" \"SonicRidersRecomp.exe\" --game-dir game\r\n";
        std::ofstream(out / "NAO-DISTRIBUIR.txt", std::ios::binary)
            << "Esta pasta foi gerada a partir do SEU disco e contem codigo e arquivos do jogo, que pertencem a SEGA.\r\n"
               "Use so voce. Nao envie nem publique esta pasta nem o .exe.\r\n\r\n"
               "This folder was made from YOUR disc and holds the game's code and files, which belong to SEGA.\r\n"
               "For your own use only. Do not share or publish this folder or the .exe.\r\n";
    }

    void build(fs::path iso, unsigned jobs)
    {
        if (!fs::exists(g_root / "CMakeLists.txt") || !fs::exists(g_root / "config" / "recomp.toml"))
            fail(T("Este programa precisa ficar dentro da pasta do projeto, ao lado de CMakeLists.txt.",
                   "This program must stay in the project folder, next to CMakeLists.txt."));
        const std::wstring where = g_root.wstring();
        if (where.size() > kMaxRoot || std::any_of(where.begin(), where.end(), [](wchar_t c) { return c > 126; }))
            fail(std::string(T("Mova a pasta do projeto para um caminho curto e sem acentos, por exemplo C:\\SonicRiders. Agora ela está em:\n    ",
                               "Move the project folder to a short path without accents, such as C:\\SonicRiders. It is now in:\n    ")) + utf8(where));
        MEMORYSTATUSEX memory{sizeof(memory)};
        GlobalMemoryStatusEx(&memory);
        const unsigned ram = static_cast<unsigned>((memory.ullTotalPhys + kGiB / 2) / kGiB);
        const unsigned cores = std::max(1ul, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
        const unsigned heavy = jobs ? jobs : std::clamp(std::min(ram / 5u, cores / 2u), 1u, 12u); // game code: 2 to 4 GB each
        const unsigned light = std::clamp(std::min(ram, cores), 1u, 64u);

        title(1, T("Conferindo a ISO", "Checking the ISO"));
        if (iso.empty())
            iso = chooseIso();
        if (iso.empty())
            fail(T("Nenhuma ISO escolhida.", "No ISO chosen."));
        sr::Iso9660 disc;
        const std::vector<uint8_t> elf = openDisc(disc, iso);
        say(T("    Sonic Riders (USA), conferido", "    Sonic Riders (USA), verified"));
        const fs::path out = g_root / "SonicRiders", bin = g_root / "build" / "release";
        if (!fs::exists(out / "SonicRidersRecomp.exe") && !fs::exists(bin / "SonicRidersRecomp.exe"))
        {
            const uint64_t space = fs::space(g_root).available;
            if (space < kSpaceNeeded)
                fail(T("Espaço em disco insuficiente. Livre: ", "Not enough disk space. Free: ") + std::to_string(space / kGiB) + " GB; " +
                     T("necessário: ", "needed: ") + std::to_string(kSpaceNeeded / kGiB) + " GB.");
        }

        title(2, T("Conferindo os programas necessários", "Checking the programs needed"));
        prepareTools();
        setEnv(L"GIT_CONFIG_COUNT", L"1");
        setEnv(L"GIT_CONFIG_KEY_0", L"core.longpaths");
        setEnv(L"GIT_CONFIG_VALUE_0", L"true");
        setEnv(L"GIT_TERMINAL_PROMPT", L"0");

        title(3, T("Extraindo o disco", "Extracting the disc"));
        extractDisc(disc, out / "game");

        const std::wstring cmake = onPath(L"cmake.exe").wstring();
        const std::vector<std::wstring> configure = {
            cmake, L"-S", L".", L"-B", L"build/release", L"-G", L"Ninja", L"-DCMAKE_BUILD_TYPE=Release", L"-DCMAKE_C_COMPILER=cl", L"-DCMAKE_CXX_COMPILER=cl",
            L"-DSR_VULKAN_PREBUILT=ON", L"-DSR_HEAVY_JOBS=" + std::to_wstring(heavy)};
        const auto target = [&](const wchar_t *name) -> std::vector<std::wstring>
        { return {cmake, L"--build", L"build/release", L"--parallel", std::to_wstring(light), L"--target", name}; };

        title(4, T("Preparando o tradutor (baixa as bibliotecas livres na primeira vez)", "Preparing the translator (downloads the free libraries the first time)"));
        step(configure, T("preparar o projeto (precisa de internet)", "configuring the project (needs the internet)"));
        step(target(L"ps2recomp_tools"), T("compilar o tradutor", "building the translator"));
        step(target(L"vu1_replay"), T("compilar o tradutor gráfico", "building the graphics translator"));

        title(5, T("Traduzindo o jogo do seu disco para C++", "Translating the game on your disc to C++"));
        translateGame(out / "game" / kSerial, bin);
        translateGraphics(elf, bin);

        title(6, T("Compilando o jogo: a parte demorada, cerca de 30 minutos em um computador de 6 núcleos",
                   "Building the game: the long part, about 30 minutes on a 6-core computer"));
        step(configure, T("preparar o projeto", "configuring the project"));
        step(target(L"SonicRidersRecomp"), T("compilar o jogo", "building the game"));
        copyGame(bin, out);
    }
}

int wmain(int argc, wchar_t **argv)
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8); // CMake reads the compiler's messages with this one; if they differ, Ninja loses track of the headers
    g_portuguese = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE;
    SetConsoleTitleW(L"Sonic Riders Recomp");
    wchar_t self[4096]{};
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    g_root = fs::path(self).parent_path();
    g_job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &limit, sizeof(limit));

    fs::path iso;
    unsigned jobs = 0;
    for (int i = 1; i < argc; ++i)
    {
        const std::wstring a = argv[i];
        if (a == L"--yes")
            g_yes = true;
        else if (a == L"--jobs" && i + 1 < argc)
            jobs = static_cast<unsigned>(std::wcstoul(argv[++i], nullptr, 10));
        else
            iso = fs::absolute(a);
    }

    int result = 0;
    const fs::path log = g_root / "build" / "builder.log";
    try
    {
        std::error_code ec;
        fs::create_directories(log.parent_path(), ec);
        g_log.open(log, std::ios::trunc);
        say("Sonic Riders Recomp");
        say(T("Cria o jogo para PC a partir da SUA ISO de Sonic Riders (PS2, USA). Nenhum arquivo do jogo vem neste programa.",
              "Builds the PC game from YOUR Sonic Riders ISO (PS2, USA). This program comes with no game files."));
        const auto t0 = std::chrono::steady_clock::now();
        build(iso, jobs);
        const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(std::chrono::steady_clock::now() - t0).count();
        const fs::path out = g_root / "SonicRiders";
        say(T("\nPronto em ", "\nDone in ") + std::to_string(minutes) + T(" min. O jogo está em:\n    ", " min. The game is in:\n    ") + utf8(out / "Jogar.bat"));
        say(T("Essa pasta contém código e arquivos da SEGA: é só para o seu uso, não a distribua.",
              "That folder holds SEGA's code and files: for your own use only, do not share it."));
        if (ask(T("Apagar os arquivos temporários da compilação (build e generated)? O jogo continua funcionando.",
                  "Delete the build's temporary files (build and generated)? The game keeps working.")))
        {
            g_log.close();
            fs::remove_all(g_root / "build", ec);
            fs::remove_all(g_root / "generated", ec);
        }
        if (ask(T("Abrir o jogo agora?", "Start the game now?")))
            ShellExecuteW(nullptr, L"open", (out / "Jogar.bat").c_str(), nullptr, out.c_str(), SW_SHOWNORMAL);
    }
    catch (const std::exception &e)
    {
        result = 1;
        say(std::string("\n") + T("NÃO DEU CERTO. ", "IT DID NOT WORK. ") + e.what());
        say(T("Registro completo: ", "Full log: ") + utf8(log));
    }
    if (!g_yes)
    {
        std::printf("%s", T("\nAperte Enter para fechar.", "\nPress Enter to close."));
        std::fflush(stdout);
        std::getchar();
    }
    return result;
}
