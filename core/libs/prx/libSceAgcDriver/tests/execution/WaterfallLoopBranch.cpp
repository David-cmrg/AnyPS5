#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "Recompiler.hpp"
#include "VulkanTestDevice.hpp"
#include <array>
#include <cstdio>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;
using ShaderRecompiler::ShaderStage;

constexpr std::uint32_t MaxThreads = 64;
constexpr std::uint32_t Stride = 4;
alignas(256) std::array<std::uint32_t, MaxThreads * Stride> Output{};

alignas(256) constexpr std::array<std::uint32_t, 23> ExecBranchWave32Code{
    0x2c0a0081, 0x360a0a83, 0x3a0a0a82, 0x7e0c02c1, 0x7e0e02c1, 0xbe940380, 0x7da20081, 0xbe98037e,
    0x7e200505, 0x7da40a10, 0x7e0c0210, 0x7e0e0214, 0x80148114, 0x89187e18, 0xbefe0318, 0xbf89fff8,
    0xbefe03c1, 0x34020082, 0xe0702000, 0x80010601, 0xe0702004, 0x80010701, 0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 23> ConditionBranchWave32Code{
    0x2c0a0081, 0x360a0a83, 0x3a0a0a82, 0x7e0c02c1, 0x7e0e02c1, 0xbe940380, 0x7da20081, 0xbe98037e,
    0x7e200505, 0x7da40a10, 0x7e0c0210, 0x7e0e0214, 0x80148114, 0x89187e18, 0xbefe0318, 0xbf85fff8,
    0xbefe03c1, 0x34020082, 0xe0702000, 0x80010601, 0xe0702004, 0x80010701, 0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 23> ExecBranchWave64Code{
    0x2c0a0081, 0x360a0a83, 0x3a0a0a82, 0x7e0c02c1, 0x7e0e02c1, 0xbe940380, 0x7da20081, 0xbe98047e,
    0x7e200505, 0x7da40a10, 0x7e0c0210, 0x7e0e0214, 0x80148114, 0x89987e18, 0xbefe0418, 0xbf89fff8,
    0xbefe04c1, 0x34020082, 0xe0702000, 0x80010601, 0xe0702004, 0x80010701, 0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 23> ConditionBranchWave64Code{
    0x2c0a0081, 0x360a0a83, 0x3a0a0a82, 0x7e0c02c1, 0x7e0e02c1, 0xbe940380, 0x7da20081, 0xbe98047e,
    0x7e200505, 0x7da40a10, 0x7e0c0210, 0x7e0e0214, 0x80148114, 0x89987e18, 0xbefe0418, 0xbf85fff8,
    0xbefe04c1, 0x34020082, 0xe0702000, 0x80010601, 0xe0702004, 0x80010701, 0xbf810000,
};

std::array<std::uint32_t, 4> BufferDescriptor(const void* data, std::uint32_t count) {
    const auto address = reinterpret_cast<std::uintptr_t>(data);
    return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu) | (4u << 16u), count, 0x11016facu};
}

void Run(AgcDriver::VulkanDevice& device, std::span<const std::uint32_t> code, std::uint32_t waveSize) {
    Output.fill(0xdeadbeefu);
    std::vector<std::uint32_t> userData(8, 0u);
    const auto output = BufferDescriptor(Output.data(), static_cast<std::uint32_t>(Output.size()));
    std::copy(output.begin(), output.end(), userData.begin() + 4);
    const std::array<ShaderRecompiler::MemoryRegion, 1> memory{{{reinterpret_cast<std::uintptr_t>(code.data()), std::as_bytes(code)}}};
    const ShaderRecompiler::ShaderComputeStageInfo compute{{waveSize, 1, 1}, 0, {false, false, false}, false, 1};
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
}

void Check(std::uint32_t waveSize, const std::string& branch) {
    const std::array<std::uint32_t, 4> passOfKey{1u, 2u, 3u, 0u};
    for (std::uint32_t lane = 0; lane < waveSize; ++lane) {
        const std::uint32_t key = ((lane >> 1u) & 3u) ^ 2u;
        const std::array<std::uint32_t, 2> expected{lane < 2u ? 0xffffffffu : key, lane < 2u ? 0xffffffffu : passOfKey[key]};
        for (std::uint32_t result = 0; result < expected.size(); ++result) {
            const auto actual = Output[lane * Stride + result];
            Require(actual == expected[result], "waterfall loop with " + branch + " wave" + std::to_string(waveSize) + ": lane " + std::to_string(lane) + " result " + std::to_string(result) + " is " + std::to_string(actual) + ", expected " + std::to_string(expected[result]));
        }
    }
}

}

int main() {
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        Run(*device, ConditionBranchWave32Code, 32);
        Check(32, "s_cbranch_scc1");
        Run(*device, ExecBranchWave32Code, 32);
        Check(32, "s_cbranch_execnz");
        Run(*device, ConditionBranchWave64Code, 64);
        Check(64, "s_cbranch_scc1");
        Run(*device, ExecBranchWave64Code, 64);
        Check(64, "s_cbranch_execnz");
        std::puts("waterfall loop branch tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
