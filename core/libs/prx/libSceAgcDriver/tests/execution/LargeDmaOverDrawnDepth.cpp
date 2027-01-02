#include "prx/libSceAgcDriver/Execution/include/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "VulkanTestDevice.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;

constexpr std::uint32_t Width = 192;
constexpr std::uint32_t Height = 128;
constexpr std::uint32_t SetContextReg = 0x69u;
constexpr std::uint32_t SetShReg = 0x76u;
constexpr std::uint32_t SetUconfigReg = 0x79u;
constexpr std::uint32_t DrawIndexAutoHeader = 0xc0012d00u;
constexpr std::uint32_t DepthTestAlwaysAndWrite = 0x76u;
constexpr std::uint32_t Z64KBX = 24u << 4u;
constexpr std::uint32_t FillWord = 0x3e56992eu;
constexpr std::uint32_t Before = 0xc7c7c7c7u;
constexpr std::size_t Block = 65536;
constexpr std::size_t HeapBytes = 8 * Block;
constexpr std::size_t PlaneAt = 2 * Block;

struct PlaneFormat {
    std::uint32_t info;
    std::uint32_t drawnWord;
    std::size_t bytes;
    const char* name;
};

constexpr std::array<PlaneFormat, 2> Formats{{
    {3u | Z64KBX, std::bit_cast<std::uint32_t>(0.25f), 2 * Block, "32-bit"},
    {1u | Z64KBX, 0x40004000u, Block, "16-bit"},
}};

struct Dma {
    std::string name;
    std::size_t destination;
    std::size_t bytes;
    std::optional<std::size_t> source;
};

std::byte* Heap = nullptr;
std::byte* Copied = nullptr;
std::byte* ColorMemory = nullptr;

alignas(256) constexpr std::array<std::uint32_t, 6> VertexCode{
    0xe0382000, 0x80020005, 0xbf8c3f70, 0xf80008cf, 0x03020100, 0xbf810000,
};

alignas(256) constexpr std::array<std::uint32_t, 7> PixelCode{
    0x7e0002f2, 0x7e0202f2, 0x7e0402f2, 0x7e0602f2, 0xf800080f, 0x03020100, 0xbf810000,
};

struct RegisteredShader {
    Shader shader;
    ShaderUserData userData;
};
RegisteredShader VertexShader{};
RegisteredShader PixelShader{};

alignas(16) constexpr std::array<std::array<float, 4>, 3> Vertices{{{-3.0f, -1.0f, 0.25f, 1.0f}, {1.0f, -1.0f, 0.25f, 1.0f}, {1.0f, 3.0f, 0.25f, 1.0f}}};

const std::vector<std::pair<std::uint32_t, std::uint32_t>> ContextBaseline{
    {0x2d5, 0x2000},
    {0x1b6, 0}, {0x200, 0}, {0x203, 0x800},
    {0x2dc, 0xaa00}, {0x2f8, 0}, {0x292, 2}, {0x293, 0},
    {0x80, 0}, {0x8d, 0}, {0x83, 0xffff}, {0x8c, 0xa},
    {0x2f9, 0x2d}, {0x313, 0x6000}, {0x30e, 0xffffffff}, {0x30f, 0xffffffff},
    {0x206, 0x43f}, {0x204, 0x80000}, {0x205, 0x240},
    {0x8e, 0xf}, {0x8f, 0xf}, {0x202, 0xcc0010},
    {0x1c4, 0}, {0x1c5, 9}, {0x1c3, 4}, {0x31c, 0x28028},
    {0x31b, 0}, {0x31d, 0}, {0x3b8, 0x9000000}, {0x1e0, 0},
    {0xc, 0},
    {0x81, 0x80000000}, {0x90, 0x80000000}, {0x94, 0x80000000},
    {0xb4, 0}, {0xb5, std::bit_cast<std::uint32_t>(1.0f)}, {0x114, 0}, {0x113, std::bit_cast<std::uint32_t>(1.0f)},
};

std::byte* AllocateWatched(std::size_t bytes) {
#ifdef _WIN32
    void* block = GuestArena::GuestArenaAllocate_nid_postfix(bytes, Block);
    GuestArena::GuestArenaCommit_nid_postfix(block, bytes, PAGE_READWRITE, bytes);
#else
    void* raw = mmap(nullptr, bytes + Block, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) throw std::runtime_error("cannot map the watched block");
    const auto begin = reinterpret_cast<std::uintptr_t>(raw);
    const auto aligned = (begin + Block - 1) & ~static_cast<std::uintptr_t>(Block - 1);
    if (aligned != begin) munmap(raw, aligned - begin);
    if (aligned + bytes != begin + bytes + Block) munmap(reinterpret_cast<void*>(aligned + bytes), begin + Block - aligned);
    void* block = reinterpret_cast<void*>(aligned);
    GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(block, bytes);
#endif
    GuestAllocations::Mutation().Add(block, bytes, true, true, true);
    return static_cast<std::byte*>(block);
}

