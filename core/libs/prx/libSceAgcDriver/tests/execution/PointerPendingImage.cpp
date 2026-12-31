#include "VulkanTestDevice.hpp"
#include "prx/libSceAgcDriver/Execution/include/Driver.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include <array>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr std::uint32_t Rounds = 4;
constexpr std::uint32_t Lanes = 32;
constexpr std::uint32_t Texels = 64;
constexpr std::uint32_t RowTexels = 64;
constexpr std::uint32_t Rows = 64;
constexpr std::uint32_t BesideRow = 8;
constexpr std::uint32_t Old = 0xdeadbeefu;

alignas(256) std::array<std::uint32_t, 8> StoreImageCode{0x8f6a8509u, 0x4a00006au, 0x2c060086u, 0x360400bfu, 0x4a020008u, 0xf0201108u, 0x00000102u, 0xbf810000u};
alignas(256) std::array<std::uint32_t, 8> CopyCode{0x8f6a8504u, 0x4a00006au, 0x34000082u, 0xdc308000u, 0x01000000u, 0xdc708000u, 0x00020100u, 0xbf810000u};
alignas(256) std::array<std::uint32_t, 10> TableCopyCode{0x8f6a8502u, 0x4a00006au, 0xf4080100u, 0xfa000000u, 0x34000082u, 0xdc308000u, 0x01040000u, 0xdc708000u, 0x00060100u, 0xbf810000u};

struct alignas(4096) Memory {
    alignas(4096) std::array<std::array<std::uint32_t, RowTexels * Rows>, 4> images{};
    alignas(4096) std::array<std::uint32_t, Texels> source{};
    alignas(256) std::array<std::uint32_t, Texels> output{};
    alignas(256) std::array<std::uint32_t, 4> table{};
};

Memory Shared;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::uint32_t Low(const void* pointer) {
    return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(pointer));
}

std::uint32_t High(const void* pointer) {
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(pointer)) >> 32u);
}

void SetShaderRegister(std::vector<std::uint32_t>& words, std::uint32_t offset, std::uint32_t value) {
    words.insert(words.end(), {0xc0017600u, offset, value});
}

void Dispatch(std::vector<std::uint32_t>& words, const std::uint32_t* program, std::initializer_list<std::uint32_t> userData) {
    const auto code = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(program));
    SetShaderRegister(words, 0x20c, static_cast<std::uint32_t>(code >> 8u));
    SetShaderRegister(words, 0x20d, static_cast<std::uint32_t>(code >> 40u) & 0xffu);
    SetShaderRegister(words, 0x207, Lanes);
    SetShaderRegister(words, 0x208, 1);
    SetShaderRegister(words, 0x209, 1);
    SetShaderRegister(words, 0x212, 0);
    SetShaderRegister(words, 0x213, (static_cast<std::uint32_t>(userData.size()) << 1u) | 0x80u);
    std::uint32_t offset = 0x240;
    for (const auto value : userData) SetShaderRegister(words, offset++, value);
    words.insert(words.end(), {0xc0031500u, Texels / Lanes, 1, 1, 0x8041u});
}

void StoreImage(std::vector<std::uint32_t>& words, const std::uint32_t* image, std::uint32_t first) {
    const auto address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(image)) >> 8u;
    const auto base = static_cast<std::uint32_t>(address);
    const auto format = static_cast<std::uint32_t>(address >> 32u) | (20u << 20u) | (((RowTexels - 1u) & 3u) << 30u);
    const auto extent = ((RowTexels - 1u) >> 2u) | ((Rows - 1u) << 14u) | (1u << 31u);
    Dispatch(words, StoreImageCode.data(), {base, format, extent, 0x90000204u, 0u, 0u, 0u, 0u, first});
}

void WaitForDispatches(std::vector<std::uint32_t>& words) {
    words.insert(words.end(), {0xc0004600u, 0x407u});
    words.insert(words.end(), {0xc0065800u, 0u, 0xffffffffu, 0xffu, 0u, 0u, 0xau, 0xc380u});
}

void Copy(std::vector<std::uint32_t>& words, const std::uint32_t* source, const std::uint32_t* destination) {
    Dispatch(words, CopyCode.data(), {Low(source), High(source), Low(destination), High(destination)});
}

void Submit(std::vector<std::uint32_t>& words) {
    Packet packet{words.data(), static_cast<std::uint32_t>(words.size()), 0, {}};
    Require(sceAgcDriverSubmitDcb(&packet) == 0, "graphics submit failed");
    AgcDriverWaitIdle_nid_postfix();
}

void Expect(const std::uint32_t* words, std::uint32_t count, std::uint32_t first, const std::string& name) {
    for (std::uint32_t index = 0; index < count; ++index) {
        if (words[index] != first + index) throw std::runtime_error(name + ": dword " + std::to_string(index) + " is " + std::to_string(words[index]) + ", expected " + std::to_string(first + index));
    }
}

void Reset(std::uint32_t round) {
    for (auto& image : Shared.images) image.fill(Old);
    Shared.output.fill(Old);
    for (std::uint32_t index = 0; index < Texels; ++index) Shared.source[index] = 0x50000u + round * 0x1000u + index;
}

void Run(std::uint32_t round) {
    const auto first = 0x10000u + round * 0x100u;
    const auto sourceFirst = 0x50000u + round * 0x1000u;
    const auto* image = Shared.images[round % Shared.images.size()].data();

    Reset(round);
    std::vector<std::uint32_t> words;
    StoreImage(words, image, first);
    WaitForDispatches(words);
    Copy(words, image, Shared.output.data());
    Submit(words);
    Expect(Shared.output.data(), Texels, first, "a load through a user data pointer after an image store");
    Expect(image, Texels, first, "an image read through a user data pointer");

    Reset(round);
    Shared.table = {Low(image), High(image), Low(Shared.output.data()), High(Shared.output.data())};
    words.clear();
    StoreImage(words, image, first);
    WaitForDispatches(words);
    Dispatch(words, TableCopyCode.data(), {Low(Shared.table.data()), High(Shared.table.data())});
    Submit(words);
    Expect(Shared.output.data(), Texels, first, "a load through a table pointer after an image store");
    Expect(image, Texels, first, "an image read through a table pointer");

    Reset(round);
    words.clear();
    StoreImage(words, image, first);
    WaitForDispatches(words);
    Copy(words, Shared.source.data(), image + Texels / 2u);
    Submit(words);
    Expect(image, Texels / 2u, first, "the texels before a store through a pointer into the image");
    Expect(image + Texels / 2u, Texels, sourceFirst, "a store through a pointer into the image");

    Reset(round);
    words.clear();
    StoreImage(words, image, first);
    Copy(words, Shared.source.data(), image + BesideRow * RowTexels);
    Submit(words);
    Expect(image, Texels, first, "the texels an unordered store through a pointer leaves alone");
    Expect(image + BesideRow * RowTexels, Texels, sourceFirst, "an unordered store through a pointer into another row");
}

}

int main() {
    try {
        auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        device.reset();
        GuestAllocations::Mutation().Add(&Shared, sizeof(Shared), true, true, true);
        for (std::uint32_t round = 0; round < Rounds; ++round) Run(round);
        std::cout << "pointer pending image tests passed\n";
        AgcDriverShutdown_nid_postfix();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        try {
            AgcDriverShutdown_nid_postfix();
        } catch (const std::exception& shutdownError) {
            std::cerr << shutdownError.what() << '\n';
        }
        return 1;
    }
}
