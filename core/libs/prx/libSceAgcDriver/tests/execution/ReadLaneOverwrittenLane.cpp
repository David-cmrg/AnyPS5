#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#include <array>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <span>
#include <string>

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t Threads = 64;
constexpr std::uint32_t Stride = 4;
constexpr std::uint32_t Spilled = 0x11111111u;
constexpr std::uint32_t Iterations = 4;
constexpr std::uint32_t Lane = 3;
alignas(256) std::array<std::uint32_t, Threads * Stride> Output{};

alignas(256) constexpr std::array<std::uint32_t, 15> IncrementedCode{
    0x34020082, 0x7e0a0280, 0xd7610005, 0x00010609, 0xbe8c0380, 0xd760000f, 0x00010705, 0x4a0a0a81,
    0x800c810c, 0xbf0a0a0c, 0xbf85fffa, 0x7e08020f, 0xe0702000, 0x80010401, 0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 15> ReplacedCode{
    0x34020082, 0x7e0a0280, 0xd7610005, 0x00010609, 0xbe8c0380, 0xd760000f, 0x00010705, 0x7e0a0300,
    0x800c810c, 0xbf0a0a0c, 0xbf85fffa, 0x7e08020f, 0xe0702000, 0x80010401, 0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 15> ClearedCode{
    0x34020082, 0x7e0a0280, 0xd7610005, 0x00010609, 0xbe8c0380, 0xd760000f, 0x00010705, 0x7e0a0280,
    0x800c810c, 0xbf0a0a0c, 0xbf85fffa, 0x7e08020f, 0xe0702000, 0x80010401, 0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 17> MaskedCode{
    0x34020082, 0x7e0a0280, 0xd7610005, 0x00010609, 0xbe8c0380, 0xd760000f, 0x00010705, 0xbefe0308,
    0x7e0a0300, 0xbefe03c1, 0x800c810c, 0xbf0a0a0c, 0xbf85fff8, 0x7e08020f, 0xe0702000, 0x80010401,
    0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 14> BranchCode{
    0x34020082, 0x7e0a0280, 0xd7610005, 0x00010609, 0xbe8c0380, 0xbf068008, 0xbf850001, 0x7e0a0300,
    0xd760000f, 0x00010705, 0x7e08020f, 0xe0702000, 0x80010401, 0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 16> RelativeBranchCode{
    0x34020082, 0x7e0a0280, 0xd7610005, 0x00010609, 0xbe8c0380, 0xbf068008, 0xbf850003, 0x7e0a0300,
    0xbefc0381, 0x7e048500, 0xd760000f, 0x00010705, 0x7e08020f, 0xe0702000, 0x80010401, 0xbf810000,
};

template<typename TExpected>
void Check(AgcDriver::VulkanDevice& device, const char* name, std::span<const std::uint32_t> code, std::uint32_t waveSize, std::uint32_t selector, TExpected expected) {
    Output.fill(0xdeadbeefu);
    const auto address = reinterpret_cast<std::uintptr_t>(Output.data());
    const std::array<std::uint32_t, 11> userData{
        0u, 0u, 0u, 0u,
        static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu) | (4u << 16u), static_cast<std::uint32_t>(Output.size()), 0x01016facu,
        selector, Spilled, Iterations,
    };
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}}};
    const ShaderRecompiler::ShaderComputeStageInfo compute{{Threads, 1, 1}, 0, {false, false, false}, false, 1};
    ShaderRecompiler::RecompileRequest request{
        {ShaderStage::Compute, reinterpret_cast<std::uintptr_t>(code.data()), code, 0, {}},
        {waveSize, 0, userData, compute, std::nullopt, std::nullopt, memory},
        device.Target(),
        {0, 0, 0, 128}
    };
    request.useCache = false;
    const auto result = ShaderRecompiler::Recompile(request);
    device.Dispatch(result, 1, 1, 1, {}, reinterpret_cast<std::uintptr_t>(code.data()));
    device.WaitIdle();
    for (std::uint32_t tid = 0; tid < Threads; ++tid) {
        const std::uint32_t lane = tid / waveSize * waveSize + Lane;
        const std::uint32_t actual = Output[tid * Stride];
        Require(actual == expected(lane), std::string(name) + " with selector " + std::to_string(selector) + " in wave" + std::to_string(waveSize) + ", thread " + std::to_string(tid) + " is " + std::to_string(actual) + ", expected " + std::to_string(expected(lane)));
    }
}

}

int main() {
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        if (device->Target().subgroupSize < 32u) {
            std::printf("skipped, subgroup size %u cannot hold a wave32\n", device->Target().subgroupSize);
            return VulkanTestSkipped;
        }
        const auto spilled = [](std::uint32_t) { return Spilled; };
        const auto ordinary = [](std::uint32_t lane) { return lane; };
        for (const std::uint32_t waveSize : {32u, 64u}) {
            Check(*device, "a lane incremented in a loop", IncrementedCode, waveSize, 0u, [](std::uint32_t) { return Spilled + Iterations - 1u; });
            Check(*device, "a lane replaced in a loop", ReplacedCode, waveSize, 0u, ordinary);
            Check(*device, "a lane cleared in a loop", ClearedCode, waveSize, 0u, [](std::uint32_t) { return 0u; });
            Check(*device, "a lane replaced while active in a loop", MaskedCode, waveSize, 1u << Lane, ordinary);
            Check(*device, "a lane kept while inactive in a loop", MaskedCode, waveSize, ~(1u << Lane), spilled);
            Check(*device, "a lane on the path without the replacement", BranchCode, waveSize, 0u, spilled);
            Check(*device, "a lane on the path with the replacement", BranchCode, waveSize, 1u, ordinary);
            Check(*device, "a lane on the path without the replacement and a relative write", RelativeBranchCode, waveSize, 0u, spilled);
            Check(*device, "a lane on the path with the replacement and a relative write", RelativeBranchCode, waveSize, 1u, ordinary);
        }
        std::puts("readlane overwritten lane tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
