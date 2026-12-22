// sr_input unit tests: no SDL, no hardware. The platform layer is replaced by fakes.
#include "input/bindings.h"
#include "input/calibration.h"
#include "input/config.h"
#include "input/device.h"
#include "input/edit.h"
#include "input/input_system.h"
#include "input/json.h"
#include "input/pad_state.h"
#include "input/rumble.h"
#include "input/slots.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

using namespace sr::input;

static int g_fail = 0;
static int g_checks = 0;
#define CHECK(cond)                                                                       \
    do                                                                                    \
    {                                                                                     \
        ++g_checks;                                                                       \
        if (!(cond))                                                                      \
        {                                                                                 \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);                   \
            ++g_fail;                                                                     \
        }                                                                                 \
    } while (0)

static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

// ---------------------------------------------------------------------------------------------
// Fakes
// ---------------------------------------------------------------------------------------------
struct FakeGamepads : IGamepadBackend
{
    struct Call
    {
        DeviceId id;
        uint16_t low, high;
        uint32_t ms;
    };
    std::vector<DeviceInfo> list;
    std::map<DeviceId, RawGamepadState> state;
    std::vector<Call> calls;
    std::atomic<int> updates{0};

    void update() override { ++updates; }
    const std::vector<DeviceInfo> &devices() const override { return list; }
    bool read(DeviceId id, RawGamepadState &out) override
    {
        auto it = state.find(id);
        if (it == state.end())
            return false;
        out = it->second;
        return true;
    }
    RumbleResult rumble(DeviceId id, uint16_t low, uint16_t high, uint32_t ms) override
    {
        for (const auto &d : list)
            if (d.id == id)
            {
                calls.push_back({id, low, high, ms});
                return d.hasRumble ? RumbleResult::Ok : RumbleResult::Unsupported;
            }
        return RumbleResult::Failed;
    }

    void plug(DeviceId id, const std::string &guid, ReportedType t = ReportedType::Xbox360, uint16_t vid = 0x045E,
              uint16_t pid = 0x028E, const std::string &name = "Pad", const std::string &serial = "", bool rumble = true)
    {
        DeviceInfo d;
        d.id = id;
        d.guid = guid;
        d.reported = t;
        d.vendor = vid;
        d.product = pid;
        d.name = name;
        d.serial = serial;
        d.hasRumble = rumble;
        list.push_back(d);
        state[id] = RawGamepadState{};
    }
    void unplug(DeviceId id)
    {
        std::erase_if(list, [id](const DeviceInfo &d) { return d.id == id; });
        state.erase(id);
    }
    void button(DeviceId id, GamepadButton b, bool down)
    {
        auto &s = state[id];
        if (down)
            s.buttons |= 1u << static_cast<unsigned>(b);
        else
            s.buttons &= ~(1u << static_cast<unsigned>(b));
    }
    void axis(DeviceId id, GamepadAxis a, float v) { state[id].axes[static_cast<size_t>(a)] = v; }
};

struct FakeKeyboard : IKeyboardSource
{
    KeyboardSnapshot snap;
    bool avail = true;
    void update() override {}
    bool available() const override { return avail; }
    const KeyboardSnapshot &snapshot() const override { return snap; }
};

// ---------------------------------------------------------------------------------------------
static void testCalibration()
{
    CHECK(axisToByte(-1.0f) == 0x00);
    CHECK(axisToByte(0.0f) == 0x80);
    CHECK(axisToByte(1.0f) == 0xFF);
    CHECK(axisToByte(0.5f) == 192);
    CHECK(axisToByte(-0.5f) == 64);
    CHECK(axisToByte(7.0f) == 0xFF && axisToByte(-7.0f) == 0x00);
    CHECK(axisToByte(NAN) == 0x80);

    CHECK(normalizeStickAxis(-32768) == -1.0f);
    CHECK(normalizeStickAxis(32767) == 1.0f);
    CHECK(normalizeStickAxis(0) == 0.0f);
    CHECK(normalizeTriggerAxis(32767) == 1.0f);
    CHECK(normalizeTriggerAxis(-5) == 0.0f);

    StickCalibration cal;
    cal.innerDeadzone = 0.2f;
    cal.outerDeadzone = 1.0f;
    // Inside the radial inner deadzone (also on the diagonal) -> centred.
    Vec2 v = applyStick(cal, 0.19f, 0.0f);
    CHECK(v.x == 0.0f && v.y == 0.0f);
    v = applyStick(cal, 0.13f, 0.13f); // |v| = 0.184
    CHECK(v.x == 0.0f && v.y == 0.0f);
    // Linear rescale: (0.6 - 0.2) / 0.8 = 0.5.
    v = applyStick(cal, 0.6f, 0.0f);
    CHECK(near(v.x, 0.5f) && near(v.y, 0.0f));
    // Direction preserved for a diagonal at full deflection.
    v = applyStick(cal, 0.6f, 0.8f);
    CHECK(near(v.x, 0.6f) && near(v.y, 0.8f));
    // Exponent curve: 0.5^2.
    cal.curve = ResponseCurve::Exponent;
    cal.exponent = 2.0f;
    v = applyStick(cal, 0.0f, -0.6f);
    CHECK(near(v.x, 0.0f) && near(v.y, -0.25f));
    // Outer deadzone saturates.
    StickCalibration outer;
    outer.innerDeadzone = 0.1f;
    outer.outerDeadzone = 0.9f;
    v = applyStick(outer, 0.95f, 0.0f);
    CHECK(near(v.x, 1.0f));
    v = applyStick(outer, 0.5f, 0.0f); // (0.5-0.1)/0.8
    CHECK(near(v.x, 0.5f));
    // Inversion.
    outer.invertX = true;
    outer.invertY = true;
    v = applyStick(outer, 0.95f, -0.95f); // radial: saturates along the diagonal
    CHECK(near(v.x, -0.70711f) && near(v.y, 0.70711f));

    // Sanitising nonsense.
    StickCalibration bad;
    bad.innerDeadzone = 0.99f;
    bad.outerDeadzone = 0.5f;
    bad.exponent = 100.0f;
    const StickCalibration s = sanitized(bad);
    CHECK(near(s.innerDeadzone, 0.9f) && near(s.outerDeadzone, 0.95f) && near(s.exponent, 8.0f));

    TriggerCalibration t;
    t.deadzone = 0.1f;
    CHECK(applyTrigger(t, 0.05f) == 0.0f);
    CHECK(near(applyTrigger(t, 0.55f), 0.5f));
    CHECK(applyTrigger(t, 1.0f) == 1.0f);
    CHECK(applyTrigger(t, 2.0f) == 1.0f);
}

