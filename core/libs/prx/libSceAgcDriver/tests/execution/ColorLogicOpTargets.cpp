#include "prx/libSceAgcDriver/Execution/include/Driver/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Context.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace AgcDriver {

struct VulkanDeviceTestAccess {
    static Graphics::Context ContextOf(const VulkanDevice& device) { return device.graphicsContext(); }
};

}

namespace {

using AgcDriver::Graphics::Require;

constexpr std::uint32_t PitchBytes = 256;
constexpr std::uint32_t Height = 4;
constexpr std::uint32_t Unorm = 0;
constexpr std::uint32_t Snorm = 1;
constexpr std::uint32_t Uint = 4;
constexpr std::uint32_t Srgb = 6;
constexpr std::uint32_t Float = 7;
constexpr std::uint8_t Copy = 0xcc;
constexpr std::uint8_t Xor = 0x5a;
constexpr std::uint8_t AndInverted = 0x22;

using Image = std::array<std::uint8_t, PitchBytes * Height>;
alignas(256) std::array<Image, 2> Targets{};

alignas(256) constexpr std::array<std::uint32_t, 16> VertexCode{
    0x7e000d05u, 0x080200f4u, 0x10020300u, 0x100202f4u, 0x060202f3u, 0x060400f3u, 0x10040500u, 0x060404f3u,
    0x7e060280u, 0x7e0802f2u, 0xf80008cfu, 0x04030201u, 0xbf810000u,
};

alignas(256) constexpr std::array<std::uint32_t, 13> PixelCode{
    0x7e0802ffu, 0x3e4ccccdu, 0x7e0a02ffu, 0x3ecccccdu, 0x7e0c02ffu, 0x3f19999au, 0x7e0e02ffu, 0x3f4ccccdu,
    0xf800000fu, 0x07060504u, 0xf800181fu, 0x04050607u, 0xbf810000u,
};

struct Target {
    const char* name;
    std::uint32_t format;
    std::uint32_t number;
    std::uint32_t bytes;
    VkFormat host;
    bool disabled = false;
};

const std::array Single{
    Target{"8_8_8_8 unorm", 10, Unorm, 4, VK_FORMAT_R8G8B8A8_UNORM}, Target{"8 snorm", 1, Snorm, 1, VK_FORMAT_R8_SNORM}, Target{"16 snorm", 2, Snorm, 2, VK_FORMAT_R16_SNORM},
    Target{"8_8 snorm", 3, Snorm, 2, VK_FORMAT_R8G8_SNORM}, Target{"16_16 snorm", 5, Snorm, 4, VK_FORMAT_R16G16_SNORM}, Target{"8_8_8_8 snorm", 10, Snorm, 4, VK_FORMAT_R8G8B8A8_SNORM},
    Target{"16_16_16_16 snorm", 12, Snorm, 8, VK_FORMAT_R16G16B16A16_SNORM}, Target{"5_6_5 unorm", 16, Unorm, 2, VK_FORMAT_R5G6B5_UNORM_PACK16}, Target{"1_5_5_5 unorm", 17, Unorm, 2, VK_FORMAT_A1R5G5B5_UNORM_PACK16},
    Target{"2_10_10_10 uint", 9, Uint, 4, VK_FORMAT_A2B10G10R10_UINT_PACK32},
};

const std::array PassingThrough{
    Target{"16_16 float", 5, Float, 4, VK_FORMAT_R16G16_SFLOAT},
    Target{"32 float", 4, Float, 4, VK_FORMAT_R32_SFLOAT},
    Target{"10_11_11 float", 6, Float, 4, VK_FORMAT_B10G11R11_UFLOAT_PACK32},
    Target{"8_8_8_8 srgb", 10, Srgb, 4, VK_FORMAT_R8G8B8A8_SRGB},
};

std::vector<VkFormat> Unrenderable;

void Append(std::vector<std::uint32_t>& commands, std::uint32_t opcode, std::initializer_list<std::uint32_t> payload) {
    commands.push_back(0xc0000000u | (static_cast<std::uint32_t>(payload.size() - 1) << 16u) | (opcode << 8u));
    commands.insert(commands.end(), payload);
}

std::uint32_t Bits(float value) {
    return std::bit_cast<std::uint32_t>(value);
}

Image Before(std::size_t index) {
    Image image{};
    for (std::size_t i = 0; i < image.size(); ++i) image[i] = static_cast<std::uint8_t>(i * 37u + index * 91u + 11u);
    return image;
}

std::array<Image, 2> Draw(std::span<const Target> targets, std::uint8_t rop) {
    for (std::size_t index = 0; index < Targets.size(); ++index) Targets[index] = Before(index);
    const auto vertex = reinterpret_cast<std::uintptr_t>(VertexCode.data());
    const auto pixel = reinterpret_cast<std::uintptr_t>(PixelCode.data());
    const auto width = PitchBytes / targets.front().bytes;
    const auto extent = (Height << 16u) | width;
    const auto scaleX = static_cast<float>(width);
    const auto scaleY = static_cast<float>(Height);
    const auto count = static_cast<std::uint32_t>(targets.size());
    std::vector<std::pair<std::uint32_t, std::uint32_t>> context{
        {0x2d5, 0x2000},
        {0x1b6, 0}, {0x207, 0}, {0x200, 0}, {0x203, 0x800},
        {0x2dc, 0xaa00}, {0x2f8, 0}, {0x292, 2}, {0x293, 0},
        {0x80, 0}, {0x8d, 0}, {0x83, 0xffff}, {0x8c, 0xa},
        {0x2f9, 0x2d}, {0x313, 0x6000}, {0x30e, 0xffffffff}, {0x30f, 0xffffffff},
        {0x206, 0x43f}, {0x204, 0x80000}, {0x205, 0x240},
        {0x8e, (1u << (4u * count)) - 1u}, {0x8f, (1u << (4u * count)) - 1u}, {0x202, (static_cast<std::uint32_t>(rop) << 16u) | 0x10u},
        {0x1c4, 0}, {0x1c5, count == 1 ? 0x9u : 0x99u}, {0x1c3, 4},
        {0xc, 0}, {0xd, extent},
        {0x81, 0x80000000}, {0x82, extent},
        {0x90, 0x80000000}, {0x91, extent},
        {0x94, 0x80000000}, {0x95, extent},
        {0x10f, Bits(scaleX)}, {0x110, Bits(scaleX)},
        {0x111, Bits(scaleY)}, {0x112, Bits(scaleY)},
        {0x113, Bits(1.0f)}, {0x114, 0},
        {0xb4, 0}, {0xb5, Bits(1.0f)},
        {0x2fe, 0}, {0x302, 0}, {0x306, 0}, {0x30a, 0},
    };
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& target = targets[index];
        const auto address = reinterpret_cast<std::uintptr_t>(Targets[index].data());
        const bool normalized = target.number == Unorm || target.number == Snorm || target.number == Srgb;
        const auto info = (target.format << 2u) | (target.number << 8u) | (normalized ? 0x8000u : 0x40000u) | (target.number == Uint ? 0x10000u : 0u);
        context.insert(context.end(), {
            {0x31c + 15u * index, info}, {0x31b + 15u * index, 0}, {0x31d + 15u * index, 0},
            {0x3b0 + index, ((width - 1u) << 14u) | (Height - 1u)}, {0x3b8 + index, 0x9000000},
            {0x1e0 + index, target.disabled ? 0x80000000u : 0u},
            {0x318 + 15u * index, static_cast<std::uint32_t>(address >> 8u)}, {0x390 + index, static_cast<std::uint32_t>(address >> 40u)},
        });
    }
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> shader{
        {0xc8, static_cast<std::uint32_t>(vertex >> 8u)}, {0xc9, static_cast<std::uint32_t>(vertex >> 40u)}, {0x8b, 0u},
        {0x008, static_cast<std::uint32_t>(pixel >> 8u)}, {0x009, static_cast<std::uint32_t>(pixel >> 40u)}, {0x00b, 0u},
    };
    std::vector<std::uint32_t> commands;
    Append(commands, 0x79, {0x242, 4});
    for (const auto& [offset, value] : context) Append(commands, 0x69, {offset, value});
    for (const auto& [offset, value] : shader) Append(commands, 0x76, {offset, value});
    Append(commands, 0x2d, {3, 2});
    Packet packet{commands.data(), static_cast<std::uint32_t>(commands.size()), 0, {}};
    Require(sceAgcDriverSubmitDcb(&packet) == 0, "logic operation draw submission failed");
    AgcDriverWaitIdle_nid_postfix();
    for (const auto& image : Targets) AgcDriver::GuestMemory::FlushGpuWrites(reinterpret_cast<std::uintptr_t>(image.data()), image.size());
    return Targets;
}

