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
constexpr std::uint64_t Before = 5;

alignas(256) std::array<std::uint32_t, 6> CopyCode{0xe0300000u, 0x80000100u, 0xbf8c3f70u, 0xe0700000u, 0x80010100u, 0xbf810000u};

struct alignas(4096) Memory {
    alignas(256) std::array<std::uint64_t, 32> semaphore{};
    alignas(256) std::array<std::uint32_t, 64> output{};
};

Memory Shared;

struct Operation {
    const char* name;
    std::uint32_t control;
    std::uint64_t after;
};

constexpr std::array<Operation, 3> Operations{{
    {"a wait", 7u << 29u, Before - 1},
    {"an incrementing signal", 6u << 29u, Before + 1},
    {"a signal that writes 1", (6u << 29u) | (1u << 20u), 1}
}};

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

void CopyWithDispatch(std::vector<std::uint32_t>& words, const void* source, const void* destination) {
    const auto code = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(CopyCode.data()));
    SetShaderRegister(words, 0x20c, static_cast<std::uint32_t>(code >> 8u));
    SetShaderRegister(words, 0x20d, static_cast<std::uint32_t>(code >> 40u) & 0xffu);
    for (const std::uint32_t offset : {0x207u, 0x208u, 0x209u}) SetShaderRegister(words, offset, 1);
    SetShaderRegister(words, 0x212, 0);
    SetShaderRegister(words, 0x213, 8u << 1u);
    std::uint32_t offset = 0x240;
    for (const auto* buffer : {source, destination}) {
        for (const auto value : {Low(buffer), High(buffer) & 0xffffu, 4u, 0x31016facu}) SetShaderRegister(words, offset++, value);
    }
    words.insert(words.end(), {0xc0031500u, 1, 1, 1, 0x8041u});
}

void WaitForDispatches(std::vector<std::uint32_t>& words) {
    words.insert(words.end(), {0xc0004600u, 0x407u});
    words.insert(words.end(), {0xc0065800u, 0u, 0xffffffffu, 0xffu, 0u, 0u, 0xau, 0xc380u});
}

void Run(const Operation& operation, std::uint32_t round) {
    auto& semaphore = Shared.semaphore[round];
    auto& output = Shared.output[round];
    semaphore = Before;
    output = 0;
    std::vector<std::uint32_t> words;
    CopyWithDispatch(words, &semaphore, &output);
    WaitForDispatches(words);
    words.insert(words.end(), {0xc0023900u, Low(&semaphore), High(&semaphore), operation.control});
    Packet packet{words.data(), static_cast<std::uint32_t>(words.size()), 0, {}};
    Require(sceAgcDriverSubmitDcb(&packet) == 0, "graphics submit failed");
    AgcDriverWaitIdle_nid_postfix();
    const std::string name = operation.name;
    Require(semaphore == operation.after, name + " left " + std::to_string(semaphore) + " in a semaphore that held " + std::to_string(Before));
    Require(output == Before, "a finished dispatch before " + name + " read " + std::to_string(output) + " from a semaphore that held " + std::to_string(Before));
}

}

int main() {
    try {
        auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        device.reset();
        GuestAllocations::Mutation().Add(&Shared, sizeof(Shared), true, true, true);
        for (std::uint32_t round = 0; round < Rounds; ++round) {
            for (const auto& operation : Operations) Run(operation, round);
        }
        std::cout << "semaphore pending read tests passed\n";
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