static void testPacking()
{
    // ps2sdk libpad PAD_* constants / PS2Recomp Pad.cpp kPadBtn* values.
    CHECK(buttonBit(Ps2Button::Select) == 0x0001);
    CHECK(buttonBit(Ps2Button::L3) == 0x0002);
    CHECK(buttonBit(Ps2Button::R3) == 0x0004);
    CHECK(buttonBit(Ps2Button::Start) == 0x0008);
    CHECK(buttonBit(Ps2Button::Up) == 0x0010);
    CHECK(buttonBit(Ps2Button::Right) == 0x0020);
    CHECK(buttonBit(Ps2Button::Down) == 0x0040);
    CHECK(buttonBit(Ps2Button::Left) == 0x0080);
    CHECK(buttonBit(Ps2Button::L2) == 0x0100);
    CHECK(buttonBit(Ps2Button::R2) == 0x0200);
    CHECK(buttonBit(Ps2Button::L1) == 0x0400);
    CHECK(buttonBit(Ps2Button::R1) == 0x0800);
    CHECK(buttonBit(Ps2Button::Triangle) == 0x1000);
    CHECK(buttonBit(Ps2Button::Circle) == 0x2000);
    CHECK(buttonBit(Ps2Button::Cross) == 0x4000);
    CHECK(buttonBit(Ps2Button::Square) == 0x8000);

    CHECK(packButtons(0) == 0xFFFF); // active-low: nothing pressed = all ones
    CHECK(packButtons(buttonBit(Ps2Button::Cross)) == 0xBFFF);

    PadState s;
    s.buttons = packButtons(buttonBit(Ps2Button::Cross) | buttonBit(Ps2Button::Start));
    CHECK(s.buttons == 0xBFF7);
    CHECK(s.pressed(Ps2Button::Cross) && s.pressed(Ps2Button::Start) && !s.pressed(Ps2Button::Square));
    s.rx = 1;
    s.ry = 2;
    s.lx = 3;
    s.ly = 4;
    for (int i = 0; i < kPressureCount; ++i)
        s.pressure[static_cast<size_t>(i)] = static_cast<uint8_t>(0xA0 + i);

    uint8_t buf[32];
    CHECK(writePadmanStatus(s, PadMode::Analog, buf, 16) == 0); // too small
    CHECK(writePadmanStatus(s, PadMode::Analog, buf, sizeof(buf)) == 8);
    CHECK(buf[0] == 0x00 && buf[1] == 0x73);
    CHECK(buf[2] == 0xF7 && buf[3] == 0xBF); // low byte = Select..Left, high byte = L2..Square
    CHECK(buf[4] == 1 && buf[5] == 2 && buf[6] == 3 && buf[7] == 4); // RX RY LX LY
    CHECK(buf[8] == 0 && buf[19] == 0);

    CHECK(writePadmanStatus(s, PadMode::AnalogPressure, buf, sizeof(buf)) == 20);
    CHECK(buf[1] == 0x79);
    // Pressure byte order: Right Left Up Down Triangle Circle Cross Square L1 R1 L2 R2.
    CHECK(pressureIndexOf(Ps2Button::Right) == 0 && buf[8] == 0xA0);
    CHECK(pressureIndexOf(Ps2Button::Cross) == 6 && buf[14] == 0xA6);
    CHECK(pressureIndexOf(Ps2Button::L1) == 8 && buf[16] == 0xA8);
    CHECK(pressureIndexOf(Ps2Button::R1) == 9 && buf[17] == 0xA9);
    CHECK(pressureIndexOf(Ps2Button::L2) == 10 && buf[18] == 0xAA);
    CHECK(pressureIndexOf(Ps2Button::R2) == 11 && buf[19] == 0xAB);
    CHECK(pressureIndexOf(Ps2Button::Start) == -1 && pressureIndexOf(Ps2Button::L3) == -1);
    CHECK(buf[20] == 0 && buf[31] == 0);

    CHECK(writePadmanStatus(s, PadMode::Digital, buf, sizeof(buf)) == 4);
    CHECK(buf[1] == 0x41 && buf[2] == 0xF7 && buf[3] == 0xBF);
    CHECK(buf[4] == 0x80 && buf[7] == 0x80 && buf[8] == 0);

    // Sony SDK view (SCE_PAD*): byte-swapped + active-high.
    auto sce = [](Ps2Button b) { return toSceButtons(packButtons(buttonBit(b))); };
    CHECK(sce(Ps2Button::Up) == (1u << 12));    // SCE_PADLup
    CHECK(sce(Ps2Button::Right) == (1u << 13)); // SCE_PADLright
    CHECK(sce(Ps2Button::Down) == (1u << 14));  // SCE_PADLdown
    CHECK(sce(Ps2Button::Left) == (1u << 15));  // SCE_PADLleft
    CHECK(sce(Ps2Button::Triangle) == (1u << 4));
    CHECK(sce(Ps2Button::Circle) == (1u << 5));
    CHECK(sce(Ps2Button::Cross) == (1u << 6));
    CHECK(sce(Ps2Button::Square) == (1u << 7));
    CHECK(sce(Ps2Button::L2) == (1u << 0));
    CHECK(sce(Ps2Button::R2) == (1u << 1));
    CHECK(sce(Ps2Button::L1) == (1u << 2));
    CHECK(sce(Ps2Button::R1) == (1u << 3));
    CHECK(sce(Ps2Button::Select) == (1u << 8));
    CHECK(sce(Ps2Button::Start) == (1u << 11));
    CHECK(toSceButtons(0xFFFF) == 0);

    Ps2Button b;
    CHECK(parsePs2Button("triangle", b) && b == Ps2Button::Triangle);
    CHECK(!parsePs2Button("Triangle", b));
}

