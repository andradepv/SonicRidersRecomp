// See menu.h. Drawn with Dear ImGui by the window's thread, after the game's picture.
//
// Every option is a line that left and right change, so that a gamepad, the keyboard and the mouse work the same way.
// A gamepad is fed to ImGui as arrow keys and space, by the position of its buttons: the menu can be used, and the
// controls put right, whatever they were changed to.

#include "ui/menu.h"
#include "ui/host.h"

#include "core/log.h"
#include "input/config.h"
#include "input/edit.h"
#include "input/input_system.h"
#include "ps2_runtime.h"
#include "sr_host_menu.h"
#include "sr_widescreen.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "raylib.h"
#include "rlImGui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace sr::input_glue // overrides/pad_input.cpp
{
    sr::input::InputSystem *system();
    void setMenuOpen(bool open);
    sr::input::RawGamepadState menuPad(int player);
}

namespace
{
    using namespace sr::input;
    namespace glue = sr::input_glue;
    using PadButton = sr::input::GamepadButton; // raylib has these names too
    using PadAxis = sr::input::GamepadAxis;

    enum class Page { Game, Video, Controls, Tuning, Saves, Count };
    enum class Dialog { None, Capture, Measure, Confirm };
    enum class Ask { Restart, Quit, Restore, ResetControls };

    sr::ui::MenuContext g_ctx;
    sr::ui::Leaving g_leaving;
    ImFont *g_font = nullptr;
    bool g_open = false, g_portuguese = true;
    bool g_settingsDirty = false, g_inputDirty = false, g_windowDirty = false;
    Page g_page = Page::Game;
    Dialog g_dialog = Dialog::None;
    Ask g_ask = Ask::Quit;
    std::string g_focused, g_wantFocus; // line under the cursor; line to put it on in this frame (kFirst: the first)
    std::string g_nextFocus;            // and in the next one: the lines still to come now belong to the screen being left
    const std::string kFirst = "*";
    std::string g_help, g_notice;
    double g_started = 0.0;
    RawGamepadState g_before; // gamepads in the previous frame
    bool g_padMuted = false;  // wait until everything is let go before it moves the menu again

    int g_player = 0, g_stick = 0, g_target = 0;
    BindingCapture g_capture;
    StickMeasure g_measure;
    double g_captureEnds = 0.0;
    std::vector<sr::save::Backup> g_backups;
    std::vector<std::string> g_backupText;
    std::string g_currentSave;
    size_t g_chosenBackup = 0;

    constexpr ImU32 kAccent = IM_COL32(56, 200, 238, 255), kText = IM_COL32(238, 244, 250, 255), kDim = IM_COL32(150, 166, 184, 255),
                    kLine = IM_COL32(255, 255, 255, 14), kLineOn = IM_COL32(56, 200, 238, 54), kWarn = IM_COL32(255, 190, 90, 255);

    const char *T(const char *pt, const char *en) { return g_portuguese ? pt : en; }
    float unit() { return ImGui::GetFontSize(); }
    void chooseLanguage()
    {
        const std::string &l = g_ctx.settings->ui.language;
        g_portuguese = l == "pt" || (l != "en" && sr::ui::systemSpeaksPortuguese());
    }

    // ---- lines -------------------------------------------------------------------------------------------------

    struct Line
    {
        bool focused, pressed;
        ImVec2 min, max;
    };

