#include "prx/libSceAgcDriver/Execution/include/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "../WatchedBlock.hpp"
#include "ExecutionHelpers.hpp"
#include "TestEnvironment.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <vector>

namespace {

constexpr std::size_t BlockBytes = 0x10000;
constexpr std::size_t MemoryBytes = 2 * BlockBytes;
constexpr std::uint32_t Size = 64;
constexpr std::uint32_t Texels = Size * Size;
constexpr std::uint32_t GroupTexels = 8;
constexpr std::uint32_t Levels = 6;
constexpr std::uint32_t TileStandard4KiB = 5;
constexpr std::size_t ChainBytes = 0x6000;
constexpr std::size_t WrittenPage = 0x4000;
constexpr std::size_t PageBytes = 0x1000;
constexpr std::size_t RunsOffset = 0xc000;
constexpr std::uint32_t RunWords = 8;
constexpr std::uint32_t RunGroupThreads = 4;
constexpr std::uint8_t CpuByte = 0x5a;
constexpr std::uint32_t RunValue = 0x7e000000u;
constexpr std::uint32_t TexelValue = 0x3c000001u;
constexpr std::uint32_t Format32Uint = 20;

alignas(256) constexpr std::array<std::uint32_t, 7> RunsCode{0x8f058205u, 0x4a000005u, 0x34020085u, 0x4a040004u, 0xe0701000u, 0x80000201u, 0xbf810000u};
alignas(256) constexpr std::array<std::uint32_t, 10> StoreCode{0x8f098309u, 0x8f0a830au, 0x4a040009u, 0x4a06020au, 0x34080686u, 0x4a080504u, 0x4a080808u, 0xf0201108u, 0x00000402u, 0xbf810000u};
alignas(256) constexpr std::array<std::uint32_t, 14> ReadCode{
    0x8f0c830cu, 0x8f0d830du, 0x4a04000cu, 0x4a06020du, 0x340a0686u, 0x4a0a0505u, 0x340a0a82u, 0x7e080280u,
    0xf0041108u, 0x00000602u, 0xbf8c3f70u, 0xe0701000u, 0x80020605u, 0xbf810000u,
};

class GuestBlock {
public:
    explicit GuestBlock(std::size_t size) : bytes(size), memory(static_cast<std::uint8_t*>(AllocateWatched(size, BlockBytes))) {
        if (memory == nullptr) return;
        std::memset(memory, 0, bytes);
        GuestAllocations::Mutation mutation;
        mutation.Add(memory, bytes, true, true, true);
    }

    ~GuestBlock() {
        if (memory == nullptr) return;
        {
            GuestAllocations::Mutation mutation;
            mutation.Remove(memory);
        }
        ReleaseWatched(memory, bytes);
    }

    GuestBlock(const GuestBlock&) = delete;
    GuestBlock& operator=(const GuestBlock&) = delete;

    std::uint8_t* Data() const { return memory; }

private:
    std::size_t bytes;
    std::uint8_t* memory;
};

class Stream {
public:
    void Dispatch(std::span<const std::uint32_t> code, std::array<std::uint32_t, 3> shape, std::array<std::uint32_t, 2> groups, std::initializer_list<std::span<const std::uint32_t>> userData) {
        std::vector<std::uint32_t> data;
        for (const auto values : userData) data.insert(data.end(), values.begin(), values.end());
        const auto address = reinterpret_cast<std::uintptr_t>(code.data());
        registers(0x207, shape);
        registers(0x20c, std::array{static_cast<std::uint32_t>(address >> 8u), static_cast<std::uint32_t>(address >> 40u)});
        registers(0x213, std::array{(static_cast<std::uint32_t>(data.size()) << 1u) | (shape[1] > 1u ? 3u << 7u : 1u << 7u) | (shape[1] > 1u ? 1u << 11u : 0u)});
        registers(0x240, data);
        words.insert(words.end(), {0xc0031500u, groups[0], groups[1], 1u, 0x41u});
        words.insert(words.end(), {0xc0004600u, 0x407u});
        words.insert(words.end(), {0xc0065800u, 0u, 0xffffffffu, 0xffu, 0u, 0u, 0xau, 0xc380u});
    }

    void Submit() {
        Packet packet{words.data(), static_cast<std::uint32_t>(words.size()), 0, {}};
        AgcDriver::Submit(&packet, 0);
        AgcDriverWaitIdle_nid_postfix();
    }

private:
    void registers(std::uint32_t first, std::span<const std::uint32_t> values) {
        words.push_back(0xc0007600u | (static_cast<std::uint32_t>(values.size()) << 16u));
        words.push_back(first);
        words.insert(words.end(), values.begin(), values.end());
    }

