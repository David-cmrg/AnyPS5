#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ShaderResources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Texture.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using AgcDriver::Graphics::StorageTexture;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 32;
constexpr std::uint32_t Side = 128;
constexpr std::uint32_t WideSide = 256;
constexpr std::uint32_t Format32Float = 22;
constexpr std::uint32_t TileR64KBX = 0x1b;
constexpr std::uint32_t Type2D = 9;
constexpr std::uint32_t ClampEdge = 2;
constexpr std::size_t BlockBytes = 2u << 20u;

alignas(256) constexpr std::array<std::uint32_t, 5> StoreCode{
    0x7e020280, 0x7e04020c, 0xf0201108, 0x00010200, 0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 12> SampleCode{
    0x1614008c, 0xe03c1000, 0x8000010a, 0xbf8c3f70, 0xf09c0f08, 0x00820402, 0xbf8c3f70,
    0x34160084, 0xe0781000, 0x8001040b, 0xbf810000, 0xbf810000,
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

std::array<std::uint32_t, 8> TextureDescriptor(const std::uint8_t* texels, std::uint32_t width) {
    const auto address = AddressOf(texels);
    return {
        static_cast<std::uint32_t>(address >> 8u),
        static_cast<std::uint32_t>((address >> 40u) & 0xffu) | (Format32Float << 20u) | (((width - 1u) & 3u) << 30u),
        ((width - 1u) >> 2u) | ((Side - 1u) << 14u),
        0xfacu | (TileR64KBX << 20u) | (Type2D << 28u),
        0u,
        0u,
        0u,
        0u,
    };
}

std::array<std::uint32_t, 4> BufferDescriptor(const void* data, std::uint32_t bytes) {
    const auto address = AddressOf(data);
    return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu), bytes, 0x31016facu};
}

ShaderRecompiler::RecompileResult Compile(const AgcDriver::VulkanDevice& device, std::span<const std::uint32_t> code, std::span<const std::uint32_t> userData) {
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}}};
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0u, {false, false, false}, false, 1};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}},
        {32, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 128}
    };
    request.useCache = false;
    return ShaderRecompiler::Recompile(request);
}

void Store(AgcDriver::VulkanDevice& device, const std::uint8_t* texels, std::uint32_t width, float value) {
    std::vector<std::uint32_t> userData(16, 0u);
    const auto texture = TextureDescriptor(texels, width);
    std::copy(texture.begin(), texture.end(), userData.begin() + 4);
    userData[12] = std::bit_cast<std::uint32_t>(value);
    const auto result = Compile(device, StoreCode, userData);
    device.Dispatch(result, 1, 1, 1, {}, reinterpret_cast<std::uintptr_t>(StoreCode.data()));
    device.WaitIdle();
}

std::vector<std::uint32_t> SampleUserData(const std::uint8_t* texels, std::uint32_t width, std::uint8_t* buffers, std::uint32_t output) {
    std::vector<std::uint32_t> userData(24, 0u);
    const auto input = BufferDescriptor(buffers, Threads * 12u);
    const auto written = BufferDescriptor(buffers + output, Threads * 16u);
    const auto texture = TextureDescriptor(texels, width);
    const std::array<std::uint32_t, 4> sampler{ClampEdge | (ClampEdge << 3u) | (ClampEdge << 6u), 0u, 0u, 0u};
    std::copy(input.begin(), input.end(), userData.begin());
    std::copy(written.begin(), written.end(), userData.begin() + 4);
    std::copy(texture.begin(), texture.end(), userData.begin() + 8);
    std::copy(sampler.begin(), sampler.end(), userData.begin() + 16);
    return userData;
}

float Sample(AgcDriver::VulkanDevice& device, const ShaderRecompiler::RecompileResult& program, const std::uint8_t* buffers, std::uint32_t output) {
    device.Dispatch(program, 1, 1, 1, {}, reinterpret_cast<std::uintptr_t>(SampleCode.data()));
    device.WaitIdle();
    float value = 0.0f;
    std::memcpy(&value, buffers + output, sizeof(value));
    return value;
}

