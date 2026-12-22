#include "input/config.h"

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

namespace sr::input
{
    namespace
    {
        using json::Array;
        using json::Object;
        using json::Value;

        Value sourcesToJson(const std::vector<InputSource> &list)
        {
            Array a;
            for (const InputSource &s : list)
                if (s.kind != InputSource::Kind::None)
                    a.emplace_back(toString(s));
            return Value(std::move(a));
        }

        const char *physicalName(StickBinding::Physical p)
        {
            switch (p)
            {
            case StickBinding::Physical::Left: return "left";
            case StickBinding::Physical::Right: return "right";
            case StickBinding::Physical::None: break;
            }
            return "none";
        }

        Value stickToJson(const StickBinding &b)
        {
            Object o;
            o.emplace_back("source", physicalName(b.physical));
            o.emplace_back("innerDeadzone", Value::fromFloat(b.calibration.innerDeadzone));
            o.emplace_back("outerDeadzone", Value::fromFloat(b.calibration.outerDeadzone));
            o.emplace_back("curve", b.calibration.curve == ResponseCurve::Exponent ? "exponent" : "linear");
            o.emplace_back("exponent", Value::fromFloat(b.calibration.exponent));
            o.emplace_back("invertX", b.calibration.invertX);
            o.emplace_back("invertY", b.calibration.invertY);
            o.emplace_back("up", sourcesToJson(b.up));
            o.emplace_back("down", sourcesToJson(b.down));
            o.emplace_back("left", sourcesToJson(b.left));
            o.emplace_back("right", sourcesToJson(b.right));
            return Value(std::move(o));
        }

        Value triggerToJson(const TriggerCalibration &t)
        {
            Object o;
            o.emplace_back("deadzone", Value::fromFloat(t.deadzone));
            o.emplace_back("threshold", Value::fromFloat(t.digitalThreshold));
            return Value(std::move(o));
        }

        Value profileToJson(const Profile &p)
        {
            Object buttons;
            for (int i = 0; i < kPs2ButtonCount; ++i)
            {
                const auto b = static_cast<Ps2Button>(i);
                buttons.emplace_back(toString(b), sourcesToJson(p.bindings(b)));
            }
            Object o;
            o.emplace_back("name", p.name);
            o.emplace_back("buttons", Value(std::move(buttons)));
            o.emplace_back("leftStick", stickToJson(p.leftStick));
            o.emplace_back("rightStick", stickToJson(p.rightStick));
            o.emplace_back("leftTrigger", triggerToJson(p.leftTrigger));
            o.emplace_back("rightTrigger", triggerToJson(p.rightTrigger));
            o.emplace_back("axisButtonThreshold", Value::fromFloat(p.axisButtonThreshold));
            return Value(std::move(o));
        }

        // ---- reading ---------------------------------------------------------------------
        class Reader
        {
        public:
            std::string error;
            bool ok() const { return error.empty(); }
            void fail(const std::string &msg)
            {
                if (error.empty())
                    error = msg;
            }

            const Value *object(const Value &parent, const char *key, const std::string &ctx)
            {
                const Value *v = parent.find(key);
                if (v && !v->isObject())
                {
                    fail(ctx + "." + key + ": expected an object");
                    return nullptr;
                }
                return v;
            }
            void boolean(const Value &parent, const char *key, bool &out, const std::string &ctx)
            {
                if (const Value *v = parent.find(key))
                {
                    if (v->isBool()) out = v->asBool();
                    else fail(ctx + "." + key + ": expected true/false");
                }
            }
            void number(const Value &parent, const char *key, float &out, const std::string &ctx)
            {
                if (const Value *v = parent.find(key))
                {
                    if (v->isNumber()) out = static_cast<float>(v->asNumber());
                    else fail(ctx + "." + key + ": expected a number");
                }
            }
            bool string(const Value &parent, const char *key, std::string &out, const std::string &ctx)
            {
                if (const Value *v = parent.find(key))
                {
                    if (v->isString())
                    {
                        out = v->asString();
                        return true;
                    }
                    fail(ctx + "." + key + ": expected a string");
                }
                return false;
            }
            void sources(const Value &parent, const char *key, std::vector<InputSource> &out, const std::string &ctx)
            {
                const Value *v = parent.find(key);
                if (!v)
                    return;
                if (!v->isArray())
                {
                    fail(ctx + "." + key + ": expected an array of source strings");
                    return;
                }
                std::vector<InputSource> list;
                for (const Value &e : v->asArray())
                {
                    if (!e.isString())
                    {
                        fail(ctx + "." + key + ": expected source strings");
                        return;
                    }
                    const auto s = parseInputSource(e.asString());
                    if (!s)
                    {
                        fail(ctx + "." + key + ": unknown input source \"" + e.asString() + "\"");
                        return;
                    }
                    list.push_back(*s);
                }
                out = std::move(list);
            }