    Line line(const std::string &id, float width, bool enabled, const char *help)
    {
        if (!enabled) ImGui::BeginDisabled();
        const bool pressed = ImGui::InvisibleButton(id.c_str(), ImVec2(width, unit() * 1.75f), ImGuiButtonFlags_EnableNav);
        if (enabled && (g_wantFocus == id || g_wantFocus == kFirst))
        {
            ImGui::FocusItem();
            ImGui::SetNavCursorVisible(true);
            g_wantFocus.clear();
        }
        if (enabled && ImGui::IsItemHovered() && (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f)) ImGui::FocusItem();
        const Line l{enabled && ImGui::IsItemFocused(), enabled && pressed, ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        if (!enabled) ImGui::EndDisabled();
        if (l.focused)
        {
            g_focused = id;
            if (help) g_help = help;
        }
        ImDrawList *d = ImGui::GetWindowDrawList();
        d->AddRectFilled(l.min, l.max, l.focused ? kLineOn : kLine, unit() * 0.25f);
        if (l.focused) d->AddRect(l.min, l.max, kAccent, unit() * 0.25f, 0, std::max(1.0f, unit() * 0.08f));
        return l;
    }

    void text(ImVec2 at, ImU32 colour, const std::string &s) { ImGui::GetWindowDrawList()->AddText(at, colour, s.c_str()); }
    float textY(const Line &l) { return (l.min.y + l.max.y - unit()) * 0.5f; }
    std::string fitted(std::string s, float width)
    {
        if (ImGui::CalcTextSize(s.c_str()).x <= width) return s;
        while (!s.empty() && ImGui::CalcTextSize((s + "...").c_str()).x > width)
        {
            while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back(); // whole letters
            if (!s.empty()) s.pop_back();
        }
        return s + "...";
    }

    // A choice: -1 or +1 when changed.
    int choice(const char *label, const std::string &value, const char *help, bool enabled = true)
    {
        const Line l = line(label, ImGui::GetContentRegionAvail().x, enabled, help);
        const float pad = unit() * 0.7f, half = (l.min.x + l.max.x) * 0.5f, y = textY(l), a = unit() * 0.28f, cy = (l.min.y + l.max.y) * 0.5f;
        text(ImVec2(l.min.x + pad, y), enabled ? kText : kDim, label);
        const std::string shown = fitted(value, l.max.x - half - pad * 4.0f);
        const float w = ImGui::CalcTextSize(shown.c_str()).x;
        text(ImVec2((half + l.max.x - w) * 0.5f, y), l.focused ? kAccent : enabled ? kText : kDim, shown);
        if (enabled)
        {
            ImDrawList *d = ImGui::GetWindowDrawList();
            const ImU32 c = l.focused ? kAccent : kDim;
            const float lx = half + pad, rx = l.max.x - pad;
            d->AddTriangleFilled(ImVec2(lx + a, cy - a), ImVec2(lx, cy), ImVec2(lx + a, cy + a), c);
            d->AddTriangleFilled(ImVec2(rx - a, cy - a), ImVec2(rx - a, cy + a), ImVec2(rx, cy), c);
        }
        if (l.focused && ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) return -1;
        if (l.focused && ImGui::IsKeyPressed(ImGuiKey_RightArrow)) return 1;
        if (!l.pressed) return 0;
        return ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::GetIO().MousePos.x < half + (l.max.x - half) * 0.35f && ImGui::GetIO().MousePos.x > half ? -1 : 1;
    }

    bool flag(const char *label, bool &value, const char *help, bool enabled = true)
    {
        if (!choice(label, value ? T("Ligado", "On") : T("Desligado", "Off"), help, enabled)) return false;
        value = !value;
        return true;
    }

    bool percent(const char *label, float &value, float low, float high, const char *help, bool enabled = true)
    {
        const int d = choice(label, std::to_string(static_cast<int>(std::lround(value * 100.0f))) + "%", help, enabled);
        if (!d) return false;
        value = std::clamp(std::round(value * 100.0f + static_cast<float>(d)) / 100.0f, low, high);
        return true;
    }

    bool action(const std::string &label, const char *help, bool enabled = true, const std::string &right = {})
    {
        const Line l = line(label, ImGui::GetContentRegionAvail().x, enabled, help);
        text(ImVec2(l.min.x + unit() * 0.7f, textY(l)), !enabled ? kDim : l.focused ? kAccent : kText, label);
        if (!right.empty()) text(ImVec2(l.max.x - unit() * 0.7f - ImGui::CalcTextSize(right.c_str()).x, textY(l)), kDim, right);
        return l.pressed;
    }

    void heading(const char *s)
    {
        ImGui::Dummy(ImVec2(0.0f, unit() * 0.2f));
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        ImGui::TextWrapped("%s", s);
        ImGui::PopStyleColor();
    }

    void show(Dialog d)
    {
        g_dialog = d;
        g_nextFocus = d == Dialog::None ? (g_focused.empty() ? kFirst : g_focused) : kFirst;
    }

    void ask(Ask what)
    {
        g_ask = what;
        const std::string from = g_focused;
        show(Dialog::Confirm);
        g_focused = from;
    }

    // ---- video -------------------------------------------------------------------------------------------------

    int fittingScale() { return std::clamp((GetMonitorHeight(GetCurrentMonitor()) + 447) / 448, 1, 4); }
    void applyRenderer()
    {
        const auto &v = g_ctx.settings->video;
        g_srGsScale.store(!v.gpu ? 0 : v.internalScale ? v.internalScale : fittingScale());
    }

    // Outside the ImGui frame: it changes the size of the window.
    void applyWindow()
    {
        const auto &v = g_ctx.settings->video;
        const int monitor = GetCurrentMonitor();
        if (v.fullscreen != IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE))
        {
            ToggleBorderlessWindowed();
            if (v.fullscreen) SetWindowSize(GetMonitorWidth(monitor), GetMonitorHeight(monitor) + 1); // see PS2Runtime::initialize
        }
        if (!v.fullscreen && (GetScreenWidth() != v.windowWidth || GetScreenHeight() != v.windowHeight))
        {
            SetWindowSize(v.windowWidth, v.windowHeight);
            const Vector2 at = GetMonitorPosition(monitor);
            SetWindowPosition(static_cast<int>(at.x) + std::max(0, (GetMonitorWidth(monitor) - v.windowWidth) / 2),
                              static_cast<int>(at.y) + std::max(32, (GetMonitorHeight(monitor) - v.windowHeight) / 2));
        }
        if (v.vsync != IsWindowState(FLAG_VSYNC_HINT)) v.vsync ? SetWindowState(FLAG_VSYNC_HINT) : ClearWindowState(FLAG_VSYNC_HINT);
    }

    void videoPage()
    {
        auto &v = g_ctx.settings->video;
        bool window = flag(T("Tela cheia", "Full screen"), v.fullscreen, T("Ocupa o monitor inteiro.", "Fills the whole monitor."));

        std::vector<std::pair<int, int>> sizes;
        for (const auto &s : {std::pair{640, 480}, {960, 540}, {1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}})
            if (s.first <= GetMonitorWidth(GetCurrentMonitor()) && s.second <= GetMonitorHeight(GetCurrentMonitor())) sizes.push_back(s);
        if (sizes.empty()) sizes.push_back({640, 480});
        if (const int d = choice(T("Tamanho da janela", "Window size"), std::to_string(v.windowWidth) + " x " + std::to_string(v.windowHeight),
                                 T("Vale quando a tela cheia está desligada.", "Used when full screen is off."), !v.fullscreen))
        {
            const int n = static_cast<int>(sizes.size());
            int at = static_cast<int>(std::find(sizes.begin(), sizes.end(), std::pair{v.windowWidth, v.windowHeight}) - sizes.begin());
            at = at == n ? (d > 0 ? 0 : n - 1) : (at + d + n) % n;
            v.windowWidth = sizes[static_cast<size_t>(at)].first;
            v.windowHeight = sizes[static_cast<size_t>(at)].second;
            window = true;
        }
        if (flag(T("Corridas em widescreen", "Widescreen races"), v.widescreen,
                 T("Mostra mais da pista dos lados, sem esticar. Menus e vídeos continuam em 4:3.", "Shows more of the track at the sides, nothing stretched. Menus and movies stay 4:3.")))
        {
            g_srWidescreen.store(v.widescreen);
            g_settingsDirty = true;
        }

        const int now = v.internalScale ? v.internalScale : fittingScale();
        char size[64];
        std::snprintf(size, sizeof(size), "%dx (%d x %d)", now, 640 * now, 448 * now);
        if (const int d = choice(T("Resolução interna", "Internal resolution"), v.internalScale ? std::string(size) : std::string(T("Automática: ", "Automatic: ")) + size,
                                 T("Nitidez da imagem. Automática acompanha o monitor. Se o jogo ficar lento, diminua.",
                                   "Sharpness of the picture. Automatic follows the monitor. If the game runs slowly, lower it."),
                                 v.gpu))
        {
            v.internalScale = (v.internalScale + d + 5) % 5;
            applyRenderer();
            g_settingsDirty = true;
        }
        if (flag(T("Usar a placa de vídeo", "Use the graphics card"), v.gpu,
                 T("Desligado: o processador desenha, na resolução original. Só para placas com problema.", "Off: the processor draws, at the original resolution. Only for cards with problems.")))
        {
            applyRenderer();
            g_settingsDirty = true;
        }
        window = flag(T("Sincronização vertical", "Vertical sync"), v.vsync, T("Evita que a imagem apareça cortada.", "Avoids a torn picture.")) || window;
        if (action(T("Restaurar o vídeo padrão", "Reset video"), T("Volta todas as opções desta página ao padrão.", "Puts everything on this page back to its default.")))
        {
            g_ctx.settings->resetVideo();
            g_srWidescreen.store(v.widescreen);
            applyRenderer();
            window = true;
        }
        if (window) g_windowDirty = g_settingsDirty = true;
        heading(T("Tudo aqui vale na hora; a imagem do jogo se atualiza quando você continuar.", "Everything here applies at once; the game's picture updates when you continue."));
    }