void RequireSampled(float sampled, float stored, const std::string& what) {
    Require(sampled == stored, what + " reads " + std::to_string(sampled) + " where " + std::to_string(stored) + " was stored last");
}

void Run(AgcDriver::VulkanDevice& device, bool watched) {
    GuestBlock block;
    GuestBlock buffers;
    auto* texels = block.Data();
    const auto surface = AddressOf(texels);
    const auto bytesOf = [&](std::uint32_t width) { return static_cast<std::size_t>(AgcDriver::Graphics::DescribeSurface(AgcDriver::Graphics::DecodeTextureResource(TextureDescriptor(texels, width))).guestBytes); };
    const auto wideBytes = bytesOf(WideSide);
    const auto smallBytes = bytesOf(Side);
    Require(smallBytes == 65536u && wideBytes == 131072u, "the surfaces do not cover one and two 64 KiB blocks");
    std::lock_guard gpu(AgcDriver::GuestMemory::GpuMutex());
    constexpr std::uint32_t Output = 4096;
    const auto program = [&](std::uint32_t width, std::uint32_t slot) { return Compile(device, SampleCode, SampleUserData(texels, width, buffers.Data(), Output * slot)); };
    const auto small = program(Side, 1);
    const auto wide = program(WideSide, 2);
    float value = 0.0f;
    const auto storeBoth = [&] {
        Store(device, texels, WideSide, value += 1.0f);
        const auto image = StorageTexture::FindPending(surface, wideBytes);
        Require(image != nullptr, "the store into the wide image did not stay pending");
        RequireSampled(Sample(device, small, buffers.Data(), Output), value, "the smaller image");
        Require(!image->PendingOverlapsRange(surface, smallBytes) && image->PendingOverlapsRange(surface + smallBytes, smallBytes), "the wide image does not hold the results of its second block alone");
        RequireSampled(Sample(device, wide, buffers.Data(), Output * 2u), value, "the wide image");
        Store(device, texels, Side, value += 1.0f);
        Require(StorageTexture::FindPending(surface, wideBytes) == image && AgcDriver::Graphics::PendingStorageOverlaps(surface, smallBytes, image.get()), "the store into the smaller image did not stay pending beside the wide image");
    };
    std::string wrong;
    const auto check = [&](const auto& step) {
        try {
            step();
        } catch (const std::exception& error) {
            wrong += (wrong.empty() ? "" : "; ") + std::string(error.what());
        }
    };
    if (watched) {
        Store(device, texels, WideSide, value += 1.0f);
        Store(device, texels, Side, value += 1.0f);
        for (std::uint32_t use = 0; use < 2; ++use) RequireSampled(Sample(device, wide, buffers.Data(), Output * 2u), value, "the wide image");
        Store(device, texels, Side, value += 1.0f);
        check([&] { RequireSampled(Sample(device, wide, buffers.Data(), Output * 2u), value, "a repeated dispatch over the wide image"); });
    }
    for (std::uint32_t round = 0; round < 2 && !watched; ++round) {
        storeBoth();
        check([&] { RequireSampled(Sample(device, wide, buffers.Data(), Output * 2u), value, "a repeated dispatch over the wide image"); });
        storeBoth();
        const auto fresh = program(WideSide, 3u + round);
        check([&] { RequireSampled(Sample(device, fresh, buffers.Data(), Output * (3u + round)), value, "a new dispatch over the wide image"); });
    }
    StorageTexture::FlushPending(surface, wideBytes, nullptr, "test");
    device.WaitIdle();
    AgcDriver::Graphics::ClearCachedTextures(device.Device());
    Require(wrong.empty(), wrong);
}

}

int main(int argc, char** argv) {
    const bool watched = argc > 1 && std::string(argv[1]) == "watched";
#ifdef _WIN32
    _putenv_s(watched ? "APS5_WRITE_WATCH_IMPORTS" : "APS5_NO_HOST_IMPORT", watched ? "watch" : "1");
#else
    setenv(watched ? "APS5_WRITE_WATCH_IMPORTS" : "APS5_NO_HOST_IMPORT", watched ? "watch" : "1", 1);
#endif
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        Run(*device, watched);
        std::puts("view other pending results tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