            void stick(const Value &parent, const char *key, StickBinding &b, const std::string &ctxParent)
            {
                const std::string ctx = ctxParent + "." + key;
                const Value *o = object(parent, key, ctxParent);
                if (!o)
                    return;
                std::string text;
                if (string(*o, "source", text, ctx))
                {
                    if (text == "left") b.physical = StickBinding::Physical::Left;
                    else if (text == "right") b.physical = StickBinding::Physical::Right;
                    else if (text == "none") b.physical = StickBinding::Physical::None;
                    else fail(ctx + ".source: expected left/right/none");
                }
                number(*o, "innerDeadzone", b.calibration.innerDeadzone, ctx);
                number(*o, "outerDeadzone", b.calibration.outerDeadzone, ctx);
                if (string(*o, "curve", text, ctx))
                {
                    if (text == "linear") b.calibration.curve = ResponseCurve::Linear;
                    else if (text == "exponent") b.calibration.curve = ResponseCurve::Exponent;
                    else fail(ctx + ".curve: expected linear/exponent");
                }
                number(*o, "exponent", b.calibration.exponent, ctx);
                boolean(*o, "invertX", b.calibration.invertX, ctx);
                boolean(*o, "invertY", b.calibration.invertY, ctx);
                sources(*o, "up", b.up, ctx);
                sources(*o, "down", b.down, ctx);
                sources(*o, "left", b.left, ctx);
                sources(*o, "right", b.right, ctx);
            }

            void trigger(const Value &parent, const char *key, TriggerCalibration &t, const std::string &ctxParent)
            {
                const std::string ctx = ctxParent + "." + key;
                if (const Value *o = object(parent, key, ctxParent))
                {
                    number(*o, "deadzone", t.deadzone, ctx);
                    number(*o, "threshold", t.digitalThreshold, ctx);
                }
            }

            Profile profile(const Value &v, const std::string &ctx)
            {
                Profile p = defaultProfile();
                if (!v.isObject())
                {
                    fail(ctx + ": expected an object");
                    return p;
                }
                if (!string(v, "name", p.name, ctx) || p.name.empty())
                    fail(ctx + ".name: required non-empty string");
                if (const Value *buttons = object(v, "buttons", ctx))
                {
                    for (const auto &kv : buttons->asObject())
                    {
                        Ps2Button b;
                        if (!parsePs2Button(kv.first.c_str(), b))
                        {
                            fail(ctx + ".buttons: unknown PS2 button \"" + kv.first + "\"");
                            continue;
                        }
                        sources(*buttons, kv.first.c_str(), p.bindings(b), ctx + ".buttons");
                    }
                }
                stick(v, "leftStick", p.leftStick, ctx);
                stick(v, "rightStick", p.rightStick, ctx);
                trigger(v, "leftTrigger", p.leftTrigger, ctx);
                trigger(v, "rightTrigger", p.rightTrigger, ctx);
                number(v, "axisButtonThreshold", p.axisButtonThreshold, ctx);
                return p;
            }
        };

        bool readFile(const std::filesystem::path &path, std::string &out)
        {
            std::ifstream in(path, std::ios::binary);
            if (!in)
                return false;
            std::ostringstream ss;
            ss << in.rdbuf();
            out = ss.str();
            return !in.bad();
        }
    }

    const Profile &InputConfig::profileForSlot(int slot) const
    {
        static const Profile kBuiltIn = defaultProfile();
        if (slot >= 0 && slot < kMaxPlayers)
            for (const Profile &p : profiles)
                if (p.name == slotProfile[static_cast<size_t>(slot)])
                    return p;
        return profiles.empty() ? kBuiltIn : profiles.front();
    }

    Profile *InputConfig::findProfile(const std::string &name)
    {
        for (Profile &p : profiles)
            if (p.name == name)
                return &p;
        return nullptr;
    }

    bool InputConfig::operator==(const InputConfig &o) const
    {
        return rumble.enabled == o.rumble.enabled && rumble.intensity == o.rumble.intensity &&
               glyphOverride == o.glyphOverride && allowBackgroundInput == o.allowBackgroundInput &&
               profiles == o.profiles && slotProfile == o.slotProfile && slotDevice == o.slotDevice;
    }

    json::Value toJson(const InputConfig &cfg)
    {
        Object rumble;
        rumble.emplace_back("enabled", cfg.rumble.enabled);
        rumble.emplace_back("intensity", Value::fromFloat(cfg.rumble.intensity));

        Array slots;
        for (int i = 0; i < kMaxPlayers; ++i)
        {
            Object s;
            s.emplace_back("profile", cfg.slotProfile[static_cast<size_t>(i)]);
            s.emplace_back("device", cfg.slotDevice[static_cast<size_t>(i)]);
            slots.emplace_back(std::move(s));
        }
        Array profiles;
        for (const Profile &p : cfg.profiles)
            profiles.push_back(profileToJson(p));

        Object root;
        root.emplace_back("version", InputConfig::kVersion);
        root.emplace_back("rumble", Value(std::move(rumble)));
        root.emplace_back("glyphStyle", toString(cfg.glyphOverride));
        root.emplace_back("allowBackgroundInput", cfg.allowBackgroundInput);
        root.emplace_back("slots", Value(std::move(slots)));
        root.emplace_back("profiles", Value(std::move(profiles)));
        return Value(std::move(root));
    }

