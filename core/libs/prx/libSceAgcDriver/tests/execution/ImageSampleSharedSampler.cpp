#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libSceAgcDriver/Graphics/include/TextureTiling.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#include "ExecutionHelpers.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 32;
constexpr std::uint32_t Size = 8;
constexpr std::uint32_t Format16UNorm = 7;
constexpr std::uint32_t Format32SInt = 21;
constexpr std::uint32_t Format8888UNorm = 56;
constexpr std::uint32_t Type2D = 9;
constexpr std::uint32_t SwizzleX111 = 0x24cu;
constexpr std::uint32_t IdentitySwizzle = 0xfacu;
constexpr std::uint32_t SampleX = 3;
constexpr std::uint32_t SampleY = 5;
constexpr float Tolerance = 1.0f / 64.0f;
constexpr std::array<std::uint32_t, 4> LinearSampler{0x00000092u, 0x00fff000u, 0x00500000u, 0u};
constexpr std::array<std::uint32_t, 4> PointLessSampler{0x00001092u, 0x00fff000u, 0u, 0u};

alignas(256) std::array<std::uint32_t, Threads * 8> Output{};
alignas(256) std::array<std::uint8_t, 4096> Integers{};
alignas(256) std::array<std::uint8_t, 4096> Colors{};
alignas(256) std::array<std::uint8_t, 4096> Depths{};

alignas(256) constexpr std::array<std::uint32_t, 16> Code{
    0x34060085u, 0x7e2802ffu, 0x3ef00000u, 0x7e2a02ffu, 0x3f300000u, 0xf09c0f08u, 0x00610a14u, 0xf09c0f08u,
    0x00640e14u, 0xbf8c3f70u, 0xe0781000u, 0x80000a03u, 0xe0781010u, 0x80000e03u, 0xbf810000u, 0xbf810000u,
};

alignas(256) constexpr auto ProductCode = [] {
    std::array<std::uint32_t, Code.size() + 4u> code{};
    std::copy_n(Code.begin(), 10u, code.begin());
    for (std::uint32_t component = 0u; component < 4u; ++component) {
        const auto reg = 14u + component;
        code[10u + component] = 0x10000000u | (reg << 17u) | (reg << 9u) | 0x100u | reg;
    }
    std::copy(Code.begin() + 10u, Code.end(), code.begin() + 14u);
    return code;
}();

constexpr std::array<std::uint32_t, 2> SampleLz{0xf09c0108u, 0x00610a14u};
constexpr std::array<std::uint32_t, 2> SampleCompareLz{0xf0bc0108u, 0x00610e13u};
constexpr std::array<std::uint32_t, 2> GatherLz{0xf11c0108u, 0x00610a14u};
constexpr std::array<std::uint32_t, 2> GatherCompareLz{0xf13c0108u, 0x00610e13u};

constexpr std::array<std::uint32_t, 20> DepthCode(std::array<std::uint32_t, 2> first, std::array<std::uint32_t, 2> second) {
    return {
        0x34060085u, 0x7e260d00u, 0x102626ffu, 0x3d000000u, 0x7e2802f0u, 0x7e2a02ffu, 0x3f400000u, first[0], first[1], second[0],
        second[1], 0xbf8c3f70u, 0xe0781000u, 0x80000a03u, 0xe0781010u, 0x80000e03u, 0xbf810000u, 0xbf810000u, 0xbf810000u, 0xbf810000u,
    };
}

alignas(256) constexpr auto SampleThenCompareCode = DepthCode(SampleLz, SampleCompareLz);
alignas(256) constexpr auto CompareThenSampleCode = DepthCode(SampleCompareLz, SampleLz);
alignas(256) constexpr auto GatherThenCompareCode = DepthCode(GatherLz, GatherCompareLz);
alignas(256) constexpr auto CompareThenGatherCode = DepthCode(GatherCompareLz, GatherLz);

std::uint32_t PitchBytes(std::uint32_t format, std::size_t storage) {
    const auto mips = AgcDriver::Graphics::ComputeMipLayout(AgcDriver::Graphics::TextureTileMode::kLinear, format, Size, Size, 1u);
    Require(AgcDriver::Graphics::ComputeSurfaceSize(mips, 1) <= storage, "image sample shared sampler: a texture does not fit its storage");
    return mips[0].pitchBytes;
}

std::int32_t Integer(std::uint32_t x, std::uint32_t y) {
    return -static_cast<std::int32_t>(100u * x + 7u * y + 1u);
}