void Register(RegisteredShader& registered, const void* code, std::uint32_t bytes, std::uint8_t type) {
    registered.shader.file_header = 0x34333231u;
    registered.shader.version = 0x18u;
    registered.shader.user_data = &registered.userData;
    registered.shader.code = code;
    registered.shader.header_size = sizeof(RegisteredShader);
    registered.shader.shader_size = bytes;
    registered.shader.type = type;
    AgcDriverRegisterShader_nid_postfix(&registered.shader);
}

std::array<std::uint32_t, 4> BufferDescriptor(const void* data, std::uint32_t stride, std::uint32_t count) {
    const auto address = reinterpret_cast<std::uintptr_t>(data);
    return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>((address >> 32u) & 0xffffu) | (stride << 16u), count, 0x01016facu};
}

void SetRegister(std::vector<std::uint32_t>& words, std::uint32_t opcode, std::uint32_t offset, std::uint32_t value) {
    words.push_back(0xc0010000u | (opcode << 8u));
    words.push_back(offset);
    words.push_back(value);
}

void Submit(const std::vector<std::uint32_t>& words, const char* what) {
    Packet packet{const_cast<std::uint32_t*>(words.data()), static_cast<std::uint32_t>(words.size()), 0, {}};
    Require(sceAgcDriverSubmitDcb(&packet) == 0, std::string("the submission failed for ") + what);
}

std::uint64_t AddressOf(const void* memory) { return reinterpret_cast<std::uintptr_t>(memory); }

void DrawDepth(const PlaneFormat& format) {
    std::vector<std::uint32_t> words;
    const auto context = [&](std::uint32_t offset, std::uint32_t value) { SetRegister(words, SetContextReg, offset, value); };
    const auto shader = [&](std::uint32_t offset, std::uint32_t value) { SetRegister(words, SetShReg, offset, value); };
    for (const auto& [offset, value] : ContextBaseline) context(offset, value);
    const auto plane = AddressOf(Heap + PlaneAt);
    const auto low = static_cast<std::uint32_t>(plane >> 8u);
    const auto high = static_cast<std::uint32_t>(plane >> 40u);
    const std::array<std::pair<std::uint32_t, std::uint32_t>, 14> depth{{
        {0x000, 0}, {0x002, 0}, {0x005, 0}, {0x007, ((Height - 1u) << 16u) | (Width - 1u)}, {0x00a, 0}, {0x00b, 0},
        {0x010, format.info}, {0x011, 0}, {0x012, low}, {0x014, low}, {0x01a, high}, {0x01c, high}, {0x01e, 0}, {0x200, DepthTestAlwaysAndWrite},
    }};
    for (const auto& [offset, value] : depth) context(offset, value);
    const auto color = AddressOf(ColorMemory);
    context(0x207, 0u);
    context(0x318, static_cast<std::uint32_t>(color >> 8u));
    context(0x390, static_cast<std::uint32_t>(color >> 40u));
    context(0x3b0, ((Width - 1u) << 14u) | (Height - 1u));
    context(0x10f, std::bit_cast<std::uint32_t>(Width / 2.0f));
    context(0x110, std::bit_cast<std::uint32_t>(Width / 2.0f));
    context(0x111, std::bit_cast<std::uint32_t>(-(Height / 2.0f)));
    context(0x112, std::bit_cast<std::uint32_t>(Height / 2.0f));
    for (const std::uint32_t offset : {0x00du, 0x082u, 0x091u, 0x095u}) context(offset, (Height << 16u) | Width);
    SetRegister(words, SetUconfigReg, 0x242, 4u);
    const auto pixel = AddressOf(PixelCode.data());
    const auto vertex = AddressOf(VertexCode.data());
    shader(0x008, static_cast<std::uint32_t>(pixel >> 8u));
    shader(0x009, static_cast<std::uint32_t>(pixel >> 40u));
    shader(0x00b, 0u);
    shader(0x0c8, static_cast<std::uint32_t>(vertex >> 8u));
    shader(0x0c9, static_cast<std::uint32_t>(vertex >> 40u));
    shader(0x08b, 4u << 1u);
    const auto descriptor = BufferDescriptor(Vertices.data(), sizeof(Vertices[0]), static_cast<std::uint32_t>(Vertices.size()));
    for (std::uint32_t i = 0; i < descriptor.size(); ++i) shader(0x08c + i, descriptor[i]);
    words.insert(words.end(), {DrawIndexAutoHeader, static_cast<std::uint32_t>(Vertices.size()), 2u});
    Submit(words, "the depth draw");
}