static void testSources()
{
    for (int i = 0; i < kGamepadButtonCount; ++i)
    {
        const InputSource s = InputSource::button(static_cast<GamepadButton>(i));
        const auto back = parseInputSource(toString(s));
        CHECK(back && *back == s);
    }
    for (int i = 0; i < kGamepadAxisCount; ++i)
    {
        const auto a = static_cast<GamepadAxis>(i);
        const auto back = parseInputSource(toString(InputSource::axisPos(a)));
        CHECK(back && *back == InputSource::axisPos(a));
        if (a != GamepadAxis::LeftTrigger && a != GamepadAxis::RightTrigger)
        {
            const auto neg = parseInputSource(toString(InputSource::axisNeg(a)));
            CHECK(neg && *neg == InputSource::axisNeg(a));
        }
    }
    for (Key k : allKeys())
    {
        const auto back = parseInputSource(toString(InputSource::key(k)));
        CHECK(back && *back == InputSource::key(k));
    }
    CHECK(allKeys().size() > 90);
    CHECK(toString(InputSource::axisPos(GamepadAxis::LeftTrigger)) == "pad:lefttrigger");
    CHECK(toString(InputSource::axisNeg(GamepadAxis::LeftY)) == "pad:lefty-");
    CHECK(toString(InputSource::key(Key::Space)) == "key:space");
    CHECK(!parseInputSource("pad:leftx"));
    CHECK(!parseInputSource("pad:lefttrigger-"));
    CHECK(!parseInputSource("key:nope"));
    CHECK(!parseInputSource("south"));
    CHECK(!parseInputSource(""));
}

static void testTranslate()
{
    const Profile p = defaultProfile();
    RawGamepadState pad;
    PadState s = translate(p, &pad, nullptr);
    CHECK(s.connected && s.buttons == 0xFFFF && s.lx == 0x80 && s.ly == 0x80 && s.rx == 0x80 && s.ry == 0x80);

    pad.buttons = 1u << static_cast<unsigned>(GamepadButton::South);
    s = translate(p, &pad, nullptr);
    CHECK(s.buttons == 0xBFFF && s.pressureOf(Ps2Button::Cross) == 0xFF && s.pressureOf(Ps2Button::Square) == 0);

    pad.buttons = 1u << static_cast<unsigned>(GamepadButton::DpadUp) | 1u << static_cast<unsigned>(GamepadButton::Back);
    s = translate(p, &pad, nullptr);
    CHECK(s.pressed(Ps2Button::Up) && s.pressed(Ps2Button::Select) && s.pressureOf(Ps2Button::Up) == 0xFF);

    // Triggers: deadzone 0.05, threshold 0.30 (default).
    pad = RawGamepadState{};
    pad.axes[static_cast<size_t>(GamepadAxis::RightTrigger)] = 0.2f; // (0.2-0.05)/0.95 = 0.158
    s = translate(p, &pad, nullptr);
    CHECK(!s.pressed(Ps2Button::R2) && s.pressureOf(Ps2Button::R2) == 0);
    pad.axes[static_cast<size_t>(GamepadAxis::RightTrigger)] = 0.5f; // 0.4737 -> 121
    s = translate(p, &pad, nullptr);
    CHECK(s.pressed(Ps2Button::R2) && s.pressureOf(Ps2Button::R2) == 121);
    pad.axes[static_cast<size_t>(GamepadAxis::RightTrigger)] = 1.0f;
    s = translate(p, &pad, nullptr);
    CHECK(s.pressureOf(Ps2Button::R2) == 255);

    // Sticks: drift inside deadzone centred, full deflection -> 0x00/0xFF; right stick -> rx/ry.
    pad = RawGamepadState{};
    pad.axes[static_cast<size_t>(GamepadAxis::LeftX)] = 0.1f;
    s = translate(p, &pad, nullptr);
    CHECK(s.lx == 0x80 && s.ly == 0x80);
    pad.axes[static_cast<size_t>(GamepadAxis::LeftX)] = 1.0f;
    pad.axes[static_cast<size_t>(GamepadAxis::RightY)] = -1.0f;
    s = translate(p, &pad, nullptr);
    CHECK(s.lx == 0xFF && s.ly == 0x80 && s.rx == 0x80 && s.ry == 0x00);

    // Keyboard defaults: Space -> Cross, W/D -> left stick up-right, I -> right stick up.
    KeyboardSnapshot kb;
    kb.set(Key::Space, true);
    kb.set(Key::W, true);
    kb.set(Key::D, true);
    kb.set(Key::I, true);
    s = translate(p, nullptr, &kb);
    CHECK(s.pressed(Ps2Button::Cross) && s.ly == 0x00 && s.lx == 0xFF && s.ry == 0x00 && s.rx == 0x80);
    kb = KeyboardSnapshot{};
    kb.set(Key::Num1, true);
    s = translate(p, nullptr, &kb);
    CHECK(s.pressed(Ps2Button::L2) && s.pressureOf(Ps2Button::L2) == 0xFF);
    // A gamepad-only evaluation ignores keys and vice versa.
    s = translate(p, &pad, nullptr);
    CHECK(!s.pressed(Ps2Button::L2));

    // Remap: Cross <- right trigger, Left <- left stick X negative, left stick <- d-pad override.
    Profile r = defaultProfile();
    r.bindings(Ps2Button::Cross) = {InputSource::axisPos(GamepadAxis::RightTrigger)};
    r.bindings(Ps2Button::Left) = {InputSource::axisNeg(GamepadAxis::LeftX)};
    r.leftStick.left = {InputSource::button(GamepadButton::DpadLeft)};
    pad = RawGamepadState{};
    pad.buttons = 1u << static_cast<unsigned>(GamepadButton::South); // no longer Cross
    pad.axes[static_cast<size_t>(GamepadAxis::RightTrigger)] = 1.0f;
    pad.axes[static_cast<size_t>(GamepadAxis::LeftX)] = -0.8f;
    s = translate(r, &pad, nullptr);
    CHECK(s.pressed(Ps2Button::Cross) && s.pressureOf(Ps2Button::Cross) == 255);
    CHECK(s.pressed(Ps2Button::Left) && s.pressureOf(Ps2Button::Left) == 204); // 0.8*255
    CHECK(s.lx < 0x80); // physical stick still drives the axis
    pad.buttons |= 1u << static_cast<unsigned>(GamepadButton::DpadLeft);
    pad.axes[static_cast<size_t>(GamepadAxis::LeftX)] = 0.0f;
    s = translate(r, &pad, nullptr);
    CHECK(s.lx == 0x00 && s.ly == 0x80); // d-pad override wins
    // Inverted Y on the physical stick.
    r.leftStick.calibration.invertY = true;
    pad = RawGamepadState{};
    pad.axes[static_cast<size_t>(GamepadAxis::LeftY)] = 1.0f;
    s = translate(r, &pad, nullptr);
    CHECK(s.ly == 0x00);

    // Activity detection: buttons and triggers, never stick drift.
    pad = RawGamepadState{};
    pad.axes[static_cast<size_t>(GamepadAxis::LeftX)] = 1.0f;
    CHECK(!gamepadActivity(p, pad));
    pad.axes[static_cast<size_t>(GamepadAxis::LeftTrigger)] = 0.9f;
    CHECK(gamepadActivity(p, pad));
    kb = KeyboardSnapshot{};
    kb.set(Key::F12, true); // unbound
    CHECK(!keyboardActivity(p, kb));
    kb.set(Key::W, true); // bound to a stick direction
    CHECK(keyboardActivity(p, kb));
}

