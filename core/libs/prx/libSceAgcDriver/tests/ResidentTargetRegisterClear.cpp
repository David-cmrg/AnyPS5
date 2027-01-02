#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ColorTargetLayout.hpp"
#include "prx/libSceAgcDriver/Graphics/include/DccMetadata.hpp"
#include "prx/libSceAgcDriver/Graphics/include/RuntimeSwitches.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Texture.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "Cover_vert_spv.h"
#include "Cover_frag_spv.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace AgcDriver::Graphics;

constexpr int VulkanTestSkipped = 77;
constexpr std::uint32_t Width = 61;
constexpr std::uint32_t Height = 13;
constexpr std::uint8_t RegisterClearKey = 0x20;
constexpr std::uint32_t Stale = 0x5a5a5a5au;

constexpr std::size_t SurfaceBytes = 65536;
constexpr std::size_t PackedCount = 7;
constexpr std::uint32_t ChainExtent = 256;
constexpr std::size_t ChainSurfaces = 6;
constexpr std::uint32_t TiledAttrib3 = 0x4dc6c000u;
constexpr std::uint32_t DccEnable = 0x10000000u;
constexpr std::size_t SurfaceCount = PackedCount + 2 * ChainSurfaces;
alignas(4096) std::array<std::byte, (SurfaceCount + 1) * SurfaceBytes> SurfaceStorage{};
std::byte* const Surfaces = reinterpret_cast<std::byte*>((reinterpret_cast<std::uintptr_t>(SurfaceStorage.data()) + SurfaceBytes - 1u) & ~std::uintptr_t{SurfaceBytes - 1u});
const std::span<std::byte, SurfaceBytes> Surface{Surfaces, SurfaceBytes};
constexpr std::uint8_t UncompressedKey = 0xff;
constexpr std::uint32_t DrawnWidth = 20;
constexpr std::uint32_t ClearWord = 0x80402010u;
constexpr std::size_t KeyRange = 4096;
alignas(4096) std::array<std::uint8_t, 2 * KeyRange> Keys{};

ColorTarget target() {
    const ColorTargetLayout layout(Width, Height, ColorTileMode::RenderTarget, 16);
    ColorTarget color{};
    color.address = reinterpret_cast<std::uintptr_t>(Surface.data());
    color.extent = {Width, Height};
    color.format = VK_FORMAT_R32G32B32A32_SFLOAT;
    color.bytes = layout.Bytes();
    color.componentMapping = 0xe4u;
    color.tileMode = ColorTileMode::RenderTarget;
    color.elementBytes = 16;
    color.clearWords = {0x3f800000u, 0x3f000000u};
    color.surfaceAddress = color.address;
    color.surfaceExtent = color.extent;
    color.dccAddress = reinterpret_cast<std::uintptr_t>(Keys.data());
    return color;
}

void prepare(const ColorTarget& color) {
    std::lock_guard lock(AgcDriver::GuestMemory::GpuMutex());
    StorageTexture::FlushPending(color.address, Surface.size(), nullptr, "test");
    std::vector<std::byte> stale(Surface.size());
    for (std::size_t offset = 0; offset < stale.size(); offset += 4) std::memcpy(stale.data() + offset, &Stale, 4);
    AgcDriver::GuestMemory::Write(color.address, stale);
    std::vector<std::byte> keys(color.bytes / 256u, std::byte{RegisterClearKey});
    AgcDriver::GuestMemory::Write(color.dccAddress, keys);
}

