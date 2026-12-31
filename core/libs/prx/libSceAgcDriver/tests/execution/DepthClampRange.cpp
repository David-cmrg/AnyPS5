#include "prx/libSceAgcDriver/Execution/include/Driver/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ColorTargetLayout.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Context.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "VulkanTestDevice.hpp"
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace AgcDriver {

struct VulkanDeviceTestAccess {
    static Graphics::Context ContextOf(const VulkanDevice& device) { return device.graphicsContext(); }
};

}

namespace {

using AgcDriver::Graphics::ColorTargetLayout;
using AgcDriver::Graphics::ColorTileMode;
using AgcDriver::Graphics::Require;

constexpr std::uint32_t Width = 64;
constexpr std::uint32_t Height = 4;
constexpr std::size_t PlaneBytes = 65536;

std::array<std::byte, PlaneBytes * 3> Shared{};

std::uintptr_t Plane(std::size_t index) {
    return ((reinterpret_cast<std::uintptr_t>(Shared.data()) + PlaneBytes - 1) & ~(PlaneBytes - 1)) + index * PlaneBytes;
}

alignas(256) constexpr std::array<std::uint32_t, 16> VertexCode{
    0x7e000d05u, 0x080200f4u, 0x10020300u, 0x100202f4u, 0x060202f3u, 0x060400f3u, 0x10040500u, 0x060404f3u,
    0x7e060208u, 0x7e0802f2u, 0xf80008cfu, 0x04030201u, 0xbf810000u,
};

alignas(256) constexpr std::array<std::uint32_t, 4> ExportDepthCode{0x7e000200u, 0xf8001881u, 0x00000000u, 0xbf810000u};
alignas(256) constexpr std::array<std::uint32_t, 3> ExportNothingCode{0xf8001890u, 0x00000000u, 0xbf810000u};

struct DepthDraw {
    const char* name;
    float position;
    std::optional<float> exported;
    float near;
    float far;
    float clampMin;
    float clampMax;
    bool clampDisabled;
    float expected;
    bool unrestricted = false;
    std::optional<float> cleared = std::nullopt;
    bool clipped = false;
};

constexpr std::array Draws{
    DepthDraw{"a position behind the far plane", 1.25f, std::nullopt, 0.0f, 1.0f, 0.0f, 1.0f, false, 1.0f},
    DepthDraw{"an exported depth above the viewport's range", 0.5f, 0.875f, 0.25f, 0.75f, 0.0f, 1.0f, false, 0.875f},
    DepthDraw{"an exported depth below the viewport's range", 0.5f, 0.125f, 0.25f, 0.75f, 0.0f, 1.0f, false, 0.125f},
    DepthDraw{"an exported depth above the clamp range", 0.5f, 1.5f, 0.25f, 0.75f, 0.0f, 0.875f, false, 0.875f},
    DepthDraw{"an exported depth in a viewport of one depth", 0.5f, 0.375f, 1.0f, 1.0f, 0.0f, 1.0f, false, 0.375f},
    DepthDraw{"an exported depth without the clamp", 0.5f, 0.875f, 0.25f, 0.75f, 0.25f, 0.75f, true, 0.875f},
    DepthDraw{"an exported depth above 1 without the clamp", 0.5f, 1.5f, 0.0f, 1.0f, 0.0f, 1.0f, true, 1.5f, true},
    DepthDraw{"an exported depth below 0 without the clamp", 0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 1.0f, true, -0.5f, true},
    DepthDraw{"a position behind the far plane without the clamp", 1.25f, std::nullopt, 0.0f, 0.5f, 0.0f, 0.5f, true, 0.625f},
    DepthDraw{"a position behind the far plane at a depth above 1 without the clamp", 1.25f, std::nullopt, 0.0f, 1.0f, 0.0f, 1.0f, true, 1.25f, true},
    DepthDraw{"a position before the near plane without the clamp", -0.25f, std::nullopt, 0.0f, 1.0f, 0.0f, 1.0f, true, -0.25f, true},
    DepthDraw{"a clear with an exported depth", 0.5f, 0.875f, 0.0f, 1.0f, 0.0f, 1.0f, false, 0.25f, false, 0.25f},
    DepthDraw{"a clear with an exported depth and depth clipping", 0.5f, 0.875f, 0.0f, 1.0f, 0.0f, 1.0f, false, 0.25f, false, 0.25f, true},
};

std::uint32_t Bits(float value) {
    return std::bit_cast<std::uint32_t>(value);
}

void Append(std::vector<std::uint32_t>& commands, std::uint32_t opcode, std::initializer_list<std::uint32_t> payload) {
    commands.push_back(0xc0000000u | (static_cast<std::uint32_t>(payload.size() - 1) << 16u) | (opcode << 8u));
    commands.insert(commands.end(), payload);
}

void Check(const DepthDraw& draw) {
    const auto vertex = reinterpret_cast<std::uintptr_t>(VertexCode.data());
    const auto pixel = draw.exported ? reinterpret_cast<std::uintptr_t>(ExportDepthCode.data()) : reinterpret_cast<std::uintptr_t>(ExportNothingCode.data());
    const auto depth = Plane(0);
    const auto copy = Plane(1);
    const auto depthLow = static_cast<std::uint32_t>(depth >> 8u);
    const auto depthHigh = static_cast<std::uint32_t>(depth >> 40u);
    constexpr auto Extent = (Height << 16u) | Width;
    const auto scale = static_cast<float>(Width);
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> context{
        {0x2d5, 0x2000},
        {0x1b6, 0}, {0x207, 0}, {0x000, draw.cleared ? 1u : 0u}, {0x001, 0}, {0x00b, Bits(draw.cleared.value_or(0.0f))}, {0x002, 0}, {0x003, draw.clampDisabled ? 0x10000u : 0u}, {0x005, 0},
        {0x007, (Width - 1u) | ((Height - 1u) << 16u)}, {0x010, 3u | (24u << 4u)}, {0x011, 0}, {0x01e, 0},
        {0x012, depthLow}, {0x01a, depthHigh}, {0x014, depthLow}, {0x01c, depthHigh},
        {0x200, 2u | 4u | (7u << 4u)}, {0x203, draw.exported ? 0x801u : 0x800u},
        {0x2dc, 0xaa00}, {0x2f8, 0}, {0x292, 2}, {0x293, 0},
        {0x80, 0}, {0x8d, 0}, {0x83, 0xffff}, {0x8c, 0xa},
        {0x2f9, 0x2d}, {0x313, 0x6000}, {0x30e, 0xffffffff}, {0x30f, 0xffffffff},
        {0x206, 0x43f}, {0x204, 0x80000u | (draw.clipped ? 0u : 3u << 26u)}, {0x205, 0x240},
        {0x8e, 0}, {0x8f, 0}, {0x202, 0xcc0010}, {0x31c, 0},
        {0x1c4, draw.exported ? 1u : 0u}, {0x1c5, 0}, {0x1c3, 4},
        {0xc, 0}, {0xd, Extent},
        {0x81, 0x80000000}, {0x82, Extent},
        {0x90, 0x80000000}, {0x91, Extent},
        {0x94, 0x80000000}, {0x95, Extent},
        {0x10f, Bits(scale)}, {0x110, Bits(scale)},
        {0x111, Bits(scale)}, {0x112, Bits(scale)},
        {0x113, Bits(draw.far - draw.near)}, {0x114, Bits(draw.near)},
        {0xb4, Bits(draw.clampMin)}, {0xb5, Bits(draw.clampMax)},
        {0x2fe, 0}, {0x302, 0}, {0x306, 0}, {0x30a, 0},
    };
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> shader{
        {0xc8, static_cast<std::uint32_t>(vertex >> 8u)}, {0xc9, static_cast<std::uint32_t>(vertex >> 40u)}, {0x8b, 1u << 1u}, {0x8c, Bits(draw.position)},
        {0x008, static_cast<std::uint32_t>(pixel >> 8u)}, {0x009, static_cast<std::uint32_t>(pixel >> 40u)}, {0x00b, 1u << 1u}, {0x00c, Bits(draw.exported.value_or(0.0f))},
    };
    std::vector<std::uint32_t> commands;
    Append(commands, 0x79, {0x242, 4});
    for (const auto& [offset, value] : context) Append(commands, 0x69, {offset, value});
    for (const auto& [offset, value] : shader) Append(commands, 0x76, {offset, value});
    Append(commands, 0x2d, {3, 2});
    Append(commands, 0x50, {(3u << 29u) | (3u << 20u), static_cast<std::uint32_t>(depth), static_cast<std::uint32_t>(depth >> 32u), static_cast<std::uint32_t>(copy), static_cast<std::uint32_t>(copy >> 32u), static_cast<std::uint32_t>(PlaneBytes)});
    Packet packet{commands.data(), static_cast<std::uint32_t>(commands.size()), 0, {}};
    Require(sceAgcDriverSubmitDcb(&packet) == 0, "depth clamp draw submission failed");
    AgcDriverWaitIdle_nid_postfix();
    AgcDriver::GuestMemory::FlushGpuWrites(copy, PlaneBytes);
    std::vector<std::byte> stored(PlaneBytes);
    AgcDriver::GuestMemory::Read(copy, stored, 1);
    const ColorTargetLayout layout(Width, Height, ColorTileMode::Z64KBX, sizeof(float));
    for (std::uint32_t y = 0; y < Height; ++y) {
        for (std::uint32_t x = 0; x < Width; ++x) {
            float value = 0;
            std::memcpy(&value, stored.data() + layout.Offset(x, y), sizeof(value));
            if (value != draw.expected) Require(false, std::string(draw.name) + ": the depth at " + std::to_string(x) + ", " + std::to_string(y) + " is " + std::to_string(value) + ", expected " + std::to_string(draw.expected));
        }
    }
}

}

int main() {
    try {
        bool clamps = false;
        bool clips = false;
        bool unrestricted = false;
        {
            const auto device = OpenVulkanTestDevice();
            if (!device) return VulkanTestSkipped;
            const auto context = AgcDriver::VulkanDeviceTestAccess::ContextOf(*device);
            clamps = context.depthClamp;
            clips = context.depthClipEnable;
            unrestricted = context.depthRangeUnrestricted;
        }
        if (!clamps) {
            std::puts("skipped, the device has no depth clamping");
            return VulkanTestSkipped;
        }
        GuestAllocations::Mutation().Add(reinterpret_cast<void*>(Plane(0)), PlaneBytes * 2, true, true, true);
        for (const auto& draw : Draws) {
            if ((draw.clampDisabled && !clips) || (draw.unrestricted && !unrestricted)) {
                std::printf("skipped %s\n", draw.name);
                continue;
            }
            Check(draw);
        }
        AgcDriverShutdown_nid_postfix();
        std::puts("depth clamp range tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        try { AgcDriverShutdown_nid_postfix(); } catch (const std::exception&) {}
        return 1;
    }
}