void Fill() {
    const auto integerPitch = PitchBytes(Format32SInt, Integers.size());
    const auto colorPitch = PitchBytes(Format8888UNorm, Colors.size());
    Integers.fill(0x5au);
    Colors.fill(0x5au);
    for (std::uint32_t y = 0; y < Size; ++y) {
        for (std::uint32_t x = 0; x < Size; ++x) {
            const auto bits = static_cast<std::uint32_t>(Integer(x, y));
            auto* integer = &Integers[static_cast<std::size_t>(y) * integerPitch + x * 4u];
            for (std::uint32_t byte = 0; byte < 4u; ++byte) integer[byte] = static_cast<std::uint8_t>(bits >> (byte * 8u));
            auto* color = &Colors[static_cast<std::size_t>(y) * colorPitch + x * 4u];
            color[0] = x > SampleX ? 255u : 0u;
            color[1] = 0u;
            color[2] = 0u;
            color[3] = 255u;
        }
    }
}

std::array<std::uint32_t, 8> TextureDescriptor(const void* texels, std::uint32_t format, std::uint32_t swizzle) {
    const auto address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(texels));
    return {
        static_cast<std::uint32_t>(address >> 8u),
        static_cast<std::uint32_t>((address >> 40u) & 0xffu) | (format << 20u) | (((Size - 1u) & 3u) << 30u),
        ((Size - 1u) >> 2u) | ((Size - 1u) << 14u),
        swizzle | (Type2D << 28u),
        0u,
        0u,
        0u,
        0u,
    };
}

ShaderRecompiler::RecompileResult Run(AgcDriver::VulkanDevice& device, std::span<const std::uint32_t> code, const std::array<std::uint32_t, 8>& first, const std::array<std::uint32_t, 4>& sampler, const std::array<std::uint32_t, 8>& second, bool useCache) {
    Output.fill(0xdeadbeefu);
    std::vector<std::uint32_t> userData(24, 0u);
    const auto output = BufferDescriptor(Output.data(), static_cast<std::uint32_t>(Output.size() * 4u));
    std::copy(output.begin(), output.end(), userData.begin());
    std::copy(first.begin(), first.end(), userData.begin() + 4);
    std::copy(sampler.begin(), sampler.end(), userData.begin() + 12);
    std::copy(second.begin(), second.end(), userData.begin() + 16);
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}}};
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0u, {true, false, false}, false, 1};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}},
        {32, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 128}
    };
    request.useCache = useCache;
    const auto result = ShaderRecompiler::Recompile(request);
    device.Dispatch(result, 1, 1, 1, {}, reinterpret_cast<std::uintptr_t>(code.data()));
    device.WaitIdle();
    return result;
}

ShaderRecompiler::RecompileResult Run(AgcDriver::VulkanDevice& device, std::span<const std::uint32_t> code, std::uint32_t format, bool useCache) {
    return Run(device, code, TextureDescriptor(Integers.data(), Format32SInt, SwizzleX111), LinearSampler, TextureDescriptor(Colors.data(), format, IdentitySwizzle), useCache);
}

void Check(AgcDriver::VulkanDevice& device) {
    Fill();
    Run(device, Code, Format8888UNorm, false);
    const std::array<std::uint32_t, 4> integer{static_cast<std::uint32_t>(Integer(SampleX, SampleY)), 1u, 1u, 1u};
    const std::array<float, 4> color{0.25f, 0.0f, 0.0f, 1.0f};
    for (std::uint32_t lane = 0; lane < Threads; ++lane) {
        for (std::uint32_t component = 0; component < 4u; ++component) {
            const auto actual = Output[lane * 8u + component];
            Require(actual == integer[component], "32_SINT image_sample_lz through a bilinear sampler shared with 8_8_8_8_UNORM: lane " + std::to_string(lane) + " component " + std::to_string(component) + " is " + Hex(actual) + ", expected " + Hex(integer[component]));
        }
        for (std::uint32_t component = 0; component < 4u; ++component) {
            const auto bits = Output[lane * 8u + 4u + component];
            const auto actual = std::bit_cast<float>(bits);
            Require(std::fabs(actual - color[component]) <= Tolerance, "8_8_8_8_UNORM image_sample_lz through a bilinear sampler shared with 32_SINT: lane " + std::to_string(lane) + " component " + std::to_string(component) + " is " + Hex(bits) + ", expected " + std::to_string(color[component]));
        }
    }
}

std::uint16_t Depth(std::uint32_t x, std::uint32_t y) {
    return static_cast<std::uint16_t>(1000u * (y * Size + x) + 500u);
}

