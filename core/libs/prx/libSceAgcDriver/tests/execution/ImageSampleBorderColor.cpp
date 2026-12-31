#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Texture.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 32;
constexpr std::uint32_t Width = 4;
constexpr std::uint32_t Type2D = 9;
constexpr std::uint32_t Unorm8_8_8_8 = 56;
constexpr std::uint32_t Uint8_8_8_8 = 60;
constexpr std::uint32_t Uint11_11_10 = 34;
constexpr std::uint32_t Uint10_11_11 = 41;
constexpr std::uint32_t Uint2_10_10_10 = 48;
constexpr std::uint32_t Unorm5_6_5 = 133;
constexpr std::uint32_t Unorm5_5_5_1 = 134;
constexpr std::uint32_t Unorm1_5_5_5 = 135;
constexpr std::uint32_t Unorm4_4_4_4 = 136;
constexpr std::uint32_t SwizzleXYZW = 0xfacu;
constexpr std::uint32_t SwizzleWZYX = 0x977u;
constexpr std::uint32_t SwizzleXXXX = 0x924u;
constexpr std::uint32_t SwizzleZYXW = 0xf2eu;
constexpr std::uint32_t One = 0x3f800000u;
constexpr std::uint32_t ClampBorder = 0x1b6u;
constexpr std::uint32_t AnisoOverride = (1u << 29u) | (2u << 22u) | (2u << 20u);

alignas(256) std::array<std::uint32_t, Threads * 4> Output{};
alignas(256) std::array<std::uint32_t, Width> Texels{};
alignas(256) std::array<float, 4> BorderTable{};

alignas(256) constexpr std::array<std::uint32_t, 9> SampleOutside{
    0x34060084u, 0x7e2802f4u, 0x7e2a02f4u, 0xf09c0f08u, 0x00610a14u, 0xbf8c3f70u, 0xe0781000u, 0x80000a03u,
    0xbf810000u,
};

alignas(256) std::array<std::uint32_t, 24> Root{};
alignas(256) std::array<std::uint32_t, 16> ImageRecords{};
alignas(256) std::array<std::uint32_t, 2> RecordKeys{0u, 1u};
alignas(256) std::array<std::uint32_t, Threads * 2 * 8> PairOutput{};

alignas(256) constexpr std::array<std::uint32_t, 31> SampleTableAndDirect{
    0xf4080100u, 0xfa000000u, 0xf4080200u, 0xfa000010u, 0xf4080700u, 0xfa000020u, 0xf4080800u, 0xfa000030u,
    0xf40c0b00u, 0xfa000040u, 0x8f108202u, 0xf4200444u, 0x20000000u, 0x8f128511u, 0xf42c0902u, 0x24000000u,
    0x7e0202f1u, 0x7e0402f0u, 0xf09c0f08u, 0x01090401u, 0xf09c0f08u, 0x010b0801u, 0x7e060202u, 0x34180685u,
    0x4a181900u, 0x34181885u, 0xe0781000u, 0x8007040cu, 0xe0781010u, 0x8007080cu, 0xbf810000u,
};

std::string Hex(std::uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08x", value);
    return text;
}

std::array<std::uint32_t, 8> TextureDescriptor(std::uint32_t format, std::uint32_t swizzle) {
    const auto address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(Texels.data()));
    return {
        static_cast<std::uint32_t>(address >> 8u),
        static_cast<std::uint32_t>((address >> 40u) & 0xffu) | (format << 20u) | (((Width - 1u) & 3u) << 30u),
        (Width - 1u) >> 2u,
        swizzle | (Type2D << 28u),
        0u,
        0u,
        0u,
        0u,
    };
}

void Run(AgcDriver::VulkanDevice& device, std::uint32_t format, std::uint32_t borderType, std::uint32_t filters, std::uint32_t swizzle, std::optional<std::uint64_t> table = std::nullopt) {
    Output.fill(0xdeadbeefu);
    Texels.fill(0u);
    std::vector<std::uint32_t> userData(24, 0u);
    const auto outputAddress = reinterpret_cast<std::uintptr_t>(Output.data());
    const std::array<std::uint32_t, 4> output{static_cast<std::uint32_t>(outputAddress), static_cast<std::uint32_t>((outputAddress >> 32u) & 0xffffu), static_cast<std::uint32_t>(Output.size() * 4u), 0x31016facu};
    const auto texture = TextureDescriptor(format, swizzle);
    const std::array<std::uint32_t, 4> sampler{ClampBorder, 0x00fff000u, filters, borderType << 30u};
    std::copy(output.begin(), output.end(), userData.begin());
    std::copy(texture.begin(), texture.end(), userData.begin() + 4);
    std::copy(sampler.begin(), sampler.end(), userData.begin() + 12);
    const std::span<const std::uint32_t> code(SampleOutside);
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}}};
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0u, {true, false, false}, false, 1};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}},
        {32, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 128}
    };
    request.useCache = false;
    const auto result = ShaderRecompiler::Recompile(request);
    device.Dispatch(result, 1, 1, 1, {}, reinterpret_cast<std::uintptr_t>(code.data()), nullptr, nullptr, std::nullopt, nullptr, table);
    device.WaitIdle();
}