std::uint8_t Combine(std::uint8_t rop, std::uint8_t destination, std::uint8_t source) {
    if (rop == Xor) return static_cast<std::uint8_t>(destination ^ source);
    if (rop == AndInverted) return static_cast<std::uint8_t>(~source & destination);
    return source;
}

void Check(std::span<const Target> targets) {
    for (const auto& target : targets) {
        if (std::ranges::find(Unrenderable, target.host) != Unrenderable.end()) {
            std::printf("skipped %s, the device cannot render to it\n", target.name);
            return;
        }
    }
    const auto copied = Draw(targets, Copy);
    for (const auto rop : {Xor, AndInverted}) {
        const auto drawn = Draw(targets, rop);
        for (std::size_t index = 0; index < targets.size(); ++index) {
            const auto& target = targets[index];
            const auto before = Before(index);
            Require(copied[index] != before, std::string("the copy draw left a ") + target.name + " target unchanged");
            const auto applied = target.disabled ? Copy : rop;
            for (std::size_t i = 0; i < before.size(); ++i) {
                const auto expected = Combine(applied, before[i], copied[index][i]);
                if (drawn[index][i] == expected) continue;
                char text[256];
                std::snprintf(text, sizeof(text), "ROP3 0x%02x into target %zu of %zu (%s%s): byte %zu is 0x%02x, expected 0x%02x (before 0x%02x, source 0x%02x)", rop, index, targets.size(), target.name, target.disabled ? ", DISABLE_ROP3" : "", i, drawn[index][i], expected, before[i], copied[index][i]);
                Require(false, text);
            }
        }
    }
}

}