void SubmitDma(const Dma& dma, const std::byte* destinationBase, const char* what) {
    const auto destination = AddressOf(destinationBase + dma.destination);
    const auto source = dma.source ? AddressOf(Heap + *dma.source) : std::uint64_t{FillWord};
    Submit({0xc0055000u, dma.source ? 0u : 2u << 29u, static_cast<std::uint32_t>(source), static_cast<std::uint32_t>(source >> 32u),
            static_cast<std::uint32_t>(destination), static_cast<std::uint32_t>(destination >> 32u), static_cast<std::uint32_t>(dma.bytes)}, what);
}

std::vector<std::uint32_t> ReadHeap() {
    for (std::size_t block = 0; block < HeapBytes; block += Block) SubmitDma({{}, block, Block, block}, Copied, "the copy of the memory");
    AgcDriverWaitIdle_nid_postfix();
    std::vector<std::uint32_t> words(HeapBytes / sizeof(std::uint32_t));
    AgcDriver::GuestMemory::Read(AddressOf(Copied), std::as_writable_bytes(std::span(words)));
    return words;
}

std::vector<std::uint32_t> Run(const PlaneFormat& format, const Dma* dma) {
    std::vector<std::uint32_t> initial(HeapBytes / sizeof(std::uint32_t), Before);
    for (std::size_t word = (PlaneAt + format.bytes) / sizeof(std::uint32_t); word < initial.size(); ++word) initial[word] = static_cast<std::uint32_t>(word);
    std::memcpy(Heap, initial.data(), HeapBytes);
    DrawDepth(format);
    if (dma != nullptr) SubmitDma(*dma, Heap, dma->name.c_str());
    return ReadHeap();
}

void TestDma(const PlaneFormat& format, const std::vector<std::uint32_t>& drawn, const Dma& dma) {
    constexpr std::size_t wordBytes = sizeof(std::uint32_t);
    auto expected = drawn;
    const auto first = dma.destination / wordBytes;
    for (std::size_t word = 0; word < dma.bytes / wordBytes; ++word) expected[first + word] = dma.source ? drawn[*dma.source / wordBytes + word] : FillWord;
    const auto found = Run(format, &dma);
    std::size_t lost = 0;
    std::size_t wrong = 0;
    for (std::size_t word = 0; word < found.size(); ++word) {
        if (found[word] == expected[word]) continue;
        ++(expected[word] == format.drawnWord ? lost : wrong);
    }
    Require(lost == 0 && wrong == 0, std::string(dma.name) + " at a drawn " + format.name + " depth plane lost " + std::to_string(lost) + " drawn words and left " + std::to_string(wrong) + " other words wrong");
}

void TestFormat(const PlaneFormat& format) {
    const auto planeEnd = PlaneAt + format.bytes;
    const auto drawn = Run(format, nullptr);
    const auto covered = static_cast<std::size_t>(std::ranges::count(drawn, format.drawnWord));
    const auto texels = static_cast<std::size_t>(Width) * Height * format.bytes / (2u * Block);
    Require(covered == texels, std::string("the ") + format.name + " depth draw covers " + std::to_string(covered) + " words, expected " + std::to_string(texels));
    const std::array<Dma, 7> transfers{{
        {"a fill of 64 KiB and 4 bytes that ends in it", PlaneAt + 1024 - Block - 4, Block + 4, std::nullopt},
        {"a fill of 64 KiB and 4 bytes that starts in it", planeEnd - 1024, Block + 4, std::nullopt},
        {"a fill of 64 KiB and 16 bytes from an address that is no multiple of 16", planeEnd - 1020, Block + 16, std::nullopt},
        {"a copy of 68 KiB over its own source into it", planeEnd - 1024, Block + 4096, planeEnd + 1024},
        {"a copy of 68 KiB over its own source out of it", planeEnd + 1024, Block + 4096, planeEnd - Block},
        {"a copy of 4 KiB over its own source inside it", PlaneAt + 2048, 4096, PlaneAt},
        {"a copy of 64 KiB over its own source out of it", planeEnd - 2048, Block, planeEnd - Block},
    }};
    for (const auto& dma : transfers) TestDma(format, drawn, dma);
}

}

int main() {
#ifdef _WIN32
    _putenv_s("APS5_NO_IDLE_STORE", "1");
#else
    setenv("APS5_NO_IDLE_STORE", "1", 1);
#endif
    try {
        {
            const auto device = OpenVulkanTestDevice();
            if (!device) return VulkanTestSkipped;
        }
        Heap = AllocateWatched(HeapBytes);
        Copied = AllocateWatched(HeapBytes);
        ColorMemory = AllocateWatched(2 * Block);
        Register(VertexShader, VertexCode.data(), sizeof(VertexCode), 2);
        Register(PixelShader, PixelCode.data(), sizeof(PixelCode), 1);
        for (const auto& format : Formats) TestFormat(format);
        std::puts("large DMA over drawn depth tests passed");
        AgcDriverShutdown_nid_postfix();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        AgcDriverShutdown_nid_postfix();
        return 1;
    }
}
