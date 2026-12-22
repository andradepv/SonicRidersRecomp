#include "input/calibration.h"

#include <algorithm>
#include <cmath>

namespace sr::input
{
    StickCalibration sanitized(StickCalibration cal)
    {
        if (!std::isfinite(cal.innerDeadzone)) cal.innerDeadzone = 0.0f;
        if (!std::isfinite(cal.outerDeadzone)) cal.outerDeadzone = 1.0f;
        if (!std::isfinite(cal.exponent)) cal.exponent = 1.0f;
        cal.innerDeadzone = std::clamp(cal.innerDeadzone, 0.0f, 0.9f);
        cal.outerDeadzone = std::clamp(cal.outerDeadzone, cal.innerDeadzone + 0.05f, 1.0f);
        cal.exponent = std::clamp(cal.exponent, 0.1f, 8.0f);
        return cal;
    }

    TriggerCalibration sanitized(TriggerCalibration cal)
    {
        if (!std::isfinite(cal.deadzone)) cal.deadzone = 0.0f;
        if (!std::isfinite(cal.digitalThreshold)) cal.digitalThreshold = 0.5f;
        cal.deadzone = std::clamp(cal.deadzone, 0.0f, 0.9f);
        cal.digitalThreshold = std::clamp(cal.digitalThreshold, 0.01f, 1.0f);
        return cal;
    }

    Vec2 applyStick(const StickCalibration &rawCal, float x, float y)
    {
        const StickCalibration cal = sanitized(rawCal);
        x = std::clamp(std::isfinite(x) ? x : 0.0f, -1.0f, 1.0f);
        y = std::clamp(std::isfinite(y) ? y : 0.0f, -1.0f, 1.0f);
        const float mag = std::sqrt(x * x + y * y);
        Vec2 out;
        if (mag > cal.innerDeadzone)
        {
            float t = (mag - cal.innerDeadzone) / (cal.outerDeadzone - cal.innerDeadzone);
            t = std::clamp(t, 0.0f, 1.0f);
            if (cal.curve == ResponseCurve::Exponent)
                t = std::pow(t, cal.exponent);
            out.x = x / mag * t;
            out.y = y / mag * t;
        }
        if (cal.invertX) out.x = -out.x;
        if (cal.invertY) out.y = -out.y;
        return out;
    }

    float applyTrigger(const TriggerCalibration &rawCal, float value)
    {
        const TriggerCalibration cal = sanitized(rawCal);
        value = std::clamp(std::isfinite(value) ? value : 0.0f, 0.0f, 1.0f);
        if (value <= cal.deadzone)
            return 0.0f;
        return std::clamp((value - cal.deadzone) / (1.0f - cal.deadzone), 0.0f, 1.0f);
    }

    uint8_t axisToByte(float v)
    {
        v = std::clamp(std::isfinite(v) ? v : 0.0f, -1.0f, 1.0f);
        const float scaled = v >= 0.0f ? 128.0f + v * 127.0f : 128.0f + v * 128.0f;
        return static_cast<uint8_t>(std::lround(scaled));
    }

    float normalizeStickAxis(int16_t raw)
    {
        return raw >= 0 ? static_cast<float>(raw) / 32767.0f : static_cast<float>(raw) / 32768.0f;
    }

    float normalizeTriggerAxis(int16_t raw)
    {
        return raw <= 0 ? 0.0f : static_cast<float>(raw) / 32767.0f;
    }
}