    std::vector<std::uint32_t> words;
};

std::array<std::uint32_t, 8> ImageDescriptor(const void* texels) {
    const auto address = reinterpret_cast<std::uintptr_t>(texels);
    return {
        static_cast<std::uint32_t>(address >> 8u),
        static_cast<std::uint32_t>((address >> 40u) & 0xffu) | (Format32Uint << 20u) | (((Size - 1u) & 3u) << 30u),
        ((Size - 1u) >> 2u) | ((Size - 1u) << 14u),
        0xfacu | ((Levels - 1u) << 16u) | (TileStandard4KiB << 20u) | (9u << 28u),
        0u, (Levels - 1u) << 4u, 0u, 0u,
    };
}

std::uint32_t Word(const std::uint8_t* memory, std::size_t index) {
    std::uint32_t value = 0;
    std::memcpy(&value, memory + index * sizeof(value), sizeof(value));
    return value;
}

bool Check(std::uint32_t runGroups) {
    const auto runs = runGroups * RunGroupThreads;
    const GuestBlock shared(MemoryBytes);
    const GuestBlock output(BlockBytes);
    if (shared.Data() == nullptr || output.Data() == nullptr) throw std::runtime_error("cannot allocate watched guest memory");
    std::memset(shared.Data() + WrittenPage, CpuByte, PageBytes);

    const auto image = ImageDescriptor(shared.Data());
    const auto runBuffer = BufferDescriptor(shared.Data() + RunsOffset, BlockBytes - RunsOffset);
    const auto outputBuffer = BufferDescriptor(output.Data(), Texels * 4);
    Stream stream;
    stream.Dispatch(RunsCode, {RunGroupThreads, 1, 1}, {runGroups, 1}, {runBuffer, std::array{RunValue}});
    stream.Dispatch(StoreCode, {GroupTexels, GroupTexels, 1}, {Size / GroupTexels, Size / GroupTexels}, {image, std::array{TexelValue}});
    stream.Dispatch(ReadCode, {GroupTexels, GroupTexels, 1}, {Size / GroupTexels, Size / GroupTexels}, {image, outputBuffer});
    stream.Submit();
    AgcDriver::GuestMemory::FlushGpuWrites(reinterpret_cast<std::uint64_t>(output.Data()), BlockBytes);
    AgcDriver::GuestMemory::FlushGpuWrites(reinterpret_cast<std::uint64_t>(shared.Data()), MemoryBytes);

    std::uint32_t read = 0;
    for (std::uint32_t texel = 0; texel < Texels; ++texel) read += Word(output.Data(), texel) == TexelValue + texel ? 1u : 0u;
    std::vector<std::uint32_t> found;
    for (std::size_t word = 0; word < ChainBytes / 4; ++word) {
        if (const auto value = Word(shared.Data(), word); value - TexelValue < Texels) found.push_back(value);
    }
    std::ranges::sort(found);
    const auto stored = static_cast<std::uint32_t>(std::ranges::unique(found).begin() - found.begin());
    std::uint32_t runsKept = 0;
    std::uint32_t betweenKept = 0;
    for (std::uint32_t run = 0; run < runs; ++run) {
        runsKept += Word(shared.Data() + RunsOffset, run * RunWords) == RunValue + run ? 1u : 0u;
        for (std::uint32_t word = 1; word < RunWords; ++word) betweenKept += Word(shared.Data() + RunsOffset, run * RunWords + word) == 0u ? 1u : 0u;
    }
    const bool passed = read == Texels && stored == Texels && runsKept == runs && betweenKept == runs * (RunWords - 1u);
    std::printf("%s: %u separate buffer stores beside an image: %u of %u stored texels read back, %u in memory, %u buffer stores and %u words between them kept\n",
        passed ? "ok" : "FAILED", runs, read, Texels, stored, runsKept, betweenKept);
    return passed;
}

}

int main() {
    setenv("APS5_NO_HOST_IMPORT", "1", 1);
    try {
        if (!OpenVulkanTestDevice()) return VulkanTestSkipped;
        if (!AgcDriver::GuestMemory::WriteWatched()) {
            std::puts("skipped, no write watching: the stores beside the image are not tracked");
            AgcDriverShutdown_nid_postfix();
            return VulkanTestSkipped;
        }
        bool passed = true;
        for (const std::uint32_t runGroups : {1u, 2u, 16u}) passed = Check(runGroups) && passed;
        AgcDriverShutdown_nid_postfix();
        return passed ? 0 : 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        AgcDriverShutdown_nid_postfix();
        return 1;
    }
}
