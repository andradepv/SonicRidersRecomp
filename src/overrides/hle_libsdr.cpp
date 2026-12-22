// HLE for libsdr's sceSdTransToIOP (SLUS_213.31 @ 0x0010FFB0).
//
// The analyzer binds this address to the runtime's sceSdTransToIOP, which is an
// unimplemented TODO and aborts the program. The guest routine (disassembled from the
// user's ELF) is trivial:
//
//   int sceSdTransToIOP(void *buff, u_int sendAddr, u_int size, u_int isBlock)
//     if (!isBlock) return -1;
//     static SifDmaTransfer_t t @ 0x0047E280 = { buff, sendAddr, size, 0 };
//     id = sceSifSetDma(&t, 1);           // 0x001028A0
//     if (!id) return -1;
//     if (isBlock == 1) while (sceSifDmaStat(id) >= 0) {}   // 0x00102880
//     return 0;
//
// We do the same through the runtime's SIF DMA HLE (which copies into IOP memory), so
// the semantics stay those of the game's own code.

#include "ps2_runtime.h"
#include "ps2_stubs.h"

#include <cstring>

namespace sr::hle
{
    namespace
    {
        constexpr uint32_t kTransToIop = 0x0010FFB0u;
        constexpr uint32_t kDmaDescriptor = 0x0047E280u; // the routine's static SifDmaTransfer_t

        void write32(uint8_t *rdram, uint32_t addr, uint32_t value)
        {
            std::memcpy(rdram + (addr & 0x01FFFFFFu), &value, 4);
        }

        void sceSdTransToIOP(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            ctx->pc = getRegU32(ctx, 31); // return to caller, like the generated stubs
            const uint32_t buff = getRegU32(ctx, 4);
            const uint32_t sendAddr = getRegU32(ctx, 5);
            const uint32_t size = getRegU32(ctx, 6);
            const uint32_t isBlock = getRegU32(ctx, 7);

            if (isBlock == 0)
            {
                setReturnS32(ctx, -1);
                return;
            }

            write32(rdram, kDmaDescriptor + 0, buff);
            write32(rdram, kDmaDescriptor + 4, sendAddr);
            write32(rdram, kDmaDescriptor + 8, size);
            write32(rdram, kDmaDescriptor + 12, 0);

            // sceSifSetDma(&t, 1). The HLE copies synchronously, so the transfer is already
            // complete when it returns and no sceSifDmaStat polling is needed.
            const __m128i savedA0 = ctx->r[4], savedA1 = ctx->r[5];
            ctx->r[4] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(kDmaDescriptor)));
            ctx->r[5] = _mm_set_epi64x(0, 1);
            ps2_stubs::sceSifSetDma(rdram, ctx, rt);
            const uint32_t id = getRegU32(ctx, 2);
            ctx->r[4] = savedA0;
            ctx->r[5] = savedA1;

            setReturnS32(ctx, id != 0 ? 0 : -1);
        }
    }

    void installLibsdrHle(PS2Runtime &rt)
    {
        rt.replaceFunction(kTransToIop, &sceSdTransToIOP);
    }
}