void draw(AgcDriver::VulkanDevice& device, const ColorTarget& color) {
    ShaderRecompiler::RecompileResult vertex;
    vertex.spirv = std::vector<std::uint32_t>(std::begin(COVER_VERT_SPV), std::end(COVER_VERT_SPV));
    ShaderRecompiler::RecompileResult fragment;
    fragment.spirv = std::vector<std::uint32_t>(std::begin(COVER_FRAG_SPV), std::end(COVER_FRAG_SPV));
    const std::array<CompiledShader, 2> shaders{{
        {ShaderRecompiler::ShaderStage::Vertex, &vertex, 0},
        {ShaderRecompiler::ShaderStage::Fragment, &fragment, 0}
    }};
    State state{};
    state.stages = {ShaderPath::Vertex, 0u, 64u, 64u, std::nullopt, std::nullopt};
    state.color = color;
    state.colors = {color};
    state.hasColorTarget = true;
    state.renderExtent = color.extent;
    state.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    state.viewport = {0, 0, static_cast<float>(color.extent.width), static_cast<float>(color.extent.height), 0, 1};
    state.negativeOneToOne = false;
    state.scissor = {{0, 0}, {DrawnWidth, color.extent.height}};
    state.cullMode = VK_CULL_MODE_NONE;
    state.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    state.blend.colorWriteMask = 15;
    state.blends = {state.blend};
    state.blendConstants = {};
    std::lock_guard lock(AgcDriver::GuestMemory::GpuMutex());
    device.Draw(state, {0, 3, 0, 1, 0, false}, shaders);
    device.WaitIdle();
}

std::size_t staleTexels(AgcDriver::VulkanDevice& device, const ColorTarget& color) {
    std::lock_guard lock(AgcDriver::GuestMemory::GpuMutex());
    StorageTexture::FlushPending(color.address, color.bytes, nullptr, "test");
    device.WaitIdle();
    const ColorTargetLayout layout(Width, Height, color.tileMode, 16);
    std::size_t stale = 0;
    for (std::uint32_t y = 0; y < Height; ++y) {
        for (std::uint32_t x = DrawnWidth; x < Width; ++x) {
            std::array<std::uint32_t, 4> stored{};
            std::memcpy(stored.data(), Surface.data() + layout.Offset(x, y), sizeof(stored));
            if (stored == std::array<std::uint32_t, 4>{Stale, Stale, Stale, Stale}) ++stale;
        }
    }
    return stale;
}

void wideRegisterClear(AgcDriver::VulkanDevice& device) {
    const auto color = target();
    prepare(color);
    const std::string what = "a draw into a 128-bit DCC color target whose keys hold the register clear code";
    try {
        draw(device, color);
    } catch (const std::exception& error) {
        Require(std::string(error.what()).find("the DCC register clear of a texel over 64 bits is not modeled") != std::string::npos, what + ": refused with " + error.what());
        return;
    }
    throw std::runtime_error(what + ": drew into the resident image whose register clear was not materialized; " + std::to_string(staleTexels(device, color)) + " texels outside the draw kept their stale value");
}

ColorTarget packedTarget(std::size_t surface, std::size_t keyOffset) {
    auto color = target();
    const ColorTargetLayout layout(Width, Height, ColorTileMode::RenderTarget, 4);
    color.address = reinterpret_cast<std::uintptr_t>(Surfaces + surface * SurfaceBytes);
    color.surfaceAddress = color.address;
    color.format = VK_FORMAT_R8G8B8A8_UNORM;
    color.bytes = layout.Bytes();
    color.elementBytes = 4;
    color.clearWords = {ClearWord, 0u};
    color.dccAddress += keyOffset;
    return color;
}

void fillKeys(const ColorTarget& color, std::uint8_t code) {
    std::lock_guard lock(AgcDriver::GuestMemory::GpuMutex());
    AgcDriver::GuestMemory::Write(color.dccAddress, std::vector<std::byte>(KeyRange, std::byte{code}));
}