void Check(AgcDriver::VulkanDevice& device, std::uint32_t format, std::uint32_t borderType, const std::array<std::uint32_t, 4>& expected, const std::string& what, std::uint32_t filters = 0u, std::uint32_t swizzle = SwizzleXYZW) {
    Run(device, format, borderType, filters, swizzle);
    for (std::uint32_t thread = 0; thread < Threads; ++thread) {
        for (std::uint32_t component = 0; component < 4u; ++component) {
            const auto actual = Output[thread * 4u + component];
            Require(actual == expected[component], what + ": thread " + std::to_string(thread) + " component " + std::to_string(component) + " is " + Hex(actual) + ", expected " + Hex(expected[component]));
        }
    }
}

std::array<std::uint32_t, 4> BufferDescriptor(const void* data, std::size_t bytes) {
    const auto address = reinterpret_cast<std::uintptr_t>(data);
    return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu), static_cast<std::uint32_t>(bytes), 0x31016facu};
}

void CheckTableBesideDirect(AgcDriver::VulkanDevice& device, std::uint32_t tableFormat, std::uint32_t directFormat, bool checkDirect, const std::string& what, bool emptyRecord = false) {
    PairOutput.fill(0xdeadbeefu);
    Texels.fill(0u);
    const auto put = [](std::size_t offset, const auto& words) { std::copy(words.begin(), words.end(), Root.begin() + static_cast<std::ptrdiff_t>(offset)); };
    const auto image = TextureDescriptor(tableFormat, SwizzleXYZW);
    std::copy(image.begin(), image.end(), ImageRecords.begin());
    std::copy(image.begin(), image.end(), ImageRecords.begin() + 8);
    if (emptyRecord) std::fill(ImageRecords.begin() + 8, ImageRecords.end(), 0u);
    RecordKeys = {0u, emptyRecord ? 0u : 1u};
    put(0, BufferDescriptor(ImageRecords.data(), sizeof(ImageRecords)));
    put(4, BufferDescriptor(RecordKeys.data(), sizeof(RecordKeys)));
    put(8, BufferDescriptor(PairOutput.data(), sizeof(PairOutput)));
    put(12, std::array<std::uint32_t, 4>{ClampBorder, 0x00fff000u, 0u, 1u << 30u});
    put(16, TextureDescriptor(directFormat, SwizzleXYZW));
    const auto root = reinterpret_cast<std::uintptr_t>(Root.data());
    const std::array<std::uint32_t, 2> userData{static_cast<std::uint32_t>(root), static_cast<std::uint32_t>(root >> 32u)};
    const std::span<const std::uint32_t> code(SampleTableAndDirect);
    const std::array<ShaderRecompiler::MemoryRegion, 4> memory{{
        {reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)},
        {root, std::as_bytes(std::span(Root))},
        {reinterpret_cast<std::uintptr_t>(ImageRecords.data()), std::as_bytes(std::span(ImageRecords))},
        {reinterpret_cast<std::uintptr_t>(RecordKeys.data()), std::as_bytes(std::span(RecordKeys))},
    }};
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0u, {true, false, false}, false, 1};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}},
        {32, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 128}
    };
    request.useCache = false;
    const auto result = ShaderRecompiler::Recompile(request);
    device.Dispatch(result, 2, 1, 1, {}, reinterpret_cast<std::uintptr_t>(code.data()));
    device.WaitIdle();
    const std::array<std::uint32_t, 4> black{0u, 0u, 0u, One};
    for (std::uint32_t thread = 0; thread < Threads * 2u; ++thread) {
        for (std::uint32_t component = 0; component < (checkDirect ? 8u : 4u); ++component) {
            const auto actual = PairOutput[thread * 8u + component];
            Require(actual == black[component & 3u], what + (component < 4u ? ": the table texture" : ": the direct texture") + " returned " + Hex(actual) + " in component " + std::to_string(component & 3u) + " of thread " + std::to_string(thread) + ", expected " + Hex(black[component & 3u]));
        }
    }
}

bool Tabled(const std::array<float, 4>& expected) {
    for (std::uint32_t component = 0; component < 4u; ++component) {
        if (std::fabs(std::bit_cast<float>(Output[component]) - expected[component]) > 0.001f) return false;
    }
    return true;
}

