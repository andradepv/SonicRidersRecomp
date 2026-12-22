#include "input/rumble.h"

#include <algorithm>
#include <cmath>

namespace sr::input
{
    MotorCommand decodeActDirect(const uint8_t act[6], const ActuatorAlign &align)
    {
        MotorCommand cmd;
        if (!act)
            return cmd;
        for (size_t i = 0; i < align.size(); ++i)
        {
            if (align[i] == 0x00)
                cmd.small = cmd.small || (act[i] & 0x01u) != 0;
            else if (align[i] == 0x01)
                cmd.large = std::max(cmd.large, act[i]);
        }
        return cmd;
    }

    RumbleOutput translateRumble(const MotorCommand &cmd, const RumbleSettings &settings)
    {
        RumbleOutput out;
        if (!settings.enabled)
            return out;
        const float k = std::clamp(std::isfinite(settings.intensity) ? settings.intensity : 0.0f, 0.0f, 1.0f);
        out.low = static_cast<uint16_t>(std::lround(static_cast<float>(cmd.large) * 257.0f * k));
        out.high = cmd.small ? static_cast<uint16_t>(std::lround(65535.0f * k)) : uint16_t{0};
        return out;
    }
}
