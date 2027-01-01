#include "prx/libkernel/include/Api.hpp"
#include "prx/libSceAgcDriver/Execution/include/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/Driver/Draw/DrawPipeline.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Texture.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using AgcDriver::DriverDetail::DrawPipeline;
constexpr std::uint32_t Side = 256;
constexpr std::uint32_t Format32UInt = 20;
constexpr std::uint32_t TileR64KBX = 0x1b;
constexpr std::uint32_t Type2D = 9;
constexpr std::uint32_t Stored = 0x12345678u;
constexpr std::size_t SurfaceBytes = 0x40000;
constexpr std::uint32_t Rounds = 3;
constexpr std::uint32_t LateWorkers = 50;
constexpr auto HeldCompletion = std::chrono::milliseconds(250);
constexpr auto Limit = std::chrono::seconds(6);

alignas(256) constexpr std::array<std::uint32_t, 7> StoreCode{
    0x7e040300, 0x7e060280, 0x7e0202ff, Stored, 0xf0200108, 0x00020102, 0xbf810000,
};
alignas(64) std::uint32_t Gate = 0;

void check(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error("idle store after completion: " + what);
}

std::vector<std::uint32_t> StoreThenWait(const std::uint32_t* texels, std::uint32_t gate) {
    const auto address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(texels));
    const std::array<std::uint32_t, 8> texture{
        static_cast<std::uint32_t>(address >> 8u),
        static_cast<std::uint32_t>((address >> 40u) & 0xffu) | (Format32UInt << 20u) | (((Side - 1u) & 3u) << 30u),
        ((Side - 1u) >> 2u) | ((Side - 1u) << 14u),
        0xfacu | (TileR64KBX << 20u) | (Type2D << 28u),
        0u, 0u, 0u, 0u,
    };
    std::vector<std::uint32_t> userData(16, 0u);
    std::copy(texture.begin(), texture.end(), userData.begin() + 8);
    std::vector<std::uint32_t> words;
    const auto registers = [&](const std::uint32_t first, const std::span<const std::uint32_t> values) {
        words.push_back(0xc0007600u | (static_cast<std::uint32_t>(values.size()) << 16u));
        words.push_back(first);
        words.insert(words.end(), values.begin(), values.end());
    };
    const std::array<std::uint32_t, 3> shape{8, 1, 1};
    registers(0x207, shape);
    const auto code = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(StoreCode.data()));
    const std::array<std::uint32_t, 2> program{static_cast<std::uint32_t>(code >> 8u), static_cast<std::uint32_t>(code >> 40u)};
    registers(0x20c, program);
    const std::array<std::uint32_t, 1> resource{static_cast<std::uint32_t>(userData.size()) << 1u};
    registers(0x213, resource);
    registers(0x240, userData);
    words.insert(words.end(), {0xc0031500u, 1, 1, 1, 0x41u});
    const auto at = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&Gate));
    words.insert(words.end(), {0xc0053c00u, 0x13u, static_cast<std::uint32_t>(at), static_cast<std::uint32_t>(at >> 32u), gate, 0xffffffffu, 0x19u});
    return words;
}

template <typename Done>
bool within(const Done& done, std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!done() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return done();
}

struct HeldCommitter {
    std::atomic<bool> reached{false};
    std::atomic<bool> release{false};
    void Queue() {
        DrawPipeline::Queue0().Enqueue([this] {
            reached.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::microseconds(100));
        }, {});
    }
    ~HeldCommitter() {
        release.store(true, std::memory_order_release);
        within([] { return DrawPipeline::Queue0().Outstanding() == 0; }, Limit);
    }
};

}

int main() {
    try {
        {
            const auto device = OpenVulkanTestDevice();
            if (!device) return VulkanTestSkipped;
        }
        std::vector<std::uint32_t> storage((SurfaceBytes + 0x10000u) / sizeof(std::uint32_t));
        struct ShutdownGuard {
            ~ShutdownGuard() { try { AgcDriverShutdown_nid_postfix(); } catch (...) {} }
        } shutdown;
        auto* texels = reinterpret_cast<std::uint32_t*>((reinterpret_cast<std::uintptr_t>(storage.data()) + 0xffffu) & ~std::uintptr_t{0xffffu});
        {
            GuestAllocations::Mutation mutation;
            mutation.Add(texels, SurfaceBytes, true, true, true);
            mutation.Add(&Gate, sizeof(Gate), true, true, true);
        }
        if (DrawPipeline::Depth() == 0) {
            std::puts("idle store after completion: draws are not pipelined, nothing completes behind the queue worker");
            return VulkanTestSkipped;
        }
        const auto pending = [] { return AgcDriver::Graphics::StorageTexture::AnyPending(); };
        std::uint32_t gate = 0;
        std::uint32_t lateWorkers = 0;
        for (std::uint32_t round = 0; round < Rounds;) {
            auto words = StoreThenWait(texels, ++gate);
            HeldCommitter held;
            const auto drainWaits = DrawPipeline::Queue0().DrainWaits();
            Packet packet{words.data(), static_cast<std::uint32_t>(words.size()), 0, {}};
            check(sceAgcDriverSubmitDcb(&packet) == 0, "submission failed");
            check(within(pending, Limit), "the dispatch left no storage results pending");
            check(within([] { return DrawPipeline::Queue0().Outstanding() == 0; }, Limit), "the draw committer did not empty before the wait");
            held.Queue();
            check(within([&] { return held.reached.load(std::memory_order_acquire); }, Limit), "the draw committer did not reach the held commit");
            std::atomic_ref<std::uint32_t>(Gate).store(gate, std::memory_order_release);
            const auto completionQueued = [] { return DrawPipeline::Queue0().Outstanding() >= 2; };
            const auto workerDrains = [&] { return DrawPipeline::Queue0().DrainWaits() != drainWaits; };
            check(within([&] { return completionQueued() || workerDrains(); }, Limit), "the submission's completion was not queued behind the held commit");
            if (!completionQueued()) {
                check(++lateWorkers <= LateWorkers, "the queue worker kept waiting for the held commit before its memory wait");
                held.release.store(true, std::memory_order_release);
                check(within([&] { return !pending(); }, Limit), "the idle store did not run after a submission whose worker was late");
                AgcDriverWaitIdle_nid_postfix();
                continue;
            }
            check(pending(), "the storage results were stored before the submission's completion was queued");
            check(!within([&] { return !pending(); }, HeldCompletion), "the idle store ran while the submission's completion was still queued on the draw committer");
            held.release.store(true, std::memory_order_release);
            check(within([&] { return !pending(); }, Limit), "the idle store did not run after the submission completed");
            AgcDriverWaitIdle_nid_postfix();
            check(std::find(texels, texels + SurfaceBytes / sizeof(std::uint32_t), Stored) != texels + SurfaceBytes / sizeof(std::uint32_t), "the idle store did not bring the results to guest memory");
            std::fill(texels, texels + SurfaceBytes / sizeof(std::uint32_t), 0u);
            ++round;
        }
        AgcDriverShutdown_nid_postfix();
        {
            GuestAllocations::Mutation mutation;
            mutation.Remove(texels);
            mutation.Remove(&Gate);
        }
        std::puts("idle store after completion tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
