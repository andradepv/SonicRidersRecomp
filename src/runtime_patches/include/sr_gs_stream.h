// GS command stream recording (SR_GS_RECORD) and its replay (tests/gs_replay): lets the rasteriser be
// timed and compared bit for bit outside the game. Recordings hold game data: never commit them.
#pragma once
#include "runtime/gs/gs_types.h"
#include <cstdint>
#include <cstdio>

namespace SrGsStream
{
    constexpr uint32_t kMagic = 0x31534753u; // "SGS1", followed by 4 MB of VRAM
    struct Submit { GSPrimitiveBatch batch; };
    struct Clut { GSTex0Reg tex0; GSTexClutReg texclut; };
    struct Clear { GSContext context; uint32_t rgba; };
    // One tag byte, then the struct for that tag ('U' = uint32 size + bytes, 'F' and 'V' have none/6 words).
    enum : uint8_t { kSubmit = 'S', kClut = 'C', kTransfer = 'T', kUpload = 'U', kTexFlush = 'F', kClear = 'L', kWrite = 'W', kFrame = 'V' };
}