void CheckHostOrders(AgcDriver::VulkanDevice& device) {
    BorderTable = {1.0f, 0.0f, 0.0f, 0.0f};
    const auto table = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(BorderTable.data()));
    try {
        Run(device, Unorm8_8_8_8, 3u, 0u, SwizzleWZYX, table);
    } catch (const std::exception& error) {
        if (std::string_view(error.what()).find("VK_EXT_custom_border_color") == std::string_view::npos) throw;
        std::puts("skipped the formats that need a custom border, which the device does not have");
        return;
    }
    const bool swizzlesTable = Tabled({0.0f, 0.0f, 0.0f, 1.0f});
    struct Case {
        std::uint32_t format;
        const char* name;
        std::uint32_t swizzle;
        std::uint32_t borderType;
        std::array<std::uint32_t, 4> expected;
    };
    std::vector<Case> cases;
    const std::array<std::uint32_t, 4> white{One, One, One, One};
    for (const auto& [format, name] : {std::pair{Unorm5_5_5_1, "5_5_5_1_UNORM"}, std::pair{Unorm1_5_5_5, "1_5_5_5_UNORM"}, std::pair{Unorm4_4_4_4, "4_4_4_4_UNORM"}}) {
        cases.push_back({format, name, SwizzleXYZW, 1u, {0u, 0u, 0u, One}});
        cases.push_back({format, name, SwizzleZYXW, 1u, {0u, 0u, 0u, One}});
        cases.push_back({format, name, SwizzleWZYX, 1u, {One, 0u, 0u, 0u}});
        cases.push_back({format, name, SwizzleXXXX, 1u, {0u, 0u, 0u, 0u}});
        cases.push_back({format, name, SwizzleWZYX, 0u, {0u, 0u, 0u, 0u}});
        cases.push_back({format, name, SwizzleWZYX, 2u, white});
    }
    for (const auto swizzle : {SwizzleXYZW, SwizzleWZYX}) {
        cases.push_back({Unorm5_6_5, "5_6_5_UNORM", swizzle, 1u, {0u, 0u, 0u, 0u}});
        cases.push_back({Unorm5_6_5, "5_6_5_UNORM", swizzle, 2u, white});
        for (const auto& [format, name] : {std::pair{Uint11_11_10, "11_11_10_UINT"}, std::pair{Uint10_11_11, "10_11_11_UINT"}, std::pair{Uint2_10_10_10, "2_10_10_10_UINT"}}) {
            cases.push_back({format, name, swizzle, 0u, {0u, 0u, 0u, 0u}});
            cases.push_back({format, name, swizzle, 2u, {1u, 1u, 1u, 1u}});
        }
        for (const auto& [format, name] : {std::pair{Uint11_11_10, "11_11_10_UINT"}, std::pair{Uint10_11_11, "10_11_11_UINT"}}) cases.push_back({format, name, swizzle, 1u, {0u, 0u, 0u, 0u}});
    }
    cases.push_back({Uint2_10_10_10, "2_10_10_10_UINT", SwizzleXYZW, 1u, {0u, 0u, 0u, 1u}});
    cases.push_back({Uint2_10_10_10, "2_10_10_10_UINT", SwizzleWZYX, 1u, {1u, 0u, 0u, 0u}});
    const std::array<const char*, 3> borders{"transparent black", "opaque black", "opaque white"};
    for (const auto& item : cases) Check(device, item.format, item.borderType, item.expected, std::string(item.name) + " " + borders[item.borderType] + " border under DST_SEL " + Hex(item.swizzle), 0u, item.swizzle);
    CheckTableBesideDirect(device, Unorm8_8_8_8, Unorm8_8_8_8, true, "8_8_8_8_UNORM table and direct textures under one opaque black S#");
    CheckTableBesideDirect(device, Unorm4_4_4_4, Unorm4_4_4_4, true, "4_4_4_4_UNORM table and direct textures under one opaque black S#");
    CheckTableBesideDirect(device, Unorm4_4_4_4, Unorm4_4_4_4, true, "4_4_4_4_UNORM table and direct textures beside an empty record under one opaque black S#", true);
    CheckTableBesideDirect(device, Unorm8_8_8_8, Unorm4_4_4_4, false, "an 8_8_8_8_UNORM table texture beside a 4_4_4_4_UNORM one under one opaque black S#");
    if (!swizzlesTable) {
        std::puts("skipped border color tables, which the device does not swizzle by the image view");
        return;
    }
    BorderTable = {0.0f, 1.0f, 0.2f, 0.6f};
    for (const auto& [format, name] : {std::pair{Unorm8_8_8_8, "8_8_8_8_UNORM"}, std::pair{Unorm4_4_4_4, "4_4_4_4_UNORM"}}) {
        Run(device, format, 3u, 0u, SwizzleXYZW, table);
        Require(Tabled({0.0f, 1.0f, 0.2f, 0.6f}), std::string(name) + " border color table entry was sampled in another channel order");
        Run(device, format, 3u, 0u, SwizzleWZYX, table);
        Require(Tabled({0.6f, 0.2f, 1.0f, 0.0f}), std::string(name) + " border color table entry was not swizzled by DST_SEL W,Z,Y,X");
    }
    BorderTable = {0.0f, 1.0f, 0.0f, 1.0f};
    for (const auto& [format, name] : {std::pair{Unorm5_5_5_1, "5_5_5_1_UNORM"}, std::pair{Unorm1_5_5_5, "1_5_5_5_UNORM"}}) {
        Run(device, format, 3u, 0u, SwizzleXYZW, table);
        Require(Tabled({0.0f, 1.0f, 0.0f, 1.0f}), std::string(name) + " border color table entry was sampled in another channel order");
    }
}

}

