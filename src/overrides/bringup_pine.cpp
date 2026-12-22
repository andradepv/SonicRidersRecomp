// Bring-up debug server speaking the memory subset of PCSX2's PINE protocol, so the same tool
// (tools/pine.py) can read guest RAM from this build and from PCSX2 (the external oracle).
// Enabled with SR_PINE=<port>; listens on 127.0.0.1 only.
//
// Request:  u32 total size, then commands { u8 op, args }. Reply: u32 total size, u8 status, values.
//   0..3 = read 8/16/32/64 (u32 addr), 4..7 = write 8/16/32/64 (u32 addr, value)
//   0xE0 = read block (u32 addr, u32 length): extension, not in PCSX2.

#include "core/log.h"
#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"

#include <cstdlib>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace sr::bringup
{
    namespace
    {
        constexpr uint32_t kRamSize = 0x02000000u;

        bool recvAll(SOCKET s, void *out, int size)
        {
            char *p = static_cast<char *>(out);
            while (size > 0)
            {
                const int n = recv(s, p, size, 0);
                if (n <= 0) return false;
                p += n;
                size -= n;
            }
            return true;
        }

        bool sendAll(SOCKET s, const void *data, int size)
        {
            const char *p = static_cast<const char *>(data);
            while (size > 0)
            {
                const int n = send(s, p, size, 0);
                if (n <= 0) return false;
                p += n;
                size -= n;
            }
            return true;
        }

        bool handle(uint8_t *ram, const std::vector<uint8_t> &req, std::vector<uint8_t> &reply)
        {
            size_t i = 0;
            auto u32 = [&](uint32_t &v)
            {
                if (i + 4 > req.size()) return false;
                std::memcpy(&v, req.data() + i, 4);
                i += 4;
                return true;
            };
            while (i < req.size())
            {
                const uint8_t op = req[i++];
                uint32_t addr = 0;
                if (!u32(addr)) return false;
                addr &= 0x1FFFFFFFu;
                if (op <= 3u)
                {
                    const uint32_t n = 1u << op;
                    if (addr > kRamSize - n) return false;
                    reply.insert(reply.end(), ram + addr, ram + addr + n);
                }
                else if (op <= 7u)
                {
                    const uint32_t n = 1u << (op - 4u);
                    if (addr > kRamSize - n || i + n > req.size()) return false;
                    std::memcpy(ram + addr, req.data() + i, n);
                    i += n;
                }
                else if (op == 0xE0u)
                {
                    uint32_t len = 0;
                    if (!u32(len) || len > kRamSize || addr > kRamSize - len) return false;
                    reply.insert(reply.end(), ram + addr, ram + addr + len);
                }
                else
                    return false;
            }
            return true;
        }

        void serve(uint8_t *ram, uint16_t port)
        {
            WSADATA wsa{};
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
            const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in local{};
            local.sin_family = AF_INET;
            local.sin_port = htons(port);
            local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<sockaddr *>(&local), sizeof(local)) != 0 ||
                listen(listener, 1) != 0)
            {
                sr::log::warn("[pine] cannot listen on 127.0.0.1:" + std::to_string(port));
                return;
            }
            sr::log::info("[pine] debug server on 127.0.0.1:" + std::to_string(port));
            for (;;)
            {
                const SOCKET client = accept(listener, nullptr, nullptr);
                if (client == INVALID_SOCKET) continue;
                uint32_t size = 0;
                while (recvAll(client, &size, 4) && size >= 4u && size <= 0x1000000u)
                {
                    std::vector<uint8_t> req(size - 4u);
                    if (!recvAll(client, req.data(), static_cast<int>(req.size()))) break;
                    std::vector<uint8_t> reply(5u, 0u);
                    if (!handle(ram, req, reply)) reply.assign(5u, 0xFFu);
                    const uint32_t total = static_cast<uint32_t>(reply.size());
                    std::memcpy(reply.data(), &total, 4);
                    if (!sendAll(client, reply.data(), static_cast<int>(reply.size()))) break;
                }
                closesocket(client);
            }
        }
    }

    void startPineIfRequested(PS2Runtime &rt)
    {
        const char *v = std::getenv("SR_PINE");
        const int port = v ? std::atoi(v) : 0;
        if (port <= 0 || port > 65535) return;
        uint8_t *ram = rt.memory().getRDRAM();
        std::thread(serve, ram, static_cast<uint16_t>(port)).detach();
    }
}
#else
namespace sr::bringup
{
    void startPineIfRequested(PS2Runtime &) {}
}
#endif