    // ---- controls ----------------------------------------------------------------------------------------------

    template <class F>
    void editProfile(F change)
    {
        InputConfig cfg = glue::system()->config();
        change(editableProfile(cfg, g_player), cfg);
        glue::system()->setConfig(cfg);
        g_inputDirty = true;
    }

    std::string targetName(int target)
    {
        static constexpr const char *kPt[kTargetCount] = {"Select", "L3", "R3", "Start", "Direcional cima", "Direcional direita", "Direcional baixo", "Direcional esquerda", "L2", "R2", "L1", "R1",
                                                          "Triângulo", "Círculo", "Cruz (X)", "Quadrado", "Analógico esq. cima", "Analógico esq. baixo", "Analógico esq. esquerda", "Analógico esq. direita",
                                                          "Analógico dir. cima", "Analógico dir. baixo", "Analógico dir. esquerda", "Analógico dir. direita"};
        static constexpr const char *kEn[kTargetCount] = {"Select", "L3", "R3", "Start", "D-pad up", "D-pad right", "D-pad down", "D-pad left", "L2", "R2", "L1", "R1", "Triangle", "Circle", "Cross (X)", "Square",
                                                          "Left stick up", "Left stick down", "Left stick left", "Left stick right", "Right stick up", "Right stick down", "Right stick left", "Right stick right"};
        return (g_portuguese ? kPt : kEn)[target];
    }

    std::string sourceName(const InputSource &s, GlyphStyle style)
    {
        const bool ps = style == GlyphStyle::PlayStation || style == GlyphStyle::PS2Classic, nintendo = style == GlyphStyle::Nintendo;
        if (s.kind == InputSource::Kind::Key)
        {
            std::string n = sr::input::toString(static_cast<Key>(s.code));
            static constexpr const char *kNames[][3] = {{"up", "Seta cima", "Up arrow"}, {"down", "Seta baixo", "Down arrow"}, {"left", "Seta esquerda", "Left arrow"}, {"right", "Seta direita", "Right arrow"},
                                                        {"space", "Espaço", "Space"}, {"return", "Enter", "Enter"}, {"lshift", "Shift esq.", "Left Shift"}, {"rshift", "Shift dir.", "Right Shift"},
                                                        {"lctrl", "Ctrl esq.", "Left Ctrl"}, {"rctrl", "Ctrl dir.", "Right Ctrl"}, {"lalt", "Alt esq.", "Left Alt"}, {"ralt", "Alt dir.", "Right Alt"}};
            for (const auto &k : kNames)
                if (n == k[0]) return T(k[1], k[2]);
            for (char &c : n) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return n;
        }
        if (s.kind == InputSource::Kind::Button)
            switch (static_cast<PadButton>(s.code))
            {
            case PadButton::South: return ps ? T("Cruz", "Cross") : nintendo ? "B" : "A";
            case PadButton::East: return ps ? T("Círculo", "Circle") : nintendo ? "A" : "B";
            case PadButton::West: return ps ? T("Quadrado", "Square") : nintendo ? "Y" : "X";
            case PadButton::North: return ps ? T("Triângulo", "Triangle") : nintendo ? "X" : "Y";
            case PadButton::Back: return ps ? "Select" : nintendo ? "-" : "Back";
            case PadButton::Start: return ps ? "Start" : nintendo ? "+" : "Start";
            case PadButton::LeftStick: return ps ? "L3" : T("Apertar analóg. esq.", "Left stick press");
            case PadButton::RightStick: return ps ? "R3" : T("Apertar analóg. dir.", "Right stick press");
            case PadButton::LeftShoulder: return ps ? "L1" : nintendo ? "L" : "LB";
            case PadButton::RightShoulder: return ps ? "R1" : nintendo ? "R" : "RB";
            case PadButton::DpadUp: return T("Direcional cima", "D-pad up");
            case PadButton::DpadDown: return T("Direcional baixo", "D-pad down");
            case PadButton::DpadLeft: return T("Direcional esq.", "D-pad left");
            case PadButton::DpadRight: return T("Direcional dir.", "D-pad right");
            default: return sr::input::toString(static_cast<PadButton>(s.code));
            }
        const bool plus = s.kind == InputSource::Kind::AxisPositive;
        switch (static_cast<PadAxis>(s.code))
        {
        case PadAxis::LeftTrigger: return ps ? "L2" : nintendo ? "ZL" : "LT";
        case PadAxis::RightTrigger: return ps ? "R2" : nintendo ? "ZR" : "RT";
        case PadAxis::LeftX: return plus ? T("Analóg. esq. direita", "Left stick right") : T("Analóg. esq. esquerda", "Left stick left");
        case PadAxis::LeftY: return plus ? T("Analóg. esq. baixo", "Left stick down") : T("Analóg. esq. cima", "Left stick up");
        case PadAxis::RightX: return plus ? T("Analóg. dir. direita", "Right stick right") : T("Analóg. dir. esquerda", "Right stick left");
        case PadAxis::RightY: return plus ? T("Analóg. dir. baixo", "Right stick down") : T("Analóg. dir. cima", "Right stick up");
        default: return "?";
        }
    }