int main() {
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        Check(*device, Unorm8_8_8_8, 0u, {0u, 0u, 0u, 0u}, "8_8_8_8_UNORM transparent black border");
        Check(*device, Unorm8_8_8_8, 1u, {0u, 0u, 0u, One}, "8_8_8_8_UNORM opaque black border");
        Check(*device, Unorm8_8_8_8, 2u, {One, One, One, One}, "8_8_8_8_UNORM opaque white border");
        Check(*device, Uint8_8_8_8, 0u, {0u, 0u, 0u, 0u}, "8_8_8_8_UINT transparent black border");
        Check(*device, Uint8_8_8_8, 1u, {0u, 0u, 0u, 1u}, "8_8_8_8_UINT opaque black border");
        Check(*device, Uint8_8_8_8, 2u, {1u, 1u, 1u, 1u}, "8_8_8_8_UINT opaque white border");
        Check(*device, Unorm8_8_8_8, 2u, {One, One, One, One}, "8_8_8_8_UNORM opaque white border under ANISO_OVERRIDE", AnisoOverride);
        Check(*device, Uint8_8_8_8, 2u, {1u, 1u, 1u, 1u}, "8_8_8_8_UINT opaque white border under ANISO_OVERRIDE", AnisoOverride);
        Check(*device, Unorm8_8_8_8, 1u, {0u, 0u, 0u, One}, "8_8_8_8_UNORM opaque black border under DST_SEL Z,Y,X,W", 0u, SwizzleZYXW);
        Check(*device, Unorm8_8_8_8, 0u, {0u, 0u, 0u, 0u}, "8_8_8_8_UNORM transparent black border under DST_SEL W,Z,Y,X", 0u, SwizzleWZYX);
        Check(*device, Unorm8_8_8_8, 2u, {One, One, One, One}, "8_8_8_8_UNORM opaque white border under DST_SEL X,X,X,X", 0u, SwizzleXXXX);
        if (!device->BorderColorSwizzle()) {
            Run(*device, Unorm8_8_8_8, 1u, 0u, SwizzleWZYX);
            Run(*device, Uint8_8_8_8, 1u, 0u, SwizzleWZYX);
            Run(*device, Unorm8_8_8_8, 1u, 0u, SwizzleXXXX);
            Run(*device, Uint8_8_8_8, 1u, 0u, SwizzleXXXX);
            std::puts("skipped, the device lacks VK_EXT_border_color_swizzle, so an opaque black border that the texture's swizzle moves keeps the host's border, which Vulkan leaves undefined");
            return VulkanTestSkipped;
        }
        Check(*device, Unorm8_8_8_8, 1u, {One, 0u, 0u, 0u}, "8_8_8_8_UNORM opaque black border under DST_SEL W,Z,Y,X", 0u, SwizzleWZYX);
        Check(*device, Uint8_8_8_8, 1u, {1u, 0u, 0u, 0u}, "8_8_8_8_UINT opaque black border under DST_SEL W,Z,Y,X", 0u, SwizzleWZYX);
        Check(*device, Unorm8_8_8_8, 1u, {0u, 0u, 0u, 0u}, "8_8_8_8_UNORM opaque black border under DST_SEL X,X,X,X", 0u, SwizzleXXXX);
        Check(*device, Uint8_8_8_8, 1u, {0u, 0u, 0u, 0u}, "8_8_8_8_UINT opaque black border under DST_SEL X,X,X,X", 0u, SwizzleXXXX);
        CheckHostOrders(*device);
        std::puts("image sample border color tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