void CheckComparison(AgcDriver::VulkanDevice& device) {
    const auto pitch = PitchBytes(Format16UNorm, Depths.size());
    Depths.fill(0x5au);
    for (std::uint32_t y = 0; y < Size; ++y) {
        for (std::uint32_t x = 0; x < Size; ++x) {
            const auto depth = Depth(x, y);
            std::memcpy(&Depths[static_cast<std::size_t>(y) * pitch + x * 2u], &depth, sizeof(depth));
        }
    }
    const auto texture = TextureDescriptor(Depths.data(), Format16UNorm, IdentitySwizzle);
    struct Case {
        const char* name;
        std::span<const std::uint32_t> code;
        std::vector<std::uint16_t> texels;
    };
    const std::vector<std::uint16_t> sampled{Depth(4u, 6u)};
    const std::vector<std::uint16_t> gathered{Depth(3u, 6u), Depth(4u, 6u), Depth(4u, 5u), Depth(3u, 5u)};
    for (const auto& test : {
        Case{"image_sample_lz before image_sample_c_lz", SampleThenCompareCode, sampled},
        Case{"image_sample_lz after image_sample_c_lz", CompareThenSampleCode, sampled},
        Case{"image_gather4_lz before image_gather4_c_lz", GatherThenCompareCode, gathered},
        Case{"image_gather4_lz after image_gather4_c_lz", CompareThenGatherCode, gathered},
    }) {
        Run(device, test.code, texture, PointLessSampler, texture, false);
        for (std::uint32_t lane = 0; lane < Threads; ++lane) {
            for (std::uint32_t component = 0; component < test.texels.size(); ++component) {
                const auto depth = static_cast<float>(test.texels[component]) / 65535.0f;
                const auto value = std::bit_cast<float>(Output[lane * 8u + component]);
                const auto compared = std::bit_cast<float>(Output[lane * 8u + 4u + component]);
                const auto expected = static_cast<float>(lane) / static_cast<float>(Threads) < depth ? 1.0f : 0.0f;
                const auto where = std::string(test.name) + " through the same sampler: lane " + std::to_string(lane) + " component " + std::to_string(component);
                Require(std::fabs(value - depth) <= 1.0f / 65535.0f, where + " reads " + std::to_string(value) + ", expected " + std::to_string(depth));
                Require(compared == expected, where + " compares as " + std::to_string(compared) + ", expected " + std::to_string(expected));
            }
        }
    }
}

void CheckNormalizedProducts(AgcDriver::VulkanDevice& device) {
    constexpr auto FloatFormat = static_cast<std::uint32_t>(ShaderRecompiler::IrBufferFormat::Format32_32_32_32Float);
    constexpr auto SignedFormat = static_cast<std::uint32_t>(ShaderRecompiler::IrBufferFormat::Format8_8_8_8SNorm);
    const std::array<std::uint32_t, 4> floating{0x7f812345u, 0xffc54321u, 0x80000000u, 0x7f800000u};
    ShaderRecompiler::RecompileResult first;
    ShaderRecompiler::RecompileResult sampledFirst;
    for (const auto format : {Format8888UNorm, SignedFormat, FloatFormat, Format8888UNorm}) {
        const auto pitch = PitchBytes(format, Colors.size());
        for (std::uint32_t y = 0u; y < Size; ++y) {
            for (std::uint32_t x = 0u; x < Size; ++x) {
                if (format == FloatFormat) std::memcpy(Colors.data() + y * pitch + x * 16u, floating.data(), sizeof(floating));
                else {
                    const std::array<std::uint8_t, 4> texel = format == SignedFormat ? std::array<std::uint8_t, 4>{128u, 255u, 0u, 127u} : std::array<std::uint8_t, 4>{0u, 255u, 128u, 64u};
                    std::memcpy(Colors.data() + y * pitch + x * 4u, texel.data(), texel.size());
                }
            }
        }
        const auto sample = Run(device, Code, format, true);
        if (sampledFirst.spirv.empty()) sampledFirst = sample;
        else Require(sampledFirst.spirv.ContentHash() == sample.spirv.ContentHash() && sampledFirst.Identity() == sample.Identity(), "format transition split a sampled shader with no bounded NaN query");
        std::array<std::uint32_t, 4> sampled{};
        std::copy_n(Output.begin() + 4u, 4u, sampled.begin());
        const auto result = Run(device, ProductCode, format, true);
        for (std::uint32_t lane = 0u; lane < Threads; ++lane) {
            for (std::uint32_t component = 0u; component < 4u; ++component) {
                const auto bits = sampled[component];
                const auto value = std::bit_cast<float>(bits);
                const auto expected = (bits & 0x7fffffffu) > 0x7f800000u ? bits : std::bit_cast<std::uint32_t>(value * value);
                Require(Output[lane * 8u + 4u + component] == expected, "sampled product changed value or NaN payload across a format transition");
            }
        }
        if (first.spirv.empty()) first = result;
        else if (format == Format8888UNorm) Require(first.spirv.ContentHash() == result.spirv.ContentHash() && result.cacheHit, "sampled format transition missed the original cached normalized variant");
    }
}

}

int main() {
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        Check(*device);
        CheckComparison(*device);
        CheckNormalizedProducts(*device);
        std::puts("image sample shared sampler tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