    std::string bindingText(const Profile &p, int target, BindingKind kind, GlyphStyle style)
    {
        std::string s;
        if (kind == BindingKind::Gamepad && target >= kPs2ButtonCount) // the stick itself, unless a direction was given something else
        {
            const auto physical = (target < kPs2ButtonCount + 4 ? p.leftStick : p.rightStick).physical;
            if (physical != StickBinding::Physical::None) s = physical == StickBinding::Physical::Left ? T("Analógico esq.", "Left stick") : T("Analógico dir.", "Right stick");
        }
        for (const InputSource &b : targetBindings(p, target))
            if (isKind(b, kind)) s += (s.empty() ? "" : ", ") + sourceName(b, style);
        return s.empty() ? "-" : s;
    }

    void playerLine()
    {
        if (choice(T("Jogador", "Player"), std::to_string(g_player + 1), T("De quem são os controles desta página.", "Whose controls this page shows."))) g_player ^= 1;
    }

    void controlsPage()
    {
        InputSystem &in = *glue::system();
        playerLine();
        const auto devices = in.devices();
        const auto slot = in.slotInfo(g_player);
        const std::string device = slot.connected ? (slot.device == kKeyboardDevice ? T("Teclado", "Keyboard") : slot.name)
                                   : slot.reserved ? T("Desconectado", "Not connected") : T("Nenhum (aperte um botão)", "None (press a button)");
        if (const int d = choice(T("Dispositivo", "Device"), device,
                                 T("Se o aparelho já é do outro jogador, os dois trocam. Sem dispositivo, o primeiro a apertar um botão no jogo ocupa a vaga.",
                                   "If the other player has the device, they swap. With none, the first to press a button in the game takes the place.")))
        {
            const int n = static_cast<int>(devices.size()) + 1; // the last: none
            int at = n - 1;
            for (int i = 0; i + 1 < n; ++i)
                if (devices[static_cast<size_t>(i)].info.id == slot.device) at = i;
            at = (at + d + n) % n;
            at == n - 1 ? in.release(g_player) : void(in.assign(g_player, devices[static_cast<size_t>(at)].info.id));
            g_inputDirty = true;
        }

        const InputConfig cfg = in.config();
        const Profile &profile = cfg.profileForSlot(g_player);
        GlyphStyle style = slot.glyph;
        bool gamepad = std::getenv("SR_PINE") != nullptr; // the test tools' pad
        for (const auto &d : devices)
            if (d.info.id != kKeyboardDevice)
            {
                gamepad = true;
                if (slot.device == kKeyboardDevice || !slot.connected) style = glyphStyleFor(d.type);
            }

        const float full = ImGui::GetContentRegionAvail().x, gap = unit() * 0.3f, name = full * 0.36f, cell = (full - name) * 0.5f - gap;
        const float x = ImGui::GetCursorPosX();
        ImGui::Dummy(ImVec2(0.0f, unit() * 0.1f));
        const ImVec2 h = ImGui::GetCursorScreenPos();
        text(ImVec2(h.x + name + gap, h.y), kDim, T("No controle", "On the gamepad"));
        text(ImVec2(h.x + name + cell + gap * 2, h.y), kDim, T("No teclado", "On the keyboard"));
        ImGui::Dummy(ImVec2(full, unit()));
        for (int t = 0; t < kTargetCount; ++t)
        {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            text(ImVec2(at.x + unit() * 0.7f, at.y + unit() * 0.375f), kText, targetName(t));
            for (const BindingKind kind : {BindingKind::Gamepad, BindingKind::Keyboard})
            {
                const bool pad = kind == BindingKind::Gamepad;
                ImGui::SetCursorPosX(x + name + gap + (pad ? 0.0f : cell + gap));
                const std::string id = (pad ? "pad" : "key") + std::to_string(t);
                const Line l = line(id, cell, !pad || gamepad, T("Espaço ou botão de baixo: trocar. Delete ou botão da esquerda: deixar sem nada.", "Space or the bottom button: change. Delete or the left button: clear."));
                const std::string s = fitted(bindingText(profile, t, kind, style), cell - unit());
                text(ImVec2((l.min.x + l.max.x - ImGui::CalcTextSize(s.c_str()).x) * 0.5f, textY(l)), l.focused ? kAccent : pad && !gamepad ? kDim : kText, s);
                if (l.pressed)
                {
                    g_target = t;
                    g_capture.start(kind);
                    g_captureEnds = GetTime() + 8.0;
                    g_notice.clear();
                    show(Dialog::Capture);
                }
                else if (l.focused && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
                    editProfile([&](Profile &p, InputConfig &) { unbind(p, t, kind); });
                if (pad) ImGui::SameLine(0.0f, 0.0f);
            }
        }
        if (action(T("Restaurar os controles padrão", "Reset controls"), T("Volta os botões e os ajustes deste jogador ao padrão.", "Puts this player's buttons and adjustments back to their defaults."))) ask(Ask::ResetControls);
    }

    void tuningPage()
    {
        InputSystem &in = *glue::system();
        InputConfig cfg = in.config();
        Profile profile = cfg.profileForSlot(g_player);
        bool changed = false;
        playerLine();
        if (choice(T("Analógico", "Stick"), g_stick ? T("Direito", "Right") : T("Esquerdo", "Left"), T("Qual analógico ajustar.", "Which stick to adjust."))) g_stick ^= 1;
        StickBinding &stick = g_stick ? profile.rightStick : profile.leftStick;
        StickCalibration &cal = stick.calibration;

        // The stick now: grey as it comes, blue as the game gets it.
        const float r = unit() * 2.6f;
        const ImVec2 at = ImGui::GetCursorScreenPos(), c(at.x + r + unit() * 0.7f, at.y + r + unit() * 0.2f);
        const bool right = stick.physical == StickBinding::Physical::Right;
        const RawGamepadState raw = glue::menuPad(g_player);
        const Vec2 in2{raw.axis(right ? PadAxis::RightX : PadAxis::LeftX), raw.axis(right ? PadAxis::RightY : PadAxis::LeftY)}, out = applyStick(cal, in2.x, in2.y);
        ImDrawList *d = ImGui::GetWindowDrawList();
        d->AddCircleFilled(c, r, kLine, 48);
        d->AddCircle(c, r, kDim, 48);
        d->AddCircle(c, r * cal.outerDeadzone, IM_COL32(255, 255, 255, 60), 48);
        d->AddCircleFilled(c, r * cal.innerDeadzone, IM_COL32(255, 255, 255, 40), 32);
        d->AddCircleFilled(ImVec2(c.x + in2.x * r, c.y + in2.y * r), unit() * 0.22f, kDim);
        d->AddCircleFilled(ImVec2(c.x + out.x * r, c.y + out.y * r), unit() * 0.22f, kAccent);
        text(ImVec2(c.x + r + unit(), c.y - unit() * 1.3f), kDim, T("Cinza: posição real", "Grey: real position"));
        text(ImVec2(c.x + r + unit(), c.y + unit() * 0.1f), kAccent, T("Azul: o que o jogo recebe", "Blue: what the game gets"));
        ImGui::Dummy(ImVec2(0.0f, r * 2.0f + unit() * 0.5f));

        if (action(T("Medir este analógico", "Measure this stick"), T("Acha sozinho a zona morta e o limite, em poucos segundos.", "Finds the deadzone and the limit by itself, in a few seconds.")))
        {
            g_measure.start();
            show(Dialog::Measure);
        }
        changed |= percent(T("Zona morta", "Deadzone"), cal.innerDeadzone, 0.0f, 0.5f, T("Quanto o analógico anda antes de o jogo perceber. Aumente se o personagem vira sozinho.", "How far the stick moves before the game notices. Raise it if the character turns by itself."));
        changed |= percent(T("Limite", "Limit"), cal.outerDeadzone, 0.6f, 1.0f, T("Onde o movimento já conta como máximo. Diminua se não chega ao fim.", "Where movement already counts as full. Lower it if it never gets there."));
        if (choice(T("Resposta", "Response"), cal.curve == ResponseCurve::Linear ? T("Direta", "Linear") : T("Suave no centro", "Gentle near the centre"), T("Suave: movimentos pequenos ficam mais precisos.", "Gentle: small movements become more precise.")))
        {
            cal.curve = cal.curve == ResponseCurve::Linear ? ResponseCurve::Exponent : ResponseCurve::Linear;
            changed = true;
        }
        changed |= flag(T("Inverter esquerda e direita", "Invert left and right"), cal.invertX, nullptr);
        changed |= flag(T("Inverter cima e baixo", "Invert up and down"), cal.invertY, nullptr);
        if (percent(T("Ponto de acionamento dos gatilhos", "Trigger point"), profile.leftTrigger.digitalThreshold, 0.05f, 0.95f, T("Quanto apertar o gatilho para contar como L2 ou R2.", "How far to press a trigger for L2 or R2.")))
        {
            profile.rightTrigger.digitalThreshold = profile.leftTrigger.digitalThreshold;
            changed = true;
        }
        if (changed) editProfile([&](Profile &p, InputConfig &) { const std::string name = p.name; p = profile; p.name = name; });

        RumbleSettings rumble = cfg.rumble;
        bool shake = flag(T("Vibração", "Rumble"), rumble.enabled, T("Vale para todos os jogadores.", "For all players."));
        shake |= percent(T("Força da vibração", "Rumble strength"), rumble.intensity, 0.0f, 1.0f, T("Vale para todos os jogadores.", "For all players."), rumble.enabled);
        if (shake) editProfile([&](Profile &, InputConfig &e) { e.rumble = rumble; });
        if (action(T("Testar a vibração", "Test rumble"), T("O controle deste jogador deve vibrar por um instante.", "This player's gamepad should shake for a moment."), rumble.enabled)) in.testRumble(g_player);
        if (in.lastRumbleResult(g_player) == RumbleResult::Unsupported) heading(T("O dispositivo deste jogador não vibra.", "This player's device has no rumble."));
    }

    // ---- saves -------------------------------------------------------------------------------------------------

    // Rings and playing time, from the game's own file (frames at 1772, rings at 1776).
    std::string saveSummary(const std::filesystem::path &folder, const std::string &name)
    {
        uint32_t value[2] = {};
        std::FILE *f = sr::save::open(folder / name, "rb");
        const bool ok = f && std::fseek(f, 1772, SEEK_SET) == 0 && std::fread(value, sizeof(value), 1, f) == 1;
        if (f) std::fclose(f);
        if (!ok || value[1] > 10000000u) return T("não reconhecido", "not recognised");
        const uint32_t minutes = value[0] / 3600u;
        char s[96];
        std::snprintf(s, sizeof(s), T("%u anéis, %u h %02u min", "%u rings, %u h %02u min"), value[1], minutes / 60u, minutes % 60u);
        return s;
    }

    std::string saveName(const std::string &folder)
    {
        const size_t n = folder.size() > 2 ? folder.size() - 2 : 0; // BASLUS-21331GAME01
        return std::string("Game Data ") + (folder.find("GAME") != std::string::npos && folder[n] == '0' ? folder.substr(n + 1) : folder.substr(n));
    }

    void readSaves()
    {
        g_backups = sr::save::backups(g_ctx.card);
        g_backupText.clear();
        for (const auto &b : g_backups)
        {
            const std::string &s = b.stamp;
            const std::string day = g_portuguese ? s.substr(6, 2) + "/" + s.substr(4, 2) + "/" + s.substr(0, 4) : s.substr(0, 4) + "-" + s.substr(4, 2) + "-" + s.substr(6, 2);
            g_backupText.push_back(day + "  " + s.substr(9, 2) + ":" + s.substr(11, 2) + "    " + saveName(b.folder) + ": " + saveSummary(b.path, b.folder));
        }
        g_currentSave.clear();
        std::error_code ec;
        for (const auto &e : std::filesystem::directory_iterator(g_ctx.card, ec))
            if (const std::string n = sr::save::cardName(e.path()); !n.empty())
                g_currentSave += (g_currentSave.empty() ? "" : "\n") + saveName(n) + ": " + saveSummary(e.path(), n);
    }

    void savesPage()
    {
        heading(T("Em uso agora", "In use now"));
        ImGui::TextUnformatted(g_currentSave.empty() ? T("Nenhum save ainda.", "No save yet.") : g_currentSave.c_str());
        heading(T("Cópias de segurança (feitas antes de cada mudança; ficam as 20 mais novas)", "Backups (made before every change; the newest 20 are kept)"));
        if (g_backups.empty()) ImGui::TextUnformatted(T("Nenhuma cópia ainda.", "No backups yet."));
        for (size_t i = 0; i < g_backups.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            if (action(g_backupText[i], T("Volta para esta cópia. O save atual também vira uma cópia, então dá para desfazer.", "Goes back to this copy. The current save becomes a copy too, so it can be undone.")))
            {
                g_chosenBackup = i;
                ask(Ask::Restore);
            }
            ImGui::PopID();
        }
        if (action(T("Abrir a pasta dos saves", "Open the saves folder"), T("Mostra os arquivos no Windows.", "Shows the files in Windows."))) sr::ui::openFolder(g_ctx.saves);
    }

    // ---- game --------------------------------------------------------------------------------------------------

    void close(PS2Runtime &rt);
    void gamePage(PS2Runtime &rt)
    {
        if (action(T("Continuar", "Continue"), T("Fecha o menu e o jogo segue de onde parou.", "Closes the menu; the game goes on from where it was."))) close(rt);
        static constexpr const char *kLanguages[] = {"auto", "pt", "en"};
        std::string &language = g_ctx.settings->ui.language;
        const int at = language == "pt" ? 1 : language == "en" ? 2 : 0;
        const char *const names[] = {T("Do Windows", "From Windows"), "Português", "English"};
        if (const int d = choice(T("Idioma do menu", "Menu language"), names[at], T("O jogo em si continua em inglês.", "The game itself stays in English.")))
        {
            language = kLanguages[(at + d + 3) % 3];
            chooseLanguage();
            g_nextFocus = T("Idioma do menu", "Menu language");
            g_settingsDirty = true;
        }
        g_settingsDirty |= flag(T("Pular os vídeos de abertura", "Skip the opening movies"), g_ctx.settings->boot.skipFmv, T("Vale a partir da próxima vez que o jogo abrir.", "From the next time the game starts."));
        if (action(T("Reiniciar o jogo", "Restart the game"), T("Volta à tela de título.", "Goes back to the title screen."))) ask(Ask::Restart);
        if (action(T("Sair para o Windows", "Quit to Windows"), nullptr)) ask(Ask::Quit);
    }

    // ---- dialogs -----------------------------------------------------------------------------------------------

    void captureDialog()
    {
        const bool pad = g_capture.kind() == BindingKind::Gamepad;
        ImGui::Dummy(ImVec2(0.0f, unit()));
        ImGui::TextWrapped(pad ? T("Aperte no controle o que vai ser: %s", "Press on the gamepad what is to be: %s") : T("Aperte a tecla que vai ser: %s", "Press the key that is to be: %s"), targetName(g_target).c_str());
        const double left = g_captureEnds - GetTime();
        heading(T("Esc cancela.", "Esc cancels."));
        ImGui::TextDisabled("%d", static_cast<int>(std::ceil(std::max(left, 0.0))));

        const auto result = g_capture.feed(glue::menuPad(-1), glue::system()->rawKeyboard());
        if (result == BindingCapture::Result::Waiting && left > 0.0 && !IsKeyPressed(KEY_ESCAPE)) return;
        if (result == BindingCapture::Result::Done)
        {
            int from = -1;
            editProfile([&](Profile &p, InputConfig &) { from = bind(p, g_target, g_capture.source()); });
            if (from >= 0) g_notice = targetName(from) + T(" ficou sem esse botão.", " no longer has that button.");
        }
        g_padMuted = true;
        show(Dialog::None);
    }

    void measureDialog()
    {
        const Profile profile = glue::system()->config().profileForSlot(g_player);
        const bool right = (g_stick ? profile.rightStick : profile.leftStick).physical == StickBinding::Physical::Right;
        const RawGamepadState raw = glue::menuPad(g_player);
        const auto step = g_measure.feed(raw.axis(right ? PadAxis::RightX : PadAxis::LeftX), raw.axis(right ? PadAxis::RightY : PadAxis::LeftY), std::min(GetFrameTime(), 0.1f));
        ImGui::Dummy(ImVec2(0.0f, unit()));
        ImGui::TextWrapped("%s", step == StickMeasure::Step::Rest ? T("Solte o analógico e não encoste nele.", "Let go of the stick and leave it alone.") : T("Agora gire o analógico até o limite, dando duas voltas.", "Now turn the stick all the way round, twice."));
        ImGui::Dummy(ImVec2(0.0f, unit() * 0.5f));
        ImGui::ProgressBar(g_measure.progress(), ImVec2(-1.0f, unit() * 0.6f), "");
        if (step == StickMeasure::Step::Rest || step == StickMeasure::Step::Turn) return;
        if (step == StickMeasure::Step::Done)
        {
            editProfile([&](Profile &p, InputConfig &) { g_measure.apply((g_stick ? p.rightStick : p.leftStick).calibration); });
            g_notice = T("Analógico medido.", "Stick measured.");
        }
        else
            g_notice = T("Não deu para medir: o analógico precisa ficar solto e depois dar a volta inteira. Nada mudou.", "Could not measure: the stick must be let go and then turned all round. Nothing changed.");
        g_padMuted = true;
        show(Dialog::None);
    }

    void confirmDialog(PS2Runtime &rt)
    {
        const char *question = "", *yes = "";
        switch (g_ask)
        {
        case Ask::Quit: question = T("Sair do jogo? O que não foi salvo se perde.", "Quit the game? Anything not saved is lost."), yes = T("Sair", "Quit"); break;
        case Ask::Restart: question = T("Reiniciar o jogo? O que não foi salvo se perde.", "Restart the game? Anything not saved is lost."), yes = T("Reiniciar", "Restart"); break;
        case Ask::Restore: question = T("Voltar para esta cópia? O jogo reinicia, e o save atual fica guardado entre as cópias.", "Go back to this copy? The game restarts, and the current save is kept among the backups."), yes = T("Restaurar e reiniciar", "Restore and restart"); break;
        case Ask::ResetControls: question = T("Voltar os controles deste jogador ao padrão?", "Put this player's controls back to their defaults?"), yes = T("Restaurar", "Reset"); break;
        }
        ImGui::Dummy(ImVec2(0.0f, unit() * 0.5f));
        ImGui::TextWrapped("%s", question);
        if (g_ask == Ask::Restore && g_chosenBackup < g_backups.size())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
            ImGui::TextWrapped("%s", g_backupText[g_chosenBackup].c_str());
            ImGui::PopStyleColor();
        }
        ImGui::Dummy(ImVec2(0.0f, unit() * 0.5f));
        const std::string back = g_focused;
        const bool no = action(T("Cancelar", "Cancel"), nullptr), go = action(yes, nullptr);
        g_focused = back; // the line to come back to
        if (!no && !go) return;
        show(Dialog::None);
        if (!go) return;
        if (g_ask == Ask::ResetControls)
        {
            editProfile([](Profile &p, InputConfig &) { const std::string name = p.name; p = defaultProfile(); p.name = name; });
            return;
        }
        g_leaving.restart = g_ask != Ask::Quit;
        if (g_ask == Ask::Restore && g_chosenBackup < g_backups.size()) g_leaving.restore = g_backups[g_chosenBackup];
        rt.requestStop();
    }