static void testJson()
{
    std::string err;
    auto v = json::parse(R"({"a": [1, -2.5e2, true, false, null], "s": "q\"\\\/\n\u00e9\ud83d\ude00", "o": {}})", &err);
    CHECK(v.has_value());
    if (v)
    {
        CHECK(v->find("a") && v->find("a")->asArray().size() == 5);
        CHECK(v->find("a")->asArray()[1].asNumber() == -250.0);
        CHECK(v->find("s")->asString() == "q\"\\/\n\xC3\xA9\xF0\x9F\x98\x80");
        CHECK(v->find("o")->isObject() && v->find("missing") == nullptr);
        const auto again = json::parse(json::dump(*v), &err);
        CHECK(again && json::dump(*again) == json::dump(*v));
    }
    CHECK(!json::parse("[1,]", &err));
    CHECK(!json::parse("01", &err));
    CHECK(!json::parse("\"abc", &err));
    CHECK(!json::parse("{\"a\" 1}", &err));
    CHECK(!json::parse("[1] x", &err) && err.find("trailing") != std::string::npos);
    CHECK(!json::parse("\"\\ud800\"", &err));
    CHECK(json::parse("\xEF\xBB\xBF{}", &err).has_value()); // BOM tolerated
    CHECK(json::dump(json::Value::fromFloat(0.15f)) == "0.15\n");
}

static InputConfig sampleConfig()
{
    InputConfig cfg;
    cfg.rumble.enabled = false;
    cfg.rumble.intensity = 0.35f;
    cfg.glyphOverride = GlyphStyle::Nintendo;
    cfg.allowBackgroundInput = false;
    Profile custom = defaultProfile();
    custom.name = "racing \"pro\"";
    custom.bindings(Ps2Button::Cross) = {InputSource::axisPos(GamepadAxis::RightTrigger), InputSource::key(Key::K)};
    custom.bindings(Ps2Button::Square) = {};
    custom.bindings(Ps2Button::Left) = {InputSource::axisNeg(GamepadAxis::LeftX), InputSource::button(GamepadButton::LeftPaddle1)};
    custom.leftStick.physical = StickBinding::Physical::Right;
    custom.leftStick.calibration.innerDeadzone = 0.123f;
    custom.leftStick.calibration.outerDeadzone = 0.877f;
    custom.leftStick.calibration.curve = ResponseCurve::Exponent;
    custom.leftStick.calibration.exponent = 1.7f;
    custom.leftStick.calibration.invertY = true;
    custom.leftStick.up = {InputSource::key(Key::Up), InputSource::button(GamepadButton::DpadUp)};
    custom.rightStick.physical = StickBinding::Physical::None;
    custom.rightStick.right.clear();
    custom.leftTrigger.deadzone = 0.02f;
    custom.leftTrigger.digitalThreshold = 0.6f;
    custom.axisButtonThreshold = 0.42f;
    cfg.profiles.push_back(custom);
    cfg.slotProfile = {"default", "racing \"pro\"", "default", "nope"};
    cfg.slotDevice = {"030000005e0400008e02000000007200", "", "keyboard", "0300abcd/SER123"};
    return cfg;
}

static void testConfig()
{
    const InputConfig cfg = sampleConfig();
    std::string err;
    const auto parsed = json::parse(json::dump(toJson(cfg)), &err);
    CHECK(parsed.has_value());
    InputConfig back;
    CHECK(parsed && fromJson(*parsed, back, &err));
    CHECK(back == cfg);
    CHECK(back.profileForSlot(1).name == "racing \"pro\"");
    CHECK(back.profileForSlot(3).name == "default"); // unknown name -> first profile

    // File round trip (atomic save creates the folder).
    const auto dir = std::filesystem::temp_directory_path() / "sr_input_tests";
    std::filesystem::remove_all(dir);
    const auto file = dir / "sub" / "input.json";
    CHECK(saveConfig(cfg, file, &err));
    InputConfig loaded;
    CHECK(loadConfig(loaded, file, &err));
    CHECK(loaded == cfg);
    CHECK(!std::filesystem::exists(dir / "sub" / "input.json.tmp"));

    // Missing keys keep defaults.
    InputConfig partial;
    CHECK(fromJson(*json::parse(R"({"rumble": {"intensity": 0.5}})"), partial, &err));
    CHECK(partial.rumble.enabled && partial.rumble.intensity == 0.5f && partial.profiles.size() == 1);
    CHECK(partial.profiles[0] == defaultProfile());
    // Partial profile: unspecified buttons keep their default bindings.
    CHECK(fromJson(*json::parse(R"({"profiles": [{"name": "x", "buttons": {"cross": ["key:k"]}}]})"), partial, &err));
    CHECK(partial.profiles[0].bindings(Ps2Button::Cross) == std::vector<InputSource>{InputSource::key(Key::K)});
    CHECK(partial.profiles[0].bindings(Ps2Button::Circle) == defaultProfile().bindings(Ps2Button::Circle));

    // Strict errors leave the target untouched.
    InputConfig untouched = sampleConfig();
    CHECK(!fromJson(*json::parse(R"({"profiles": [{"name": "a", "buttons": {"cross": ["pad:bogus"]}}]})"), untouched, &err));
    CHECK(err.find("pad:bogus") != std::string::npos);
    CHECK(untouched == sampleConfig());
    CHECK(!fromJson(*json::parse(R"({"version": 99})"), untouched, &err));
    CHECK(!fromJson(*json::parse(R"({"profiles": [{"name": "a"}, {"name": "a"}]})"), untouched, &err));
    CHECK(!fromJson(*json::parse(R"({"profiles": [{"name": "a", "buttons": {"turbo": []}}]})"), untouched, &err));
    CHECK(!fromJson(*json::parse(R"({"glyphStyle": "sega"})"), untouched, &err));
    CHECK(!fromJson(*json::parse(R"({"rumble": {"enabled": 1}})"), untouched, &err));
    CHECK(!loadConfig(untouched, dir / "does_not_exist.json", &err));
    std::filesystem::remove_all(dir);
}

