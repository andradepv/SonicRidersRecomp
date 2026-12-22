// Stick / trigger calibration math (pure, no SDL).
#pragma once

#include <cstdint>

namespace sr::input
{
    enum class ResponseCurve : uint8_t
    {
        Linear,
        Exponent, // output = t^exponent, t = normalised distance past the inner deadzone
    };

    struct StickCalibration
    {
        float innerDeadzone = 0.15f; // radial; magnitudes <= this read as centred
        float outerDeadzone = 0.95f; // radial; magnitudes >= this read as full deflection
        ResponseCurve curve = ResponseCurve::Linear;
        float exponent = 2.0f;       // used when curve == Exponent (clamped to 0.1..8)
        bool invertX = false;
        bool invertY = false;
    };

    struct TriggerCalibration
    {
        float deadzone = 0.05f;         // raw values <= this read as 0
        float digitalThreshold = 0.30f; // calibrated value at which the digital L2/R2 bit is set
    };

    struct Vec2
    {
        float x = 0.0f;
        float y = 0.0f;
    };

    // Radial inner/outer deadzone + response curve + inversion. Input and output in [-1, 1]
    // (SDL convention: +Y is down, same as the PS2). Direction is preserved.
    Vec2 applyStick(const StickCalibration &cal, float x, float y);

    // Trigger 0..1 -> 0..1 after deadzone rescale.
    float applyTrigger(const TriggerCalibration &cal, float value);

    // -1 -> 0x00, 0 -> 0x80, +1 -> 0xFF (exact centre, full range on both sides).
    uint8_t axisToByte(float v);

    // Raw SDL axis values -> normalised floats.
    float normalizeStickAxis(int16_t raw);   // -32768..32767 -> -1..1
    float normalizeTriggerAxis(int16_t raw); // 0..32767 -> 0..1 (negatives clamp to 0)

    // Clamps user-supplied values into a usable range (inner < outer etc.).
    StickCalibration sanitized(StickCalibration cal);
    TriggerCalibration sanitized(TriggerCalibration cal);
}