    // ---- frame -------------------------------------------------------------------------------------------------

    void writeChanges()
    {
        if (ImGui::IsAnyItemActive()) return;
        std::string error;
        if (std::exchange(g_settingsDirty, false) && !g_ctx.settings->save(g_ctx.settingsFile, &error)) sr::log::warn("[menu] settings not saved: " + error);
        if (std::exchange(g_inputDirty, false) && !saveConfig(glue::system()->config(), defaultConfigPath(), &error)) sr::log::warn("[menu] controls not saved: " + error);
    }

    void turnTo(Page p)
    {
        g_page = p;
        g_focused.clear();
        g_nextFocus = kFirst;
        g_notice.clear();
        if (p == Page::Saves) readSaves();
    }

    void open()
    {
        g_open = true;
        g_srPaused.store(true);
        glue::setMenuOpen(true);
        ImGui::GetIO().ClearInputKeys();
        g_padMuted = true;
        g_dialog = Dialog::None;
        turnTo(g_page);
        if (std::exchange(g_ctx.settings->ui.menuHint, false)) g_settingsDirty = true;
        sr::log::info("[menu] open");
    }

    void close(PS2Runtime &)
    {
        g_open = false;
        glue::setMenuOpen(false);
        g_srPaused.store(false);
        sr::log::info("[menu] closed");
    }

