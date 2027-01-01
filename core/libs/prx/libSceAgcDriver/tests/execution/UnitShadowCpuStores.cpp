#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/VulkanDevice.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GuestBufferMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Recorder.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Resources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/RuntimeSwitches.hpp"
#include "prx/libSceAgcDriver/Graphics/include/UnitShadow.hpp"
#include "prx/libc/include/Shutdown.hpp"
#include "prx/libkernel/include/Api.hpp"
#include "HostImportWatch.hpp"
#include "VulkanTestDevice.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace AgcDriver {

struct VulkanDeviceTestAccess {
    static Graphics::Context ContextOf(const VulkanDevice& device) { return device.graphicsContext(); }
};

}

namespace {

namespace Graphics = AgcDriver::Graphics;
using Graphics::Require;
using Graphics::RuntimeSwitch;
namespace RuntimeSwitches = AgcDriver::Graphics::RuntimeSwitches;

constexpr std::size_t Unit = 0x10000;
constexpr std::size_t Page = 0x1000;
constexpr std::size_t Pages = Unit / Page;
constexpr std::size_t Units = 32;
constexpr std::size_t MemoryBytes = Units * Unit;
constexpr int CpuGpuReadWrite = 0x33;
constexpr std::uint32_t Untouched = 0x29292929u;
constexpr std::uint32_t Older = 0x11223344u;
constexpr std::uint32_t Newer = 0x5afe5afeu;
constexpr std::uint32_t Cpu = 0xc0c0c0c0u;

class Memory {
public:
    Memory() {
        Require(sceKernelAllocateDirectMemory(0, 0x7fffffffffll, MemoryBytes, Unit, 0, &physical) == 0, "unit shadow under CPU stores: cannot allocate direct memory");
        Require(sceKernelMapDirectMemory(&address, MemoryBytes, CpuGpuReadWrite, 0, physical, Unit) == 0, "unit shadow under CPU stores: cannot map direct memory");
        for (std::size_t offset = 0; offset < MemoryBytes; offset += sizeof(Untouched)) Store(0, offset, Untouched);
    }
    ~Memory() {
        sceKernelMunmap(Address(0), MemoryBytes);
        sceKernelReleaseDirectMemory(physical, MemoryBytes);
    }
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;

    std::uint64_t Address(std::size_t unit) const { return reinterpret_cast<std::uint64_t>(address) + unit * Unit; }
    void Store(std::size_t unit, std::size_t offset, std::uint32_t word) const { std::memcpy(static_cast<std::byte*>(address) + unit * Unit + offset, &word, sizeof(word)); }
    void StorePage(std::size_t unit, std::size_t page) const {
        for (std::size_t offset = 0; offset < Page; offset += sizeof(Cpu)) Store(unit, page * Page + offset, Cpu);
    }
    void RequirePages(std::size_t unit, std::size_t first, std::size_t last, std::uint32_t expected, const std::string& what) const {
        for (std::size_t offset = first * Page; offset < last * Page; offset += sizeof(expected)) {
            std::uint32_t word = 0;
            std::memcpy(&word, static_cast<const std::byte*>(address) + unit * Unit + offset, sizeof(word));
            if (word == expected) continue;
            std::array<char, 96> text{};
            std::snprintf(text.data(), text.size(), " hold 0x%08x at +0x%zx instead of 0x%08x", word, offset, expected);
            throw std::runtime_error("unit shadow under CPU stores: " + what + text.data());
        }
    }

private:
    void* address = nullptr;
    std::int64_t physical = 0;
};

class Results {
public:
    Results(AgcDriver::VulkanDevice& device, const Memory& memory) : device(device), context(AgcDriver::VulkanDeviceTestAccess::ContextOf(device)), memory(memory) {
        std::lock_guard gpu(AgcDriver::GuestMemory::GpuMutex());
        import = Graphics::HostImportFor(context, memory.Address(0), MemoryBytes, Graphics::ImportRequester::Access);
        Require(import != nullptr, "unit shadow under CPU stores: cannot import the memory");
    }
    ~Results() {
        try {
            {
                std::lock_guard gpu(AgcDriver::GuestMemory::GpuMutex());
                Graphics::PublishShadow(memory.Address(0), MemoryBytes, Graphics::PublishScope::Whole, Graphics::PublishReason::Other);
            }
            device.WaitIdle();
        } catch (const std::exception& error) {
            std::cerr << "unit shadow under CPU stores: cannot publish the last results: " << error.what() << '\n';
        }
    }
    Results(const Results&) = delete;
    Results& operator=(const Results&) = delete;

