#include "prx/libSceAgcDriver/Execution/include/Driver/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ColorTargetLayout.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "VulkanTestDevice.hpp"
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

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
    0x7e060280u, 0x7e0802f2u, 0xf80008cfu, 0x04030201u, 0xbf810000u,
};

alignas(256) constexpr std::array<std::uint32_t, 3> PixelCode{0xf8001890u, 0x00000000u, 0xbf810000u};

constexpr std::uint32_t ReplaceTest = 3;
constexpr std::uint32_t AddClamp = 5;
constexpr std::uint32_t Equal = 2;
constexpr std::uint32_t Always = 7;

std::uint32_t Bits(float value) {
    return std::bit_cast<std::uint32_t>(value);
}

void Append(std::vector<std::uint32_t>& commands, std::uint32_t opcode, std::initializer_list<std::uint32_t> payload) {
    commands.push_back(0xc0000000u | (static_cast<std::uint32_t>(payload.size() - 1) << 16u) | (opcode << 8u));
    commands.insert(commands.end(), payload);
}

void Draw(std::vector<std::uint32_t>& commands, std::uint32_t compare, std::uint32_t passOperation, std::uint32_t testValue) {
    const auto vertex = reinterpret_cast<std::uintptr_t>(VertexCode.data());
    const auto pixel = reinterpret_cast<std::uintptr_t>(PixelCode.data());
    const auto stencil = Plane(0);
    const auto stencilLow = static_cast<std::uint32_t>(stencil >> 8u);
    const auto stencilHigh = static_cast<std::uint32_t>(stencil >> 40u);
    const auto reference = testValue | (0xffffu << 8u) | (1u << 24u);
    constexpr auto Extent = (Height << 16u) | Width;
    const auto scale = static_cast<float>(Width);
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> context{
        {0x2d5, 0x2000},
        {0x1b6, 0}, {0x207, 0}, {0x000, 0}, {0x001, 0}, {0x002, 0}, {0x003, 0}, {0x005, 0},
        {0x007, (Width - 1u) | ((Height - 1u) << 16u)}, {0x010, 0}, {0x011, 1u | (24u << 4u) | (1u << 29u)}, {0x01e, 0},
        {0x012, 0}, {0x01a, 0}, {0x014, 0}, {0x01c, 0},
        {0x013, stencilLow}, {0x01b, stencilHigh}, {0x015, stencilLow}, {0x01d, stencilHigh},
        {0x200, 1u | (compare << 8u)}, {0x10b, passOperation << 4u}, {0x10c, reference}, {0x10d, reference}, {0x203, 0x800},
        {0x2dc, 0xaa00}, {0x2f8, 0}, {0x292, 2}, {0x293, 0},
        {0x80, 0}, {0x8d, 0}, {0x83, 0xffff}, {0x8c, 0xa},
        {0x2f9, 0x2d}, {0x313, 0x6000}, {0x30e, 0xffffffff}, {0x30f, 0xffffffff},
        {0x206, 0x43f}, {0x204, 0x80000}, {0x205, 0x240},
        {0x8e, 0}, {0x8f, 0}, {0x202, 0xcc0010}, {0x31c, 0},
        {0x1c4, 0}, {0x1c5, 0}, {0x1c3, 4},
        {0xc, 0}, {0xd, Extent},
        {0x81, 0x80000000}, {0x82, Extent},
        {0x90, 0x80000000}, {0x91, Extent},
        {0x94, 0x80000000}, {0x95, Extent},
        {0x10f, Bits(scale)}, {0x110, Bits(scale)},
        {0x111, Bits(scale)}, {0x112, Bits(scale)},
        {0x113, Bits(1.0f)}, {0x114, 0},
        {0xb4, 0}, {0xb5, Bits(1.0f)},
        {0x2fe, 0}, {0x302, 0}, {0x306, 0}, {0x30a, 0},
    };
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> shader{
        {0xc8, static_cast<std::uint32_t>(vertex >> 8u)}, {0xc9, static_cast<std::uint32_t>(vertex >> 40u)}, {0x8b, 0},
        {0x008, static_cast<std::uint32_t>(pixel >> 8u)}, {0x009, static_cast<std::uint32_t>(pixel >> 40u)}, {0x00b, 0},
    };
    Append(commands, 0x79, {0x242, 4});
    for (const auto& [offset, value] : context) Append(commands, 0x69, {offset, value});
    for (const auto& [offset, value] : shader) Append(commands, 0x76, {offset, value});
    Append(commands, 0x2d, {3, 2});
}

void Transfer(std::vector<std::uint32_t>& commands, std::uint32_t selectors, std::uint64_t source, std::uint64_t destination) {
    Append(commands, 0x50, {selectors, static_cast<std::uint32_t>(source), static_cast<std::uint32_t>(source >> 32u), static_cast<std::uint32_t>(destination), static_cast<std::uint32_t>(destination >> 32u), static_cast<std::uint32_t>(PlaneBytes)});
}

void Expect(std::vector<std::uint32_t>& commands, std::uint32_t expected, const std::string& name) {
    Transfer(commands, (3u << 29u) | (3u << 20u), Plane(0), Plane(1));
    Packet packet{commands.data(), static_cast<std::uint32_t>(commands.size()), 0, {}};
    Require(sceAgcDriverSubmitDcb(&packet) == 0, "stencil draw submission failed");
    AgcDriverWaitIdle_nid_postfix();
    const auto copy = Plane(1);
    AgcDriver::GuestMemory::FlushGpuWrites(copy, PlaneBytes);
    std::vector<std::byte> stored(PlaneBytes);
    AgcDriver::GuestMemory::Read(copy, stored, 1);
    const ColorTargetLayout layout(Width, Height, ColorTileMode::Z64KBX, 1);
    for (std::uint32_t y = 0; y < Height; ++y) {
        for (std::uint32_t x = 0; x < Width; ++x) {
            const auto value = std::to_integer<std::uint32_t>(stored[layout.Offset(x, y)]);
            if (value != expected) Require(false, name + ": the stencil value at " + std::to_string(x) + ", " + std::to_string(y) + " is " + std::to_string(value) + ", expected " + std::to_string(expected));
        }
    }
}

void DrawnPlaneTests() {
    std::vector<std::uint32_t> commands;
    Draw(commands, Always, ReplaceTest, 0x5a);
    Expect(commands, 0x5a, "a plane written by a draw");
}

void FilledPlaneTests() {
    std::vector<std::uint32_t> commands;
    Transfer(commands, (2u << 29u) | (3u << 20u), 0x21212121u, Plane(0));
    Draw(commands, Equal, AddClamp, 0x21);
    Expect(commands, 0x22, "a plane filled in memory before a draw that tests it");
}

}

int main() {
    try {
        if (!OpenVulkanTestDevice()) return VulkanTestSkipped;
        GuestAllocations::Mutation().Add(reinterpret_cast<void*>(Plane(0)), PlaneBytes * 2, true, true, true);
        DrawnPlaneTests();
        FilledPlaneTests();
        AgcDriverShutdown_nid_postfix();
        std::puts("stencil-only plane memory tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        try { AgcDriverShutdown_nid_postfix(); } catch (const std::exception&) {}
        return 1;
    }
}