static void testSlots()
{
    SlotAssigner s;
    CHECK(s.onDeviceAdded(1, "A") == -1); // new device waits for a press
    CHECK(s.onDeviceActivity(1, "A") == 0);
    CHECK(s.onDeviceActivity(1, "A") == 0); // idempotent
    CHECK(s.onDeviceAdded(2, "B") == -1);
    CHECK(s.onDeviceActivity(2, "B") == 1);
    CHECK(s.onDeviceRemoved(1) == 0);
    CHECK(!s.slot(0).connected() && s.slot(0).identity == "A"); // reserved
    CHECK(s.onDeviceActivity(3, "C") == 2); // a free slot beats a stale reservation
    CHECK(s.onDeviceAdded(4, "A") == 0);    // sticky: same identity, new instance id
    CHECK(s.slotOf(4) == 0 && s.slotOf(1) == -1);
    CHECK(s.onDeviceActivity(5, "D") == 3);
    CHECK(s.onDeviceActivity(6, "E") == -1); // all four connected
    CHECK(s.onDeviceRemoved(3) == 2);
    CHECK(s.onDeviceActivity(6, "E") == 2); // evicts C's stale reservation
    CHECK(s.onDeviceAdded(7, "C") == -1);   // C lost its slot
    CHECK(s.onDeviceRemoved(99) == -1);

    // Manual assignment swaps.
    CHECK(s.assign(0, 2, "B"));
    CHECK(s.slotOf(2) == 0 && s.slotOf(4) == 1);
    CHECK(!s.assign(4, 2, "B") && !s.assign(0, kInvalidDevice, "x"));
    s.release(1);
    CHECK(s.slotOf(4) == -1 && s.slot(1).identity.empty());

    // Reservations persist and restore.
    const auto res = s.reservations();
    CHECK(res[0] == "B" && res[1].empty() && res[2] == "E" && res[3] == "D");
    SlotAssigner fresh;
    fresh.setReservations(res);
    CHECK(fresh.onDeviceAdded(10, "D") == 3);
    CHECK(fresh.onDeviceAdded(11, "E") == 2);
    CHECK(fresh.onDeviceAdded(12, "Z") == -1);
    CHECK(fresh.onDeviceActivity(12, "Z") == 1);

    // Two identical pads (same GUID, no serial): each gets its own slot; replug fills lowest.
    SlotAssigner twins;
    CHECK(twins.onDeviceActivity(20, "G") == 0);
    CHECK(twins.onDeviceActivity(21, "G") == 1);
    twins.onDeviceRemoved(20);
    twins.onDeviceRemoved(21);
    CHECK(twins.onDeviceAdded(22, "G") == 0);
    CHECK(twins.onDeviceAdded(23, "G") == 1);
}

static void testDeviceTypes()
{
    DeviceInfo d;
    d.reported = ReportedType::Xbox360;
    CHECK(classify(d) == ControllerType::Xbox360);
    d.reported = ReportedType::XboxOne;
    d.vendor = 0x045E;
    d.product = 0x02EA;
    CHECK(classify(d) == ControllerType::XboxOne);
    d.product = 0x0B12;
    CHECK(classify(d) == ControllerType::XboxSeries);
    d.reported = ReportedType::PS4;
    CHECK(classify(d) == ControllerType::DualShock4);
    d.reported = ReportedType::PS5;
    CHECK(classify(d) == ControllerType::DualSense);
    d.reported = ReportedType::SwitchPro;
    CHECK(classify(d) == ControllerType::SwitchPro);
    d.reported = ReportedType::JoyConPair;
    CHECK(classify(d) == ControllerType::JoyCon);
    d.reported = ReportedType::Xbox360;
    d.vendor = 0x2DC8;
    CHECK(classify(d) == ControllerType::EightBitDo);
    d.vendor = 0x1234;
    d.name = "8BitDo SN30 Pro";
    CHECK(classify(d) == ControllerType::EightBitDo);
    d.name = "Some pad";
    d.reported = ReportedType::Standard;
    CHECK(classify(d) == ControllerType::Generic);

    CHECK(glyphStyleFor(ControllerType::XboxSeries) == GlyphStyle::Xbox);
    CHECK(glyphStyleFor(ControllerType::DualShock4) == GlyphStyle::PlayStation);
    CHECK(glyphStyleFor(ControllerType::DualSense) == GlyphStyle::PlayStation);
    CHECK(glyphStyleFor(ControllerType::JoyCon) == GlyphStyle::Nintendo);
    CHECK(glyphStyleFor(ControllerType::EightBitDo) == GlyphStyle::Nintendo);
    CHECK(glyphStyleFor(ControllerType::Generic) == GlyphStyle::PS2Classic);
    CHECK(glyphStyleFor(ControllerType::Keyboard) == GlyphStyle::Keyboard);

    d.guid = "0300";
    d.serial = "";
    CHECK(deviceIdentity(d) == "0300");
    d.serial = "AB:CD";
    CHECK(deviceIdentity(d) == "0300/AB:CD");
}