void registerClearAfterFirstUse(AgcDriver::VulkanDevice& device, const ColorTarget& first, const ColorTarget& cleared, bool stored, const std::string& what) {
    prepare(cleared);
    for (const std::size_t keyOffset : {std::size_t{0}, KeyRange}) fillKeys(packedTarget(0, keyOffset), UncompressedKey);
    draw(device, first);
    if (stored) {
        std::lock_guard lock(AgcDriver::GuestMemory::GpuMutex());
        StorageTexture::FlushPending(first.address, first.bytes, nullptr, "test");
        device.WaitIdle();
    }
    fillKeys(cleared, RegisterClearKey);
    draw(device, cleared);
    {
        std::lock_guard lock(AgcDriver::GuestMemory::GpuMutex());
        StorageTexture::FlushPending(cleared.address, cleared.bytes, nullptr, "test");
        device.WaitIdle();
    }
    const ColorTargetLayout layout(Width, Height, cleared.tileMode, 4);
    for (std::uint32_t y = 0; y < Height; ++y) {
        for (std::uint32_t x = 0; x < Width; ++x) {
            std::uint32_t texel = 0;
            std::memcpy(&texel, reinterpret_cast<const std::byte*>(cleared.address) + layout.Offset(x, y), sizeof(texel));
            const bool kept = texel == ClearWord;
            Require(kept == (x >= DrawnWidth), what + ": texel " + std::to_string(x) + "," + std::to_string(y) + " holds " + std::to_string(texel) + (x < DrawnWidth ? ", not the draw" : ", not the clear color"));
        }
    }
    Require(Keys[cleared.dccAddress - reinterpret_cast<std::uintptr_t>(Keys.data())] == UncompressedKey, what + ": the keys still name the clear");
}

void registerClearsAfterFirstUse(AgcDriver::VulkanDevice& device) {
    std::size_t surface = 1;
    for (const bool stored : {false, true}) {
        const std::string results = stored ? " whose results are stored" : " whose results are pending";
        registerClearAfterFirstUse(device, packedTarget(surface, 0), packedTarget(surface, 0), stored, "a register clear of a target first drawn with its keys" + results);
        ++surface;
        auto plain = packedTarget(surface, 0);
        plain.dccAddress = 0;
        registerClearAfterFirstUse(device, plain, packedTarget(surface, 0), stored, "a register clear of a target first drawn without keys" + results);
        ++surface;
        registerClearAfterFirstUse(device, packedTarget(surface, 0), packedTarget(surface, KeyRange), stored, "a register clear of a target first drawn with other keys" + results);
        ++surface;
    }
}

ColorTarget chainTarget(std::size_t surface, std::uint32_t levels, std::uint32_t mip) {
    const auto address = reinterpret_cast<std::uintptr_t>(Surfaces + surface * SurfaceBytes);
    const auto keys = reinterpret_cast<std::uintptr_t>(Keys.data());
    AgcDriver::Registers registers;
    registers[0x318] = static_cast<std::uint32_t>(address >> 8u);
    registers[0x31b] = mip << 26u;
    registers[0x31c] = DccEnable | (10u << 2u);
    registers[0x31d] = 0;
    registers[0x323] = ClearWord;
    registers[0x324] = 0;
    registers[0x325] = static_cast<std::uint32_t>(keys >> 8u);
    registers[0x390] = static_cast<std::uint32_t>(address >> 40u);
    registers[0x3a8] = static_cast<std::uint32_t>(keys >> 40u);
    registers[0x3b0] = ((levels - 1u) << 28u) | ((ChainExtent - 1u) << 14u) | (ChainExtent - 1u);
    registers[0x3b8] = TiledAttrib3;
    return DecodeColorBuffer(registers, 0);
}