    bool fromJson(const json::Value &v, InputConfig &out, std::string *error)
    {
        Reader r;
        InputConfig cfg;
        if (!v.isObject())
            r.fail("root: expected an object");
        else
        {
            if (const Value *ver = v.find("version"))
            {
                if (!ver->isNumber())
                    r.fail("version: expected a number");
                else if (ver->asNumber() > InputConfig::kVersion)
                    r.fail("version " + std::to_string(static_cast<int>(ver->asNumber())) +
                           " is newer than this build understands (" + std::to_string(InputConfig::kVersion) + ")");
            }
            if (const Value *rumble = r.object(v, "rumble", "root"))
            {
                r.boolean(*rumble, "enabled", cfg.rumble.enabled, "rumble");
                r.number(*rumble, "intensity", cfg.rumble.intensity, "rumble");
            }
            std::string glyph;
            if (r.string(v, "glyphStyle", glyph, "root") && !parseGlyphStyle(glyph, cfg.glyphOverride))
                r.fail("glyphStyle: expected auto/xbox/playstation/nintendo/ps2classic/keyboard");
            r.boolean(v, "allowBackgroundInput", cfg.allowBackgroundInput, "root");

            if (const Value *profiles = v.find("profiles"))
            {
                if (!profiles->isArray() || profiles->asArray().empty())
                    r.fail("profiles: expected a non-empty array");
                else
                {
                    cfg.profiles.clear();
                    for (size_t i = 0; i < profiles->asArray().size(); ++i)
                    {
                        Profile p = r.profile(profiles->asArray()[i], "profiles[" + std::to_string(i) + "]");
                        if (cfg.findProfile(p.name))
                            r.fail("profiles: duplicate profile name \"" + p.name + "\"");
                        cfg.profiles.push_back(std::move(p));
                    }
                }
            }
            if (const Value *slots = v.find("slots"))
            {
                if (!slots->isArray() || slots->asArray().size() > kMaxPlayers)
                    r.fail("slots: expected an array of at most 4 objects");
                else
                {
                    for (size_t i = 0; i < slots->asArray().size(); ++i)
                    {
                        const Value &s = slots->asArray()[i];
                        const std::string ctx = "slots[" + std::to_string(i) + "]";
                        if (!s.isObject())
                        {
                            r.fail(ctx + ": expected an object");
                            continue;
                        }
                        r.string(s, "profile", cfg.slotProfile[i], ctx);
                        r.string(s, "device", cfg.slotDevice[i], ctx);
                    }
                }
            }
        }
        if (!r.ok())
        {
            if (error)
                *error = r.error;
            return false;
        }
        out = std::move(cfg);
        return true;
    }

    bool saveConfig(const InputConfig &cfg, const std::filesystem::path &path, std::string *error)
    {
        std::error_code ec;
        if (path.has_parent_path())
            std::filesystem::create_directories(path.parent_path(), ec);
        std::filesystem::path tmp = path;
        tmp += ".tmp";
        {
            std::ofstream outFile(tmp, std::ios::binary | std::ios::trunc);
            if (!outFile)
            {
                if (error) *error = "cannot write " + tmp.string();
                return false;
            }
            const std::string text = json::dump(toJson(cfg));
            outFile.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!outFile)
            {
                if (error) *error = "write failed for " + tmp.string();
                return false;
            }
        }
        std::filesystem::rename(tmp, path, ec);
        if (ec)
        {
            std::filesystem::remove(tmp, ec);
            if (error) *error = "cannot replace " + path.string();
            return false;
        }
        return true;
    }

    bool loadConfig(InputConfig &cfg, const std::filesystem::path &path, std::string *error)
    {
        std::string text;
        if (!readFile(path, text))
        {
            if (error) *error = "cannot read " + path.string();
            return false;
        }
        std::string parseError;
        const auto v = json::parse(text, &parseError);
        if (!v)
        {
            if (error) *error = path.string() + ": " + parseError;
            return false;
        }
        std::string convError;
        if (!fromJson(*v, cfg, &convError))
        {
            if (error) *error = path.string() + ": " + convError;
            return false;
        }
        return true;
    }

    std::filesystem::path defaultConfigPath()
    {
#ifdef _WIN32
        if (const wchar_t *dir = _wgetenv(L"SR_USER_DIR"); dir && *dir) // another place, for tests (core/paths.cpp)
            return std::filesystem::path(dir) / L"input.json";
        if (const wchar_t *appData = _wgetenv(L"APPDATA"); appData && *appData)
            return std::filesystem::path(appData) / L"SonicRidersRecomp" / L"input.json";
        return {};
#else
        if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
            return std::filesystem::path(xdg) / "SonicRidersRecomp" / "input.json";
        if (const char *home = std::getenv("HOME"); home && *home)
            return std::filesystem::path(home) / ".config" / "SonicRidersRecomp" / "input.json";
        return {};
#endif
    }
}
