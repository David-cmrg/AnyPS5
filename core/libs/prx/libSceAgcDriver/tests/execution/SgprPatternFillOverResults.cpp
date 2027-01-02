#include "prx/libSceAgcDriver/Execution/include/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "VulkanTestDevice.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;

using Texel = std::array<float, 4>;

constexpr std::uint32_t Side = 128;
constexpr std::uint32_t Threads = 32;
constexpr std::uint32_t KernelThreads = 64;
constexpr std::uint32_t Format8888Unorm = 56;
constexpr std::uint32_t TileRenderTarget64KB = 0x1b;
constexpr std::uint32_t Type2D = 9;
constexpr std::size_t SurfaceBytes = 65536;
constexpr std::size_t KeysOffset = SurfaceBytes;
constexpr std::size_t OutputOffset = 2 * SurfaceBytes;
constexpr std::size_t BlockBytes = 3 * SurfaceBytes;
constexpr std::uint32_t KeyDwords = 1024;
constexpr std::uint8_t UncompressedKey = 0xff;
constexpr Texel Stored{1.0f, 1.0f, 1.0f, 1.0f};

alignas(256) constexpr std::array<std::uint32_t, 23> FillCode{
    0xbfa00001u, 0xd7460004u, 0x04010c09u, 0x7e000204u, 0x7e020205u, 0x7e040206u, 0x7e060207u, 0x7da80808u,
    0xbf88000du, 0x360a0883u, 0xbe84047eu, 0xbe86047eu, 0x7e100505u, 0x7da40a08u, 0xbefc0308u, 0x7e0c8700u,
    0x8a867e06u, 0xbefe0406u, 0xbf85fff9u, 0xbefe0404u, 0xe0102000u, 0x80000604u, 0xbf810000u,
};
alignas(256) constexpr std::array<std::uint32_t, 8> StoreCode{
    0x7e020280u, 0x7e0402f2u, 0x7e0602f2u, 0x7e0802f2u, 0x7e0a02f2u, 0xf0201f08u, 0x00010200u, 0xbf810000u,
};
alignas(256) constexpr std::array<std::uint32_t, 14> ReadCode{
    0x7e020280u, 0x7e040280u, 0xf0041f08u, 0x00010300u, 0x340e0084u, 0xe0701000u, 0x80000307u, 0xe0701004u,
    0x80000407u, 0xe0701008u, 0x80000507u, 0xe070100cu, 0x80000607u, 0xbf810000u,
};

std::uint64_t AddressOf(const void* data) {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(data));
}

class GuestBlock {
public:
    GuestBlock() {
#ifdef _WIN32
        block = static_cast<std::uint8_t*>(GuestArena::GuestArenaAllocate_nid_postfix(BlockBytes, 65536));
        if (block != nullptr) GuestArena::GuestArenaCommit_nid_postfix(block, BlockBytes, PAGE_READWRITE, BlockBytes);
#else
        constexpr std::uintptr_t alignment = 65536;
        void* mapped = mmap(nullptr, BlockBytes + alignment, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapped != MAP_FAILED) {
            const auto begin = reinterpret_cast<std::uintptr_t>(mapped);
            const auto aligned = (begin + alignment - 1) & ~(alignment - 1);
            if (aligned != begin) munmap(mapped, aligned - begin);
            if (aligned + BlockBytes != begin + BlockBytes + alignment) munmap(reinterpret_cast<void*>(aligned + BlockBytes), begin + alignment - aligned);
            block = reinterpret_cast<std::uint8_t*>(aligned);
            GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(block, BlockBytes);
        }
#endif
        Require(block != nullptr, "cannot allocate a guest block");
        std::memset(block, 0, BlockBytes);
        GuestAllocations::Mutation().Add(block, BlockBytes, true, true, true);
        AgcDriver::GuestMemory::CollectWritesUncached(AddressOf(block), BlockBytes);
    }

    ~GuestBlock() {
        GuestAllocations::Mutation().Remove(block);
#ifdef _WIN32
        GuestArena::GuestArenaReset_nid_postfix(block, BlockBytes);
        GuestArena::GuestArenaRelease_nid_postfix(block, BlockBytes);
#else
        munmap(block, BlockBytes);
        GuestWriteWatch::GuestWriteWatchUnregister_nid_postfix(block, BlockBytes);
#endif
    }

    GuestBlock(const GuestBlock&) = delete;
    GuestBlock& operator=(const GuestBlock&) = delete;

    std::uint8_t* Data() { return block; }

private:
    std::uint8_t* block = nullptr;
};

std::array<std::uint32_t, 4> BufferDescriptor(const void* data, std::uint32_t stride, std::uint32_t records, std::uint32_t format) {
    const auto address = AddressOf(data);
    return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu) | (stride << 16u), records, format};
}

std::array<std::uint32_t, 8> TextureDescriptor(GuestBlock& block) {
    const auto address = AddressOf(block.Data());
    const auto meta = AddressOf(block.Data() + KeysOffset) >> 8u;
    return {
        static_cast<std::uint32_t>(address >> 8u),
        static_cast<std::uint32_t>((address >> 40u) & 0xffu) | (Format8888Unorm << 20u) | (((Side - 1u) & 3u) << 30u),
        ((Side - 1u) >> 2u) | ((Side - 1u) << 14u),
        0xfacu | (TileRenderTarget64KB << 20u) | (Type2D << 28u),
        0u,
        0u,
        (1u << 20u) | (1u << 21u) | (1u << 22u) | (static_cast<std::uint32_t>(meta & 0xffu) << 24u),
        static_cast<std::uint32_t>(meta >> 8u),
    };
}

