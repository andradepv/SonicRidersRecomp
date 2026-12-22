#include "input/device.h"

#include <algorithm>
#include <cctype>

namespace sr::input
{
    namespace
    {
        constexpr uint16_t kVendorMicrosoft = 0x045E;
        constexpr uint16_t kVendor8BitDo = 0x2DC8;

        // Xbox Series X|S and Elite Series 2 product ids (SDL src/joystick/usb_ids.h).
        bool isXboxSeriesProduct(uint16_t pid)
        {
            switch (pid)
            {
            case 0x0B12: // Xbox Series X|S, USB
            case 0x0B13: // Xbox Series X|S, Bluetooth LE
            case 0x0B00: // Elite Series 2, USB
            case 0x0B05: // Elite Series 2, Bluetooth
            case 0x0B22: // Elite Series 2, Bluetooth LE
                return true;
            default:
                return false;
            }
        }

        std::string lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }
    }

    std::string deviceIdentity(const DeviceInfo &d)
    {
        return d.serial.empty() ? d.guid : d.guid + "/" + d.serial;
    }

    ControllerType classify(const DeviceInfo &d)
    {
        const std::string name = lower(d.name);
        // 8BitDo pads report Xbox/Switch types depending on their mode; the vendor id or name wins.
        if (d.vendor == kVendor8BitDo || name.find("8bitdo") != std::string::npos)
            return ControllerType::EightBitDo;
        switch (d.reported)
        {
        case ReportedType::Xbox360:
            return ControllerType::Xbox360;
        case ReportedType::XboxOne:
            if ((d.vendor == kVendorMicrosoft && isXboxSeriesProduct(d.product)) ||
                name.find("series") != std::string::npos)
                return ControllerType::XboxSeries;
            return ControllerType::XboxOne;
        case ReportedType::PS3: return ControllerType::PS3;
        case ReportedType::PS4: return ControllerType::DualShock4;
        case ReportedType::PS5: return ControllerType::DualSense;
        case ReportedType::SwitchPro: return ControllerType::SwitchPro;
        case ReportedType::JoyConLeft:
        case ReportedType::JoyConRight:
        case ReportedType::JoyConPair: return ControllerType::JoyCon;
        case ReportedType::GameCube: return ControllerType::GameCube;
        case ReportedType::Steam: return ControllerType::Steam;
        case ReportedType::Unknown:
        case ReportedType::Standard:
            break;
        }
        return ControllerType::Generic;
    }

    GlyphStyle glyphStyleFor(ControllerType t)
    {
        switch (t)
        {
        case ControllerType::Xbox360:
        case ControllerType::XboxOne:
        case ControllerType::XboxSeries:
        case ControllerType::Steam:
            return GlyphStyle::Xbox;
        case ControllerType::PS3:
        case ControllerType::DualShock4:
        case ControllerType::DualSense:
            return GlyphStyle::PlayStation;
        case ControllerType::SwitchPro:
        case ControllerType::JoyCon:
        case ControllerType::GameCube:
        case ControllerType::EightBitDo: // 8BitDo print Nintendo-style A/B/X/Y positions
            return GlyphStyle::Nintendo;
        case ControllerType::Keyboard:
            return GlyphStyle::Keyboard;
        case ControllerType::Generic:
            break;
        }
        return GlyphStyle::PS2Classic;
    }

    const char *toString(ControllerType t)
    {
        switch (t)
        {
        case ControllerType::Generic: return "Generic";
        case ControllerType::Xbox360: return "Xbox 360";
        case ControllerType::XboxOne: return "Xbox One";
        case ControllerType::XboxSeries: return "Xbox Series";
        case ControllerType::PS3: return "DualShock 3";
        case ControllerType::DualShock4: return "DualShock 4";
        case ControllerType::DualSense: return "DualSense";
        case ControllerType::SwitchPro: return "Switch Pro";
        case ControllerType::JoyCon: return "Joy-Con";
        case ControllerType::EightBitDo: return "8BitDo";
        case ControllerType::GameCube: return "GameCube";
        case ControllerType::Steam: return "Steam";
        case ControllerType::Keyboard: return "Keyboard";
        }
        return "?";
    }

    const char *toString(GlyphStyle g)
    {
        switch (g)
        {
        case GlyphStyle::Auto: return "auto";
        case GlyphStyle::Xbox: return "xbox";
        case GlyphStyle::PlayStation: return "playstation";
        case GlyphStyle::Nintendo: return "nintendo";
        case GlyphStyle::PS2Classic: return "ps2classic";
        case GlyphStyle::Keyboard: return "keyboard";
        }
        return "auto";
    }

    bool parseGlyphStyle(const std::string &s, GlyphStyle &out)
    {
        for (GlyphStyle g : {GlyphStyle::Auto, GlyphStyle::Xbox, GlyphStyle::PlayStation, GlyphStyle::Nintendo,
                             GlyphStyle::PS2Classic, GlyphStyle::Keyboard})
        {
            if (s == toString(g))
            {
                out = g;
                return true;
            }
        }
        return false;
    }
}