static void testRumbleMath()
{
    const uint8_t act[6] = {1, 200, 0, 0, 0, 0};
    MotorCommand c = decodeActDirect(act, kDefaultActAlign);
    CHECK(c.small && c.large == 200);
    const ActuatorAlign swapped = {0xFF, 0xFF, 0x01, 0x00, 0xFF, 0xFF};
    const uint8_t act2[6] = {0xFF, 0xFF, 0x40, 0xFF, 0, 0};
    c = decodeActDirect(act2, swapped);
    CHECK(c.small && c.large == 0x40);
    const uint8_t act3[6] = {0, 0, 0, 0x02, 0, 0}; // bit 0 clear -> small motor off
    c = decodeActDirect(act3, swapped);
    CHECK(!c.small && c.large == 0);

    RumbleSettings rs;
    RumbleOutput o = translateRumble({true, 255}, rs);
    CHECK(o.low == 65535 && o.high == 65535);
    o = translateRumble({false, 200}, rs);
    CHECK(o.low == 51400 && o.high == 0);
    rs.intensity = 0.5f;
    o = translateRumble({true, 255}, rs);
    CHECK(o.low == 32768 && o.high == 32768); // lround(32767.5)
    rs.intensity = 3.0f;                       // clamped
    CHECK(translateRumble({true, 255}, rs).low == 65535);
    rs.enabled = false;
    CHECK(!translateRumble({true, 255}, rs).active());
}

static void testInputSystem()
{
    FakeGamepads pads;
    FakeKeyboard kb;
    InputSystem in(&pads, &kb);
    uint64_t now = 1000;
    in.setClock([&now] { return now; });

    pads.plug(10, "GUID-X360");
    in.update();
    CHECK(!in.pollPad(0).connected && in.pollPad(0).buttons == 0xFFFF);
    auto events = in.drainEvents();
    CHECK(events.size() == 2); // pad + keyboard added
    CHECK(in.devices().size() == 2);

    // First press claims P1 and is delivered to the game.
    pads.button(10, GamepadButton::South, true);
    in.update();
    PadState s = in.pollPad(0);
    CHECK(s.connected && s.pressed(Ps2Button::Cross));
    CHECK(in.slotInfo(0).connected && in.slotInfo(0).type == ControllerType::Xbox360 &&
          in.slotInfo(0).glyph == GlyphStyle::Xbox);
    events = in.drainEvents();
    CHECK(events.size() == 1 && events[0].type == InputSystem::Event::Type::SlotClaimed && events[0].slot == 0);

    // Unbound key does not claim; a bound key claims P2 for the keyboard.
    kb.snap.set(Key::F12, true);
    in.update();
    CHECK(!in.slotInfo(1).reserved);
    kb.snap.set(Key::Space, true);
    in.update();
    CHECK(in.slotInfo(1).connected && in.slotInfo(1).device == kKeyboardDevice);
    CHECK(in.pollPad(1).pressed(Ps2Button::Cross) && in.slotInfo(1).glyph == GlyphStyle::Keyboard);
    // P1 (gamepad) is unaffected by the keyboard and vice versa.
    pads.button(10, GamepadButton::South, false);
    in.update();
    CHECK(!in.pollPad(0).pressed(Ps2Button::Cross) && in.pollPad(1).pressed(Ps2Button::Cross));
    kb.snap = KeyboardSnapshot{};

    // A DualSense joins as P3.
    pads.plug(20, "GUID-DS", ReportedType::PS5, 0x054C, 0x0CE6, "DualSense");
    in.update();
    CHECK(!in.slotInfo(2).reserved);
    pads.axis(20, GamepadAxis::RightTrigger, 1.0f); // trigger press claims too
    in.update();
    CHECK(in.slotInfo(2).connected && in.slotInfo(2).glyph == GlyphStyle::PlayStation);
    CHECK(in.pollPad(2).pressureOf(Ps2Button::R2) == 255);

    // Hot-unplug P1: neutral + reserved; replug (new instance id) re-attaches without a press.
    in.drainEvents();
    pads.unplug(10);
    in.update();
    CHECK(!in.pollPad(0).connected && in.slotInfo(0).reserved && !in.slotInfo(0).connected);
    events = in.drainEvents();
    CHECK(events.size() == 2 && events[1].type == InputSystem::Event::Type::SlotDisconnected);
    pads.plug(11, "GUID-X360");
    in.update();
    CHECK(in.pollPad(0).connected && in.slotInfo(0).device == 11);

    // Config reflects sticky assignments; a fresh system restores them.
    InputConfig cfg = in.config();
    CHECK(cfg.slotDevice[0] == "GUID-X360" && cfg.slotDevice[1] == "keyboard" && cfg.slotDevice[2] == "GUID-DS");
    {
        FakeGamepads pads2;
        pads2.plug(50, "GUID-DS", ReportedType::PS5);
        InputSystem in2(&pads2, nullptr);
        in2.update();
        CHECK(!in2.slotInfo(2).connected);
        in2.setConfig(cfg); // devices already attached match restored reservations
        CHECK(in2.slotInfo(2).connected && in2.slotInfo(2).device == 50);
        CHECK(in2.devices().size() == 1); // no keyboard source
    }

    // Glyph override.
    cfg.glyphOverride = GlyphStyle::PS2Classic;
    in.setConfig(cfg);
    CHECK(in.slotInfo(2).glyph == GlyphStyle::PS2Classic);
    cfg.glyphOverride = GlyphStyle::Auto;
    in.setConfig(cfg);

    // Release + held button: no re-claim until released and pressed again (rising edge).
    pads.button(11, GamepadButton::North, true);
    in.update();
    in.release(0);
    in.update();
    CHECK(!in.slotInfo(0).reserved);
    in.update();
    CHECK(!in.slotInfo(0).reserved);
    pads.button(11, GamepadButton::North, false);
    in.update();
    pads.button(11, GamepadButton::North, true);
    in.update();
    CHECK(in.slotInfo(0).device == 11);
    pads.button(11, GamepadButton::North, false);

    // Per-slot profile.
    Profile swapped = defaultProfile();
    swapped.name = "swap";
    swapped.bindings(Ps2Button::Cross) = {InputSource::button(GamepadButton::East)};
    swapped.bindings(Ps2Button::Circle) = {InputSource::button(GamepadButton::South)};
    cfg = in.config();
    cfg.profiles.push_back(swapped);
    cfg.slotProfile[0] = "swap";
    in.setConfig(cfg);
    pads.button(11, GamepadButton::South, true);
    in.update();
    CHECK(in.pollPad(0).pressed(Ps2Button::Circle) && !in.pollPad(0).pressed(Ps2Button::Cross));
    pads.button(11, GamepadButton::South, false);
    in.update();

    // ---- rumble ----
    pads.calls.clear();
    const uint8_t act[6] = {1, 200, 0, 0, 0, 0};
    in.setActDirect(0, act);
    CHECK(pads.calls.empty()); // the game thread only records; update() talks to the device
    in.update();
    CHECK(pads.calls.size() == 1 && pads.calls[0].id == 11 && pads.calls[0].low == 51400 && pads.calls[0].high == 65535 &&
          pads.calls[0].ms == InputSystem::kRumbleDurationMs);
    in.update(); // unchanged and not yet due: no resend
    CHECK(pads.calls.size() == 1);
    now += InputSystem::kRumbleRefreshMs;
    in.update(); // keep-alive refresh
    CHECK(pads.calls.size() == 2 && pads.calls[1].low == 51400);
    // Intensity slider applies immediately.
    cfg = in.config();
    cfg.rumble.intensity = 0.5f;
    in.setConfig(cfg);
    CHECK(pads.calls.size() == 3 && pads.calls[2].low == 25700 && pads.calls[2].high == 32768);
    // Stop.
    in.setMotors(0, MotorCommand{});
    in.update();
    CHECK(pads.calls.size() == 4 && pads.calls[3].low == 0 && pads.calls[3].high == 0 && pads.calls[3].ms == 0);
    CHECK(in.lastRumbleResult(0) == RumbleResult::Ok);
    // Custom act align.
    const uint8_t align[6] = {0xFF, 0x01, 0xFF, 0xFF, 0xFF, 0xFF};
    in.setActAlign(0, align);
    const uint8_t act2[6] = {1, 0x80, 0, 0, 0, 0}; // byte 0 now unused
    in.setActDirect(0, act2);
    in.update();
    CHECK(pads.calls.back().low == static_cast<uint16_t>(std::lround(0x80 * 257 * 0.5f)) && pads.calls.back().high == 0);
    // Rumble on the keyboard slot is unsupported (no backend call).
    const size_t before = pads.calls.size();
    in.setMotors(1, MotorCommand{true, 255});
    in.update();
    CHECK(in.lastRumbleResult(1) == RumbleResult::Unsupported && pads.calls.size() == before);
    // Unplugging a rumbling pad never sends to the dead device.
    in.setMotors(2, MotorCommand{true, 255});
    in.update();
    CHECK(pads.calls.back().id == 20 && pads.calls.back().high == 32768);
    pads.unplug(20);
    const size_t beforeUnplug = pads.calls.size();
    now += 1000;
    in.update();
    for (size_t i = beforeUnplug; i < pads.calls.size(); ++i)
        CHECK(pads.calls[i].id != 20);
    // Pad without motors: Unsupported, and no keep-alive spam.
    pads.plug(30, "GUID-NORUMBLE", ReportedType::Standard, 0x1111, 0x2222, "Cheap pad", "", false);
    pads.button(30, GamepadButton::Start, true);
    in.update();
    CHECK(in.slotInfo(3).device == 30);             // free P4 beats P3, still reserved for the DualSense
    CHECK(in.slotInfo(2).reserved && !in.slotInfo(2).connected);
    in.setMotors(3, MotorCommand{false, 100});
    in.update();
    CHECK(in.lastRumbleResult(3) == RumbleResult::Unsupported);
    auto callsTo = [&pads](DeviceId id) { return std::count_if(pads.calls.begin(), pads.calls.end(), [id](const auto &c) { return c.id == id; }); };
    const auto afterUnsupported = callsTo(30);
    CHECK(afterUnsupported == 1);
    now += 1000;
    in.update(); // P1 (still rumbling) gets its keep-alive, the motorless pad gets nothing
    CHECK(callsTo(30) == afterUnsupported);
    // stopAllRumble acts immediately (shutdown path).
    const size_t beforeStop = pads.calls.size();
    in.stopAllRumble();
    CHECK(pads.calls.size() == beforeStop + 1 && pads.calls.back().id == 11 && pads.calls.back().low == 0);
}