    // The gamepad as keys. Returns what was just pressed.
    unsigned feedPad(const RawGamepadState &pad)
    {
        const bool sticks = g_page != Page::Tuning && g_dialog != Dialog::Measure; // there the stick is being tried out
        const auto held = [&](const RawGamepadState &s, PadButton b, PadAxis a, float sign) { return s.down(b) || (sticks && s.axis(a) * sign > 0.6f); };
        const unsigned now = pad.buttons;
        const bool idle = now == 0 && std::abs(pad.axis(PadAxis::LeftX)) < 0.5f && std::abs(pad.axis(PadAxis::LeftY)) < 0.5f;
        if (g_padMuted && idle) g_padMuted = false;
        const bool active = !g_padMuted && g_dialog != Dialog::Capture && g_dialog != Dialog::Measure;
        static bool sent[6] = {};
        const std::pair<ImGuiKey, bool> keys[] = {
            {ImGuiKey_UpArrow, held(pad, PadButton::DpadUp, PadAxis::LeftY, -1.0f)}, {ImGuiKey_DownArrow, held(pad, PadButton::DpadDown, PadAxis::LeftY, 1.0f)},
            {ImGuiKey_LeftArrow, held(pad, PadButton::DpadLeft, PadAxis::LeftX, -1.0f)}, {ImGuiKey_RightArrow, held(pad, PadButton::DpadRight, PadAxis::LeftX, 1.0f)},
            {ImGuiKey_Space, pad.down(PadButton::South)}, {ImGuiKey_Delete, pad.down(PadButton::West)}};
        for (size_t i = 0; i < std::size(keys); ++i)
            if (const bool down = active && keys[i].second; down != sent[i])
            {
                ImGui::GetIO().AddKeyEvent(keys[i].first, down);
                sent[i] = down;
            }
        return active ? now & ~g_before.buttons : 0u;
    }