void registerClearOfOneLevel(AgcDriver::VulkanDevice& device, std::size_t surface, std::uint32_t levels, std::uint32_t mip, bool tail, const std::string& what) {
    const auto color = chainTarget(surface, levels, mip);
    const auto chain = SurfaceForTarget(color);
    const auto bytes = SurfaceGuestBytes(chain);
    Require(color.mip == mip && color.mipCount == levels && color.mipTail == tail && color.dccAddress == color.chainDccAddress && bytes <= ChainSurfaces * SurfaceBytes, what + ": the level does not start the chain's keys");
    std::vector<std::byte> before(bytes);
    for (std::size_t at = 0; at < before.size(); ++at) before[at] = static_cast<std::byte>(at * 31u + at / 256u);
    {
        std::lock_guard lock(AgcDriver::GuestMemory::GpuMutex());
        AgcDriver::GuestMemory::Write(chain.baseAddress, before);
        AgcDriver::GuestMemory::Write(color.chainDccAddress, std::vector<std::byte>(Keys.size(), std::byte{UncompressedKey}));
    }
    fillKeys(color, RegisterClearKey);
    draw(device, color);
    std::vector<std::byte> after(bytes);
    {
        std::lock_guard lock(AgcDriver::GuestMemory::GpuMutex());
        StorageTexture::FlushPending(chain.baseAddress, bytes, nullptr, "test");
        device.WaitIdle();
        AgcDriver::GuestMemory::Read(chain.baseAddress, after, 1);
    }
    for (std::uint32_t level = 0; level < levels; ++level) {
        const auto view = chainTarget(surface, levels, level);
        if (view.mipTail) break;
        const auto begin = static_cast<std::size_t>(view.address - chain.baseAddress);
        if (level != mip) {
            Require(std::equal(before.begin() + static_cast<std::ptrdiff_t>(begin), before.begin() + static_cast<std::ptrdiff_t>(begin + view.bytes), after.begin() + static_cast<std::ptrdiff_t>(begin)), what + " changed level " + std::to_string(level));
            continue;
        }
        const ColorTargetLayout layout(view.extent.width, view.extent.height, view.tileMode, 4);
        for (std::uint32_t y = 0; y < view.extent.height; ++y) {
            for (std::uint32_t x = 0; x < view.extent.width; ++x) {
                std::uint32_t texel = 0;
                std::memcpy(&texel, after.data() + begin + layout.Offset(x, y), sizeof(texel));
                Require((texel == ClearWord) == (x >= DrawnWidth), what + ": texel " + std::to_string(x) + "," + std::to_string(y) + " holds " + std::to_string(texel));
            }
        }
    }
    if (!tail) return;
    const auto begin = static_cast<std::size_t>(color.surfaceAddress - chain.baseAddress);
    std::size_t changed = 0;
    for (std::size_t at = begin; at < begin + SurfaceBytes; at += 4u) changed += std::memcmp(before.data() + at, after.data() + at, 4u) != 0 ? 1u : 0u;
    const std::size_t drawn = static_cast<std::size_t>(DrawnWidth) * color.extent.height;
    Require(changed == drawn, what + ": " + std::to_string(changed) + " texels of the mip tail changed, not the " + std::to_string(drawn) + " drawn ones");
}

void registerClearsOfOneLevel(AgcDriver::VulkanDevice& device) {
    if (RuntimeSwitches::Set(RuntimeSwitch::NoDccMipFastClear)) return;
    registerClearOfOneLevel(device, PackedCount, 2, 1, false, "a register clear of the last level of a chain without a mip tail");
    registerClearOfOneLevel(device, PackedCount + ChainSurfaces, 4, 3, true, "register clear keys over the mip tail of a chain");
}

}

int main() {
    try {
        std::unique_ptr<AgcDriver::VulkanDevice> device;
        try {
            device = std::make_unique<AgcDriver::VulkanDevice>();
        } catch (const std::exception& error) {
            if (std::getenv("ANYPS5_REQUIRE_VULKAN") != nullptr) throw;
            std::printf("skipped, no usable Vulkan device: %s\n", error.what());
            return VulkanTestSkipped;
        }
        {
            GuestAllocations::Mutation mutation;
            mutation.Add(SurfaceStorage.data(), SurfaceStorage.size(), true, true, true);
            mutation.Add(Keys.data(), Keys.size(), true, true, true);
        }
        wideRegisterClear(*device);
        registerClearsAfterFirstUse(*device);
        registerClearsOfOneLevel(*device);
        device->WaitIdle();
        device.reset();
        {
            GuestAllocations::Mutation mutation;
            mutation.Remove(SurfaceStorage.data());
            mutation.Remove(Keys.data());
        }
        std::cout << "resident target register clear tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