int main() {
    try {
        {
            const auto device = OpenVulkanTestDevice();
            if (!device) return VulkanTestSkipped;
            const auto context = AgcDriver::VulkanDeviceTestAccess::ContextOf(*device);
            if (!context.logicOp) {
                std::puts("skipped, the device has no logicOp feature");
                return VulkanTestSkipped;
            }
            const auto record = [&](const Target& target) {
                VkFormatProperties properties{};
                context.formatProperties(context.physical, target.host, &properties);
                if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0) Unrenderable.push_back(target.host);
            };
            std::ranges::for_each(Single, record);
            std::ranges::for_each(PassingThrough, record);
        }
        for (const auto& target : Single) Check(std::span(&target, 1));
        for (const auto& target : Single) {
            std::array disabled{target};
            disabled.front().disabled = true;
            Check(disabled);
        }
        const auto unorm = Single.front();
        for (auto passing : PassingThrough) {
            passing.disabled = true;
            Check(std::array{unorm, passing});
            Check(std::array{passing, unorm});
            Check(std::array{passing});
        }
        auto disabledUnorm = unorm;
        disabledUnorm.disabled = true;
        Check(std::array{disabledUnorm, disabledUnorm});
        AgcDriverShutdown_nid_postfix();
        std::puts("per-target color logic operation tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        try { AgcDriverShutdown_nid_postfix(); } catch (const std::exception&) {}
        return 1;
    }
}
