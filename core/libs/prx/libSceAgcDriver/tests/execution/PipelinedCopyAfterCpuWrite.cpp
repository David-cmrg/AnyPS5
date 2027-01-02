#include "prx/libSceAgcDriver/Execution/include/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GuestTextureResource.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Texture.hpp"
#include "prx/libSceAgcDriver/Graphics/include/TextureTiling.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/Shutdown.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr std::uint32_t Threads = 8;
constexpr std::uint32_t Side = 256;
constexpr std::uint32_t Format32UInt = 20;
constexpr std::uint32_t TileR64KBX = 0x1b;
constexpr std::uint32_t Type2D = 9;
constexpr std::size_t SurfaceBytes = 0x40000;
constexpr std::size_t PageBytes = 0x1000;
constexpr std::size_t Alignment = 0x10000;

alignas(256) constexpr std::array<std::uint32_t, 7> StoreCode{
    0x7e040300, 0x7e060280, 0x7e0202ff, 0x12345678u, 0xf0200108, 0x00020102, 0xbf810000,
};

void check(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error("pipelined copy after a CPU write:" + what);
}

std::uint64_t AddressOf(const void* data) {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(data));
}

std::array<std::uint32_t, 8> TextureDescriptor(const std::uint8_t* texels) {
    const auto address = AddressOf(texels);
    return {
        static_cast<std::uint32_t>(address >> 8u),
        static_cast<std::uint32_t>((address >> 40u) & 0xffu) | (Format32UInt << 20u) | (((Side - 1u) & 3u) << 30u),
        ((Side - 1u) >> 2u) | ((Side - 1u) << 14u),
        0xfacu | (TileR64KBX << 20u) | (Type2D << 28u),
        0u,
        0u,
        0u,
        0u,
    };
}

void Run(std::vector<std::uint32_t> words) {
    Packet packet{words.data(), static_cast<std::uint32_t>(words.size()), 0, {}};
    check(sceAgcDriverSubmitDcb(&packet) == 0, " submission failed");
    AgcDriverWaitIdle_nid_postfix();
}

void Store(const std::uint8_t* texels) {
    const auto code = AddressOf(StoreCode.data());
    std::array<std::uint32_t, 16> userData{};
    const auto texture = TextureDescriptor(texels);
    std::copy(texture.begin(), texture.end(), userData.begin() + 8);
    std::vector<std::uint32_t> words{
        0xc0027600u, 0x20cu, static_cast<std::uint32_t>(code >> 8u), static_cast<std::uint32_t>(code >> 40u),
        0xc0037600u, 0x207u, Threads, 1u, 1u,
        0xc0017600u, 0x213u, static_cast<std::uint32_t>(userData.size()) << 1u,
        0xc0007600u | (static_cast<std::uint32_t>(userData.size()) << 16u), 0x240u,
    };
    words.insert(words.end(), userData.begin(), userData.end());
    words.insert(words.end(), {0xc0031500u, 1u, 1u, 1u, 0x8041u});
    Run(std::move(words));
}

void Copy(const std::uint8_t* destination, const std::uint8_t* source, std::size_t bytes) {
    const auto to = AddressOf(destination);
    const auto from = AddressOf(source);
    Run({0xc0055000u, 0u, static_cast<std::uint32_t>(from), static_cast<std::uint32_t>(from >> 32u), static_cast<std::uint32_t>(to), static_cast<std::uint32_t>(to >> 32u), static_cast<std::uint32_t>(bytes)});
}

std::size_t Others(const std::uint8_t* address, std::size_t bytes, std::byte value) {
    std::vector<std::byte> seen(bytes);
    AgcDriver::GuestMemory::Read(AddressOf(address), seen);
    return bytes - static_cast<std::size_t>(std::count(seen.begin(), seen.end(), value));
}

}

int main() {
#ifdef _WIN32
    _putenv_s("APS5_WRITE_WATCH_IMPORTS", "watch");
    _putenv_s("APS5_PIPELINE_DISPATCH", "1");
#else
    setenv("APS5_WRITE_WATCH_IMPORTS", "watch", 1);
    setenv("APS5_PIPELINE_DISPATCH", "1", 1);
#endif
    try {
        if (!OpenVulkanTestDevice()) return VulkanTestSkipped;
        static std::vector<std::uint8_t> storage(2 * SurfaceBytes + Alignment);
        auto* source = reinterpret_cast<std::uint8_t*>((reinterpret_cast<std::uintptr_t>(storage.data()) + Alignment - 1) & ~(std::uintptr_t{Alignment} - 1));
        auto* destination = source + SurfaceBytes;
        std::memset(source, 0x31, SurfaceBytes);
        std::memset(destination, 0xa5, SurfaceBytes);
        GuestAllocations::Mutation().Add(source, 2 * SurfaceBytes, true, true, true);
        const auto surfaceBytes = AgcDriver::Graphics::DescribeSurface(AgcDriver::Graphics::DecodeTextureResource(TextureDescriptor(source))).guestBytes;
        check(surfaceBytes == SurfaceBytes, " the 256x256 32-bit surface must cover exactly its 256 KiB block");

        std::string wrong;
        for (std::uint32_t round = 0; round < 3; ++round) {
            const auto value = static_cast<std::uint8_t>(0x72u + round);
            const auto page = (3u + 20u * round) * PageBytes;
            if (round != 2) Store(source);
            std::memset(source + page, value, PageBytes);
            Copy(destination, source, SurfaceBytes);
            const auto stale = Others(destination + page, PageBytes, static_cast<std::byte>(value));
            if (stale != 0) wrong += " round " + std::to_string(round) + " copied " + std::to_string(stale) + " of " + std::to_string(PageBytes) + " bytes from before the CPU write;";
        }
        check(wrong.empty(), wrong);

        LibcRunShutdown_nid_postfix();
        std::puts("pipelined copy after a CPU write tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        try { LibcRunShutdown_nid_postfix(); } catch (...) {}
        return 1;
    }
}