    const Graphics::Context& GraphicsContext() const { return context; }
    const Graphics::HostImport& Import() const { return *import; }

    void Write(std::size_t unit, std::size_t first, std::size_t last, std::uint32_t word) const {
        std::lock_guard gpu(AgcDriver::GuestMemory::GpuMutex());
        auto* recorder = Graphics::Recorder::Active();
        Require(recorder != nullptr, "unit shadow under CPU stores: no active recorder");
        const auto begin = memory.Address(unit) + first * Page;
        const auto bytes = (last - first) * Page;
        AgcDriver::GuestMemory::CollectWritesUncached(memory.Address(unit), Unit);
        const auto destination = Graphics::ShadowDestinationFor(context, *import, begin, begin + bytes);
        Require(destination.has_value(), "unit shadow under CPU stores: the import has no slab for the bytes");
        const auto commands = recorder->Commands();
        recorder->Keep(destination->slab);
        for (const auto& [seedBegin, seedEnd] : destination->seedUnits) {
            const VkBufferCopy seed{Graphics::HostImportOffset(*import, seedBegin), Graphics::SlabOffset(*import, *destination->slab, seedBegin), seedEnd - seedBegin};
            context.Function<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer")(commands, import->buffer, destination->buffer, 1, &seed);
        }
        Graphics::RecordMemoryBarrier(context, commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        context.Function<PFN_vkCmdFillBuffer>("vkCmdFillBuffer")(commands, destination->buffer, destination->offset, bytes, word);
        constexpr VkAccessFlags later = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        Graphics::RecordMemoryBarrier(context, commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, later);
        recorder->MarkCovered(later);
        const Graphics::ShadowedRange range{begin, begin + bytes, destination->slab};
        Graphics::MarkShadowed(*import, std::span(&range, 1), AgcDriver::GuestMemory::TrackerGeneration());
        Require(Graphics::AnyShadowedOverlaps(begin, bytes), "unit shadow under CPU stores: the results do not wait in the slab");
    }

    void Replace(std::size_t unit, std::size_t first, std::size_t last) const {
        std::lock_guard gpu(AgcDriver::GuestMemory::GpuMutex());
        const std::pair<std::uint64_t, std::uint64_t> range{memory.Address(unit) + first * Page, memory.Address(unit) + last * Page};
        Graphics::ReplaceShadowed(std::span(&range, 1));
    }

    std::size_t Publish(std::size_t unit) const {
        std::lock_guard gpu(AgcDriver::GuestMemory::GpuMutex());
        return Graphics::PublishShadow(memory.Address(unit), Unit, Graphics::PublishScope::Whole, Graphics::PublishReason::Other);
    }

    void Finish() const { device.WaitIdle(); }

private:
    AgcDriver::VulkanDevice& device;
    Graphics::Context context;
    const Memory& memory;
    const Graphics::HostImport* import = nullptr;
};

void PublishesBesideAStore(const Results& results, const Memory& memory) {
    constexpr std::size_t unit = 1;
    results.Write(unit, 0, 4, Newer);
    results.Finish();
    memory.StorePage(unit, 5);
    Require(results.Publish(unit) == 1, "unit shadow under CPU stores: a store beside the results dropped them");
    results.Finish();
    memory.RequirePages(unit, 0, 4, Newer, "results beside a page the CPU stored");
    memory.RequirePages(unit, 4, 5, Untouched, "the page between them");
    memory.RequirePages(unit, 5, 6, Cpu, "the CPU's page");
    memory.RequirePages(unit, 6, Pages, Untouched, "the pages after it");
}

void PublishesAroundStores(const Results& results, const Memory& memory) {
    constexpr std::size_t unit = 3;
    results.Write(unit, 0, Pages, Newer);
    results.Finish();
    memory.StorePage(unit, 3);
    memory.StorePage(unit, 9);
    Require(results.Publish(unit) == 1, "unit shadow under CPU stores: two stored pages dropped a whole unit");
    Require(!Graphics::AnyShadowedOverlaps(memory.Address(unit), Unit), "unit shadow under CPU stores: a published unit still waits in its slab");
    results.Finish();
    memory.RequirePages(unit, 0, 3, Newer, "results before the CPU's pages");
    memory.RequirePages(unit, 3, 4, Cpu, "the CPU's first page");
    memory.RequirePages(unit, 4, 9, Newer, "results between the CPU's pages");
    memory.RequirePages(unit, 9, 10, Cpu, "the CPU's second page");
    memory.RequirePages(unit, 10, Pages, Newer, "results after the CPU's pages");
}

void DropsOverwrittenResults(const Results& results, const Memory& memory) {
    constexpr std::size_t unit = 5;
    results.Write(unit, 2, 4, Newer);
    results.Finish();
    memory.StorePage(unit, 2);
    memory.StorePage(unit, 3);
    Require(results.Publish(unit) == 0, "unit shadow under CPU stores: results the CPU stored over completely were published");
    results.Finish();
    memory.RequirePages(unit, 0, 2, Untouched, "the pages before the CPU's");
    memory.RequirePages(unit, 2, 4, Cpu, "the CPU's pages over all results");
    memory.RequirePages(unit, 4, Pages, Untouched, "the pages after the CPU's");
}

void LeavesReplacedResultsOut(const Results& results, const Memory& memory) {
    constexpr std::size_t unit = 18;
    results.Write(unit, 0, Pages, Older);
    results.Write(unit + 1, 4, 8, Older);
    results.Finish();
    memory.StorePage(unit, 3);
    results.Replace(unit, 5, 9);
    results.Replace(unit + 1, 0, 6);
    Require(results.Publish(unit) == 1, "unit shadow under CPU stores: results beside replaced ones were not published");
    results.Replace(unit + 1, 6, Pages);
    Require(!Graphics::AnyShadowedOverlaps(memory.Address(unit + 1), Unit), "unit shadow under CPU stores: a unit whose results were all replaced still waits in its slab");
    Require(results.Publish(unit + 1) == 0, "unit shadow under CPU stores: replaced results were published");
    results.Finish();
    memory.RequirePages(unit, 0, 3, Older, "results before the CPU's page beside replaced ones");
    memory.RequirePages(unit, 3, 4, Cpu, "the CPU's page beside replaced results");
    memory.RequirePages(unit, 4, 5, Older, "results before replaced ones");
    memory.RequirePages(unit, 5, 9, Untouched, "the pages of replaced results");
    memory.RequirePages(unit, 9, Pages, Older, "results after replaced ones");
    memory.RequirePages(unit + 1, 0, Pages, Untouched, "a unit whose results were all replaced");
}

void KeepsOlderResultsUnderNewerOnes(const Results& results, const Memory& memory) {
    constexpr std::size_t unit = 7;
    results.Write(unit, 0, 8, Older);
    results.Finish();
    memory.StorePage(unit, 2);
    results.Write(unit, 10, 12, Newer);
    results.Finish();
    memory.StorePage(unit, 6);
    Require(results.Publish(unit) == 1, "unit shadow under CPU stores: newer results were not published");
    results.Finish();
    memory.RequirePages(unit, 0, 2, Older, "older results before the CPU's page");
    memory.RequirePages(unit, 2, 3, Cpu, "a page the CPU stored between two writes");
    memory.RequirePages(unit, 3, 6, Older, "older results after the CPU's page");
    memory.RequirePages(unit, 6, 7, Cpu, "a page the CPU stored after both writes");
    memory.RequirePages(unit, 7, 8, Older, "the last page of older results");
    memory.RequirePages(unit, 8, 10, Untouched, "the pages between older and newer results");
    memory.RequirePages(unit, 10, 12, Newer, "newer results");
    memory.RequirePages(unit, 12, Pages, Untouched, "the pages after newer results");
}

void ReadsOverwrittenUnitsFromMemory(const Results& results, const Memory& memory) {
    constexpr std::size_t unit = 9;
    results.Write(unit, 0, Pages, Newer);
    results.Write(unit + 1, 0, Pages, Newer);
    results.Finish();
    memory.StorePage(unit, 4);
    std::vector<Graphics::ShadowRun> sources;
    {
        std::lock_guard gpu(AgcDriver::GuestMemory::GpuMutex());
        AgcDriver::GuestMemory::CollectWritesUncached(memory.Address(unit), 2 * Unit);
        const std::pair<std::uint64_t, std::uint64_t> run{0, 2 * Unit};
        sources = Graphics::ShadowSources(results.GraphicsContext(), results.Import(), memory.Address(unit), std::span(&run, 1), {});
    }
    Require(sources.size() == 2 && !sources[0].shadow && sources[1].shadow, "unit shadow under CPU stores: a read does not take the unit the CPU stored into from memory and the other one from the slab");
    results.Finish();
    memory.RequirePages(unit, 0, 4, Newer, "results before the CPU's page under a read");
    memory.RequirePages(unit, 4, 5, Cpu, "the CPU's page under a read");
    memory.RequirePages(unit, 5, Pages, Newer, "results after the CPU's page under a read");
}

void KeepsResultsForAddressReads(const Results& results, const Memory& memory, std::size_t unit, bool cached) {
    const bool previous = RuntimeSwitches::Set(RuntimeSwitch::NoShadowOverlayCache);
    RuntimeSwitches::Assign(RuntimeSwitch::NoShadowOverlayCache, !cached);
    results.Write(unit, 0, Pages, Newer);
    results.Write(unit + 1, 0, Pages, Newer);
    results.Finish();
    memory.StorePage(unit, 4);
    std::vector<Graphics::ShadowBdaOverlay> overlays;
    {
        std::lock_guard gpu(AgcDriver::GuestMemory::GpuMutex());
        overlays = Graphics::CollectShadowBdaOverlays(results.GraphicsContext().device, memory.Address(unit), 2 * Unit, false);
    }
    RuntimeSwitches::Assign(RuntimeSwitch::NoShadowOverlayCache, previous);
    for (const auto& overlay : overlays) Require(overlay.begin >= memory.Address(unit + 1), "unit shadow under CPU stores: an address read takes a unit the CPU stored into from the slab");
    results.Finish();
    const std::string how = cached ? " under an address read" : " under an address read without the overlay cache";
    memory.RequirePages(unit, 0, 4, Newer, "results before the CPU's page" + how);
    memory.RequirePages(unit, 4, 5, Cpu, "the CPU's page" + how);
    memory.RequirePages(unit, 5, Pages, Newer, "results after the CPU's page" + how);
}

int Run() {
    auto device = OpenVulkanTestDevice();
    if (!device) return VulkanTestSkipped;
    const Memory memory;
    const Results results(*device, memory);
    if (results.GraphicsContext().hostImportAlignment == 0 || !Graphics::UnitShadowEnabled()) {
        std::puts("skipped, host imports or unit shadows are unavailable");
        return VulkanTestSkipped;
    }
    {
        std::lock_guard gpu(AgcDriver::GuestMemory::GpuMutex());
        if (!HostImportsKeepWriteWatch(results.GraphicsContext())) return VulkanTestSkipped;
    }
    if (!AgcDriver::GuestMemory::Watched(memory.Address(0), MemoryBytes)) {
        std::puts("skipped, the host import of the memory is compared, not write-watched: unit shadows cover write-watched memory only");
        return VulkanTestSkipped;
    }
    int failures = 0;
    const auto check = [&](const auto& stores) {
        try {
            stores();
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            ++failures;
        }
    };
    check([&] { PublishesBesideAStore(results, memory); });
    check([&] { PublishesAroundStores(results, memory); });
    check([&] { DropsOverwrittenResults(results, memory); });
    check([&] { KeepsOlderResultsUnderNewerOnes(results, memory); });
    check([&] { LeavesReplacedResultsOut(results, memory); });
    check([&] { ReadsOverwrittenUnitsFromMemory(results, memory); });
    check([&] { KeepsResultsForAddressReads(results, memory, 12, true); });
    check([&] { KeepsResultsForAddressReads(results, memory, 15, false); });
    if (failures != 0) return 1;
    std::puts("unit shadow tests under CPU stores passed");
    return 0;
}

}

int main() {
    int result = 1;
    try {
        result = Run();
        LibcRunShutdown_nid_postfix();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return result;
}