    void hint()
    {
        const ImGuiIO &io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - unit(), unit()), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
        ImGui::Begin("##hint", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::TextUnformatted(T("Esc ou L3 + R3: opções", "Esc or L3 + R3: options"));
        ImGui::End();
    }

    void body(PS2Runtime &rt)
    {
        const ImGuiIO &io = ImGui::GetIO();
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(4, 10, 20, 150));
        const float width = std::min(io.DisplaySize.x * 0.94f, unit() * 40.0f), height = std::min(io.DisplaySize.y * 0.94f, unit() * 29.0f);
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(width, height));
        ImGui::Begin("##menu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse);

        const char *const names[] = {T("Jogo", "Game"), T("Vídeo", "Video"), T("Controles", "Controls"), T("Ajuste fino", "Fine tuning"), "Saves"};
        const float tab = ImGui::GetContentRegionAvail().x / static_cast<float>(Page::Count);
        const ImVec2 top = ImGui::GetCursorScreenPos();
        ImDrawList *d = ImGui::GetWindowDrawList();
        for (int i = 0; i < static_cast<int>(Page::Count); ++i)
        {
            const bool on = i == static_cast<int>(g_page);
            const ImVec2 a(top.x + tab * static_cast<float>(i), top.y), b(a.x + tab, a.y + unit() * 1.8f);
            ImGui::SetCursorScreenPos(a);
            if (ImGui::InvisibleButton(names[i], ImVec2(tab, unit() * 1.8f)) && g_dialog == Dialog::None) turnTo(static_cast<Page>(i));
            const float w = ImGui::CalcTextSize(names[i]).x;
            d->AddText(ImVec2((a.x + b.x - w) * 0.5f, a.y + unit() * 0.4f), on ? kAccent : ImGui::IsItemHovered() ? kText : kDim, names[i]);
            d->AddRectFilled(ImVec2(a.x, b.y - unit() * (on ? 0.14f : 0.05f)), b, on ? kAccent : kDim);
        }

        g_help.clear();
        g_wantFocus = std::exchange(g_nextFocus, {});
        const float foot = unit() * 4.4f;
        ImGui::BeginChild("##body", ImVec2(0.0f, ImGui::GetContentRegionAvail().y - foot));
        ImGui::Dummy(ImVec2(0.0f, unit() * 0.1f));
        switch (g_dialog)
        {
        case Dialog::Capture: captureDialog(); break;
        case Dialog::Measure: measureDialog(); break;
        case Dialog::Confirm: confirmDialog(rt); break;
        case Dialog::None:
            switch (g_page)
            {
            case Page::Game: gamePage(rt); break;
            case Page::Video: videoPage(); break;
            case Page::Controls: controlsPage(); break;
            case Page::Tuning: tuningPage(); break;
            default: savesPage(); break;
            }
        }
        ImGui::EndChild();

        ImGui::PushStyleColor(ImGuiCol_Text, g_notice.empty() ? kText : kWarn);
        ImGui::TextWrapped("%s", g_notice.empty() ? g_help.c_str() : g_notice.c_str());
        ImGui::PopStyleColor();
        const char *const keys = T("Setas: mover e mudar    Espaço / A: escolher    Q, E / LB, RB: página    Esc / B: voltar", "Arrows: move and change    Space / A: choose    Q, E / LB, RB: page    Esc / B: back");
        const ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
        d->AddText(ImVec2(p.x + (s.x - ImGui::CalcTextSize(keys).x * 0.85f) * 0.5f, p.y + s.y - unit() * 1.35f), kDim, "");
        d->AddText(g_font, unit() * 0.85f, ImVec2(p.x + (s.x - ImGui::CalcTextSize(keys).x * 0.85f) * 0.5f, p.y + s.y - unit() * 1.35f), kDim, keys);
        ImGui::End();
    }

    void draw(PS2Runtime &rt, void *)
    {
        if (!glue::system() || rt.isStopRequested()) return;
        const RawGamepadState pad = glue::menuPad(-1);
        const auto both = [](const RawGamepadState &s) { return s.down(PadButton::LeftStick) && s.down(PadButton::RightStick); };
        const bool toggle = IsKeyPressed(KEY_F1) || (both(pad) && !both(g_before)), escape = IsKeyPressed(KEY_ESCAPE);
        const bool hinting = !g_open && g_ctx.settings->ui.menuHint && GetTime() - g_started < 12.0;

        if (g_open || hinting || toggle || escape)
        {
            const bool wasOpen = g_open;
            if (!g_open && (toggle || escape)) open();
            const unsigned pressed = g_open ? feedPad(pad) : 0u;
            const auto hit = [&](PadButton b) { return (pressed >> static_cast<unsigned>(b) & 1u) != 0u; };

            rlImGuiBegin();
            const float size = std::clamp(std::min(static_cast<float>(GetScreenHeight()) / 32.0f, static_cast<float>(GetScreenWidth()) / 42.0f), 13.0f, 54.0f);
            ImGui::PushFont(g_font, size);
            ImGuiStyle &style = ImGui::GetStyle();
            style.WindowPadding = ImVec2(size, size * 0.7f);
            style.ItemSpacing = ImVec2(size * 0.4f, size * 0.25f);
            style.ScrollbarSize = size * 0.6f;
            style.WindowRounding = size * 0.5f;
            if (!g_open)
                hint();
            else
            {
                if (wasOpen && g_dialog == Dialog::None)
                {
                    const int turn = (hit(PadButton::RightShoulder) || IsKeyPressed(KEY_E) || IsKeyPressed(KEY_PAGE_DOWN) ? 1 : 0) - (hit(PadButton::LeftShoulder) || IsKeyPressed(KEY_Q) || IsKeyPressed(KEY_PAGE_UP) ? 1 : 0);
                    constexpr int n = static_cast<int>(Page::Count);
                    if (turn) turnTo(static_cast<Page>((static_cast<int>(g_page) + turn + n) % n));
                }
                body(rt);
                const bool back = escape || hit(PadButton::East);
                if (wasOpen && g_open)
                {
                    if (g_dialog == Dialog::Confirm || g_dialog == Dialog::Measure)
                    {
                        if (back) show(Dialog::None);
                    }
                    else if (g_dialog == Dialog::None && (back || toggle || hit(PadButton::Start)) && !g_padMuted)
                        close(rt);
                }
                writeChanges();
            }
            ImGui::PopFont();
            rlImGuiEnd();
            if (std::exchange(g_windowDirty, false)) applyWindow();
        }
        g_before = pad;
    }

    void init(PS2Runtime &, void *)
    {
        SetExitKey(KEY_NULL); // Esc opens the menu; quitting is in there
        rlImGuiBeginInitImGui();
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        const char *windows = std::getenv("WINDIR");
        const std::string file = std::string(windows ? windows : "C:\\Windows") + "\\Fonts\\segoeui.ttf"; // the system's: nothing to ship
        if (FileExists(file.c_str())) g_font = io.Fonts->AddFontFromFileTTF(file.c_str(), 20.0f);
        if (!g_font) g_font = io.Fonts->Fonts.front();
        rlImGuiEndInitImGui();
        ImGui::StyleColorsDark();
        ImGuiStyle &style = ImGui::GetStyle();
        style.Colors[ImGuiCol_WindowBg] = ImVec4(0.04f, 0.07f, 0.12f, 0.94f);
        style.Colors[ImGuiCol_Border] = ImVec4(0.22f, 0.78f, 0.93f, 0.35f);
        style.Colors[ImGuiCol_PlotHistogram] = ImVec4(0.22f, 0.78f, 0.93f, 1.0f);
        style.Colors[ImGuiCol_NavCursor] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f); // the lines draw their own
        g_started = GetTime();
        chooseLanguage();
    }

    void shutdown(PS2Runtime &, void *)
    {
        rlImGuiShutdown();
    }
}

namespace sr::ui
{
    void installMenu(PS2Runtime &rt, const MenuContext &context)
    {
        g_ctx = context;
        rt.setDebugUiCallbacks(&init, &draw, &shutdown, nullptr);
    }

    const Leaving &leaving() { return g_leaving; }
}