using Commands = std::vector<std::uint32_t>;

void Dispatch(Commands& words, std::span<const std::uint32_t> code, const std::vector<std::uint32_t>& data, std::uint32_t groups, std::uint32_t threads) {
    const auto registers = [&](std::uint32_t first, std::span<const std::uint32_t> values) {
        words.push_back(0xc0007600u | (static_cast<std::uint32_t>(values.size()) << 16u));
        words.push_back(first);
        words.insert(words.end(), values.begin(), values.end());
    };
    const std::array<std::uint32_t, 3> shape{threads, 1, 1};
    registers(0x207, shape);
    const auto address = AddressOf(code.data());
    const std::array<std::uint32_t, 2> program{static_cast<std::uint32_t>(address >> 8u), static_cast<std::uint32_t>(address >> 40u)};
    registers(0x20c, program);
    const std::array<std::uint32_t, 1> resource{(static_cast<std::uint32_t>(data.size()) << 1u) | (1u << 7u)};
    registers(0x213, resource);
    registers(0x240, data);
    words.insert(words.end(), {0xc0031500u, groups, 1, 1, 0x41u});
}

void StoreRow(GuestBlock& block, Commands& words) {
    std::vector<std::uint32_t> data(4, 0u);
    const auto texture = TextureDescriptor(block);
    data.insert(data.end(), texture.begin(), texture.end());
    Dispatch(words, StoreCode, data, 1, Threads);
}

void FillKeys(GuestBlock& block, Commands& words, std::uint8_t key) {
    const auto keys = BufferDescriptor(block.Data() + KeysOffset, sizeof(std::uint32_t), KeyDwords, 0x00014004u);
    std::vector<std::uint32_t> data(keys.begin(), keys.end());
    data.insert(data.end(), 4, key * 0x01010101u);
    data.push_back(KeyDwords);
    Dispatch(words, FillCode, data, KeyDwords / KernelThreads, KernelThreads);
}

Texel SubmitAndReadRow(GuestBlock& block, Commands words) {
    const auto* const row = block.Data() + OutputOffset;
    std::array<Texel, Threads> texels{};
    const auto output = BufferDescriptor(row, 0u, sizeof(texels), 0x31016facu);
    std::vector<std::uint32_t> data(output.begin(), output.end());
    const auto texture = TextureDescriptor(block);
    data.insert(data.end(), texture.begin(), texture.end());
    Dispatch(words, ReadCode, data, 1, Threads);
    Packet packet{words.data(), static_cast<std::uint32_t>(words.size()), 0, {}};
    AgcDriver::Submit(&packet, 0);
    AgcDriverWaitIdle_nid_postfix();
    AgcDriver::GuestMemory::FlushGpuWrites(AddressOf(row), sizeof(texels));
    std::memcpy(texels.data(), row, sizeof(texels));
    for (const auto& texel : texels) Require(texel == texels[0], "the texels of one row read different values");
    return texels[0];
}

std::string Describe(const Texel& texel) {
    std::string text;
    for (const float value : texel) text += (text.empty() ? "" : ",") + std::to_string(value);
    return text;
}

void Run() {
    GuestBlock block;
    struct Clear {
        std::uint8_t key;
        Texel color;
    };
    constexpr std::array<Clear, 4> clears{{
        {0x00, {0.0f, 0.0f, 0.0f, 0.0f}},
        {0x40, {0.0f, 0.0f, 0.0f, 1.0f}},
        {0x80, {1.0f, 1.0f, 1.0f, 0.0f}},
        {UncompressedKey, Stored},
    }};
    std::string wrong;
    const auto expect = [&](const Commands& words, const std::string& what, const Texel& expected) {
        const auto read = SubmitAndReadRow(block, words);
        if (read != expected) wrong += (wrong.empty() ? "" : "; ") + what + " reads " + Describe(read) + ", expected " + Describe(expected);
    };
    for (const auto& clear : clears) {
        const auto name = "a key fill with " + std::to_string(clear.key);
        Commands stored;
        FillKeys(block, stored, UncompressedKey);
        StoreRow(block, stored);
        expect(stored, "a row stored before " + name, Stored);
        auto cleared = stored;
        FillKeys(block, cleared, clear.key);
        expect(cleared, "a row behind " + name, clear.color);
        auto rewritten = cleared;
        StoreRow(block, rewritten);
        expect(rewritten, "a row stored after " + name, Stored);
    }
    Require(wrong.empty(), wrong);
}

}

int main() {
#ifdef _WIN32
    _putenv_s("APS5_NO_HOST_IMPORT", "1");
#else
    setenv("APS5_NO_HOST_IMPORT", "1", 1);
#endif
    try {
        {
            const auto device = OpenVulkanTestDevice();
            if (!device) return VulkanTestSkipped;
        }
        Run();
        AgcDriverShutdown_nid_postfix();
        std::puts("SGPR pattern fill over results tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        AgcDriverShutdown_nid_postfix();
        return 1;
    }
}