static void testPollingThread()
{
    FakeGamepads pads;
    pads.plug(7, "GUID-T");
    InputSystem in(&pads, nullptr);
    CHECK(in.startPolling(std::chrono::milliseconds(1)));
    CHECK(!in.startPolling(std::chrono::milliseconds(1))); // already running
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (pads.updates.load() < 5 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(pads.updates.load() >= 5);
    CHECK(in.devices().size() == 1);
    in.stopPolling();
    const int after = pads.updates.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(pads.updates.load() == after);
}

static void testCapture()
{
    using R = BindingCapture::Result;
    BindingCapture c;
    RawGamepadState pad;
    KeyboardSnapshot keys;
    // The button that started it is still held, and so is a drifting stick: neither counts.
    pad.buttons = 1u << static_cast<unsigned>(GamepadButton::South);
    pad.axes[static_cast<size_t>(GamepadAxis::LeftY)] = -0.9f;
    c.start(BindingKind::Gamepad);
    CHECK(c.feed(pad, keys) == R::Waiting && c.feed(pad, keys) == R::Waiting);
    pad = {};
    CHECK(c.feed(pad, keys) == R::Waiting);
    keys.set(Key::X, true); // a key does not end the wait for a gamepad button
    CHECK(c.feed(pad, keys) == R::Waiting);
    pad.buttons = 1u << static_cast<unsigned>(GamepadButton::Guide);
    CHECK(c.feed(pad, keys) == R::Waiting);
    pad.buttons = 1u << static_cast<unsigned>(GamepadButton::South); // let go before: now it counts
    CHECK(c.feed(pad, keys) == R::Done && c.source() == InputSource::button(GamepadButton::South));

    c.start(BindingKind::Gamepad);
    pad = {};
    c.feed(pad, keys);
    pad.axes[static_cast<size_t>(GamepadAxis::RightTrigger)] = 0.5f; // half way: not yet
    CHECK(c.feed(pad, keys) == R::Waiting);
    pad.axes[static_cast<size_t>(GamepadAxis::RightTrigger)] = 0.9f;
    CHECK(c.feed(pad, keys) == R::Done && c.source() == InputSource::axisPos(GamepadAxis::RightTrigger));
    c.start(BindingKind::Gamepad);
    pad = {};
    c.feed(pad, keys);
    pad.axes[static_cast<size_t>(GamepadAxis::LeftX)] = -1.0f;
    CHECK(c.feed(pad, keys) == R::Done && c.source() == InputSource::axisNeg(GamepadAxis::LeftX));

    c.start(BindingKind::Keyboard);
    CHECK(c.feed(pad, keys) == R::Waiting && c.feed(pad, keys) == R::Waiting); // X held since before
    keys.set(Key::Space, true);
    CHECK(c.feed(pad, keys) == R::Done && c.source() == InputSource::key(Key::Space));
    keys = {};
    c.start(BindingKind::Keyboard);
    c.feed(pad, keys);
    keys.set(Key::Escape, true);
    CHECK(c.feed(pad, keys) == R::Cancelled);
}

static void testProfileEdits()
{
    InputConfig cfg;
    const Profile before = cfg.profileForSlot(0);
    Profile &two = editableProfile(cfg, 1); // both players used "default"
    CHECK(two.name == "player2" && cfg.slotProfile[1] == "player2" && cfg.slotProfile[0] == "default");
    const int cross = static_cast<int>(Ps2Button::Cross), square = static_cast<int>(Ps2Button::Square);
    // East was Circle's: it moves, and only the gamepad side of Cross changes.
    const int from = bind(two, cross, InputSource::button(GamepadButton::East));
    CHECK(from == static_cast<int>(Ps2Button::Circle));
    CHECK(targetBindings(two, cross).front() == InputSource::button(GamepadButton::East));
    CHECK(targetBindings(two, cross).size() == targetBindings(before, cross).size());
    for (const InputSource &s : targetBindings(two, from)) CHECK(!(s == InputSource::button(GamepadButton::East)));
    CHECK(cfg.profileForSlot(0) == before); // player 1 is untouched
    CHECK(&editableProfile(cfg, 1) == cfg.findProfile("player2") && cfg.profiles.size() == 2); // no second copy
    // A key taken from a stick direction.
    Profile &again = editableProfile(cfg, 1);
    const int up = kPs2ButtonCount;
    const InputSource w = targetBindings(again, up).front();
    CHECK(w == InputSource::key(Key::W) && bind(again, square, w) == up && targetBindings(again, up).empty());
    CHECK(bind(again, square, w) == -1); // the same one again
    unbind(again, square, BindingKind::Keyboard);
    for (const InputSource &s : targetBindings(again, square)) CHECK(s.isGamepad());
    // What was edited survives the file.
    InputConfig loaded;
    std::string error;
    CHECK(fromJson(toJson(cfg), loaded, &error) && loaded == cfg);
}

static void testStickMeasure()
{
    using S = StickMeasure::Step;
    StickMeasure m;
    m.start();
    m.feed(0.8f, 0.0f, 0.1f); // the thumb leaves the stick
    for (int i = 0; i < 20 && m.step() == S::Rest; ++i) m.feed(0.06f, 0.05f, 0.1f);
    CHECK(m.step() == S::Turn);
    for (int i = 0; i < 80 && m.step() == S::Turn; ++i)
    {
        const float a = static_cast<float>(i) * 0.3f, reach = 0.86f + 0.1f * std::fabs(std::cos(a));
        m.feed(reach * std::cos(a), reach * std::sin(a), 0.1f);
    }
    CHECK(m.step() == S::Done);
    StickCalibration cal;
    m.apply(cal);
    CHECK(cal.innerDeadzone > 0.1f && cal.innerDeadzone < 0.2f && cal.outerDeadzone > 0.8f && cal.outerDeadzone < 0.9f);
    CHECK(applyStick(cal, 0.06f, 0.05f).x == 0.0f && near(applyStick(cal, 0.0f, 0.9f).y, 1.0f));

    m.start(); // held during the rest
    for (int i = 0; i < 20; ++i) m.feed(0.7f, 0.0f, 0.1f);
    CHECK(m.step() == S::Failed);
    m.start(); // never turned all round
    for (int i = 0; i < 20 && m.step() == S::Rest; ++i) m.feed(0.0f, 0.0f, 0.1f);
    for (int i = 0; i < 200; ++i) m.feed(1.0f, 0.0f, 0.1f);
    CHECK(m.step() == S::Failed);
    const StickCalibration kept = cal;
    m.apply(cal);
    CHECK(cal == kept);
}

static void testMenuOpen()
{
    FakeGamepads pads;
    FakeKeyboard keyboard;
    pads.plug(1, "aaaa");
    InputSystem in(&pads, &keyboard);
    uint64_t now = 1000;
    in.setClock([&] { return now; });
    in.update();
    in.assign(0, 1);
    in.setMotors(0, {true, 255});
    in.update();
    CHECK(!pads.calls.empty() && pads.calls.back().low != 0);
    in.setMenuOpen(true);
    CHECK(pads.calls.back().low == 0 && pads.calls.back().high == 0); // the game's rumble is held
    keyboard.snap.set(Key::Return, true); // moving in the menu must not make the keyboard player 2
    in.update();
    CHECK(in.slotInfo(1).device == kInvalidDevice && in.rawKeyboard().down(Key::Return));
    in.testRumble(0);
    in.update();
    CHECK(pads.calls.back().low != 0);
    now += 700;
    in.update();
    CHECK(pads.calls.back().low == 0);
    pads.button(1, GamepadButton::North, true);
    in.update();
    CHECK(in.rawGamepad(-1).down(GamepadButton::North) && in.rawGamepad(0).down(GamepadButton::North) && !in.rawGamepad(1).buttons);
    in.setMenuOpen(false);
    in.update();
    CHECK(pads.calls.back().low != 0);                       // and comes back
    CHECK(in.slotInfo(1).device == kInvalidDevice);          // still held from the menu
    keyboard.snap = {};
    in.update();
    keyboard.snap.set(Key::Return, true);
    in.update();
    CHECK(in.slotInfo(1).device == kKeyboardDevice);
}

int main()
{
    testCalibration();
    testPacking();
    testSources();
    testTranslate();
    testJson();
    testConfig();
    testSlots();
    testDeviceTypes();
    testRumbleMath();
    testInputSystem();
    testPollingThread();
    testCapture();
    testProfileEdits();
    testStickMeasure();
    testMenuOpen();
    std::printf(g_fail ? "%d of %d check(s) failed\n" : "all %d input checks passed\n", g_fail ? g_fail : g_checks, g_checks);
    return g_fail ? 1 : 0;
}
