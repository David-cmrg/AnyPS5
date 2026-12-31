#include "prx/libSceAgcDriver/Execution/include/Driver/Driver.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace {

using AgcDriver::Graphics::Require;

constexpr std::byte Kept{0x40};
constexpr std::uint32_t Width = 64;
constexpr std::uint32_t Height = 4;
constexpr std::uint32_t Cells = 8;
constexpr std::uint32_t CellWidth = Width / Cells;
constexpr std::size_t TargetBytes = std::size_t{Width} * Height * 4;
constexpr std::uint32_t MaxIndices = 64;
constexpr std::uint32_t MaxRecords = 4;
constexpr std::size_t GuestBytes = 65536;
constexpr std::uint32_t Restart = 0xffffffffu;
constexpr std::uint32_t QuadList = 19;

alignas(256) constexpr std::array<std::uint32_t, 19> VertexCode{
    0x2c000a82u, 0x36020a83u, 0x2c040281u, 0x4a000500u, 0x4a020281u, 0xd5480001u, 0x02050301u, 0x7e000d00u, 0x7e020d01u, 0x100000ffu,
    0x3e800000u, 0x060000f3u, 0x06020301u, 0x060202f3u, 0x7e040280u, 0x7e0602f2u, 0xf80008cfu, 0x03020100u, 0xbf810000u,
};
alignas(256) constexpr std::array<std::uint32_t, 8> PixelCode{0x7e000200u, 0x7e020280u, 0xf800180fu, 0x00010100u, 0xbf810000u, 0xbf810000u, 0xbf810000u, 0xbf810000u};

struct Header {
    Shader shader{};
    ShaderUserData userData{};
};

alignas(8) Header VertexHeader{};
alignas(8) Header PixelHeader{};

struct alignas(256) Guest {
    std::array<std::byte, TargetBytes> target;
    std::array<std::byte, MaxIndices * 4> indices;
    std::array<std::uint32_t, MaxRecords * 5> records;
};

static_assert(sizeof(Guest) <= GuestBytes);
Guest* Memory = nullptr;

struct Record {
    std::uint32_t count;
    std::uint32_t first;
};

struct Case {
    std::string name;
    std::uint32_t primitive;
    std::vector<std::uint32_t> indices;
    std::vector<Record> records;
    std::uint32_t cells;
    std::uint32_t boundIndices = 0;
};

void Registered(Header& header, const std::uint32_t* code, std::size_t bytes, std::uint8_t type) {
    header.shader.file_header = 0x34333231u;
    header.shader.version = 0x18u;
    header.shader.header_size = sizeof(Header);
    header.shader.shader_size = static_cast<std::uint32_t>(bytes);
    header.shader.code = code;
    header.shader.type = type;
    header.shader.user_data = &header.userData;
    AgcDriverRegisterShader_nid_postfix(&header.shader);
}

void Append(std::vector<std::uint32_t>& commands, std::uint32_t opcode, std::initializer_list<std::uint32_t> payload) {
    commands.push_back(0xc0000000u | (static_cast<std::uint32_t>(payload.size() - 1) << 16u) | (opcode << 8u));
    commands.insert(commands.end(), payload);
}

std::uint32_t Low(std::uintptr_t address) {
    return static_cast<std::uint32_t>(address);
}

std::uint32_t High(std::uintptr_t address) {
    return static_cast<std::uint32_t>(address >> 32u);
}

std::vector<std::uint32_t> Commands(const Case& test, std::uint32_t indexSize) {
    const auto vertex = reinterpret_cast<std::uintptr_t>(VertexCode.data());
    const auto pixel = reinterpret_cast<std::uintptr_t>(PixelCode.data());
    const auto target = reinterpret_cast<std::uintptr_t>(Memory->target.data());
    const auto indices = reinterpret_cast<std::uintptr_t>(Memory->indices.data());
    const auto records = reinterpret_cast<std::uintptr_t>(Memory->records.data());
    const auto count = static_cast<std::uint32_t>(test.indices.size());
    const auto bound = test.boundIndices != 0 ? test.boundIndices : count;
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> context{
        {0x2d5, 0x2000},
        {0x1b6, 0}, {0x207, 0}, {0x200, 0}, {0x203, 0x800},
        {0x2dc, 0xaa00}, {0x2f8, 0}, {0x292, 2}, {0x293, 0},
        {0x80, 0}, {0x8d, 0}, {0x83, 0xffff}, {0x8c, 0xa},
        {0x2f9, 0x2d}, {0x313, 0x6000}, {0x30e, 0xffffffff}, {0x30f, 0xffffffff},
        {0x206, 0x43f}, {0x204, 0x80000}, {0x205, 0x240},
        {0x8e, 0xf}, {0x8f, 0xf}, {0x202, 0xcc0010},
        {0x1c4, 0}, {0x1c5, 9}, {0x1c3, 4}, {0x31c, 0x28028},
        {0x31b, 0}, {0x31d, 0}, {0x3b0, (63u << 14u) | 3u},
        {0x3b8, 0x9000000}, {0x1e0, 0}, {0x318, static_cast<std::uint32_t>(target >> 8u)}, {0x390, static_cast<std::uint32_t>(target >> 40u)},
        {0xc, 0}, {0xd, 0x40040},
        {0x81, 0x80000000}, {0x82, 0x40040},
        {0x90, 0x80000000}, {0x91, 0x40040},
        {0x94, 0x80000000}, {0x95, 0x40040},
        {0x10f, std::bit_cast<std::uint32_t>(32.0f)}, {0x110, std::bit_cast<std::uint32_t>(32.0f)},
        {0x111, std::bit_cast<std::uint32_t>(-2.0f)}, {0x112, std::bit_cast<std::uint32_t>(2.0f)},
        {0x113, std::bit_cast<std::uint32_t>(1.0f)}, {0x114, 0},
        {0xb4, 0}, {0xb5, std::bit_cast<std::uint32_t>(1.0f)},
        {0x2fe, 0}, {0x302, 0}, {0x306, 0}, {0x30a, 0}, {0x103, Restart},
    };
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> shader{
        {0xc8, static_cast<std::uint32_t>(vertex >> 8u)}, {0xc9, static_cast<std::uint32_t>(vertex >> 40u)}, {0x8b, 1u << 1u},
        {0x008, static_cast<std::uint32_t>(pixel >> 8u)}, {0x009, static_cast<std::uint32_t>(pixel >> 40u)}, {0x00b, 1u << 1u}, {0x00c, std::bit_cast<std::uint32_t>(1.0f)},
    };
    std::vector<std::uint32_t> commands;
    Append(commands, 0x79, {0x242, test.primitive});
    Append(commands, 0x79, {0x24a, 0});
    Append(commands, 0x79, {0x24b, 1});
    for (const auto& [offset, value] : context) Append(commands, 0x69, {offset, value});
    for (const auto& [offset, value] : shader) Append(commands, 0x76, {offset, value});
    Append(commands, 0x2a, {indexSize == 4 ? 1u : 0u});
    if (test.records.empty()) {
        Append(commands, 0x27, {bound, Low(indices), High(indices), count, 0});
        return commands;
    }
    Append(commands, 0x11, {1, Low(records), High(records)});
    Append(commands, 0x26, {Low(indices), High(indices)});
    Append(commands, 0x13, {bound});
    for (std::uint32_t record = 0; record < test.records.size(); ++record) Append(commands, 0x25, {record * 20u, 0, 0, 0});
    return commands;
}

void Fill(const Case& test, std::uint32_t indexSize) {
    Require(test.indices.size() <= MaxIndices && test.records.size() <= MaxRecords, "the test case does not fit its memory");
    Memory->target.fill(Kept);
    Memory->indices.fill(std::byte{0xff});
    for (std::size_t index = 0; index < test.indices.size(); ++index) std::memcpy(Memory->indices.data() + index * indexSize, &test.indices[index], indexSize);
    for (std::size_t record = 0; record < test.records.size(); ++record) {
        const std::array<std::uint32_t, 5> words{test.records[record].count, 1u, test.records[record].first, 0u, 0u};
        std::ranges::copy(words, Memory->records.begin() + static_cast<std::ptrdiff_t>(record * words.size()));
    }
}

void Check(const std::string& name, std::uint32_t cells) {
    for (std::uint32_t y = 0; y < Height; ++y) {
        for (std::uint32_t x = 0; x < Width; ++x) {
            const auto* pixel = Memory->target.data() + (std::size_t{y} * Width + x) * 4;
            const bool drawn = std::any_of(pixel, pixel + 4, [](std::byte value) { return value != Kept; });
            const bool expected = (cells >> (x / CellWidth) & 1u) != 0;
            Require(drawn == expected, name + ": pixel " + std::to_string(x) + ',' + std::to_string(y) + " in cell " + std::to_string(x / CellWidth) + (drawn ? " was drawn" : " is missing"));
        }
    }
}

void Run(const Case& test) {
    for (const std::uint32_t indexSize : {2u, 4u}) {
        const auto name = test.name + ", " + std::to_string(indexSize * 8u) + "-bit indices";
        auto commands = Commands(test, indexSize);
        for (const bool repeated : {false, true}) {
            Fill(test, indexSize);
            Packet packet{commands.data(), static_cast<std::uint32_t>(commands.size()), 0, {}};
            Require(sceAgcDriverSubmitDcb(&packet) == 0, name + ": the submission failed");
            AgcDriverWaitIdle_nid_postfix();
            Check(name + (repeated ? ", repeated" : ""), test.cells);
        }
    }
}

std::vector<std::uint32_t> Vertices(std::uint32_t primitive, std::uint32_t cell) {
    if (primitive == QuadList) return {cell * 4u, cell * 4u + 1u, cell * 4u + 2u, cell * 4u + 3u};
    return {cell * 4u, cell * 4u + 1u, cell * 4u + 3u};
}

std::vector<std::uint32_t> Joined(std::initializer_list<std::vector<std::uint32_t>> parts) {
    std::vector<std::uint32_t> joined;
    for (const auto& part : parts) joined.insert(joined.end(), part.begin(), part.end());
    return joined;
}

void ListsRestart(const std::string& kind, std::uint32_t primitive) {
    const auto cell = [&](std::uint32_t index) { return Vertices(primitive, index); };
    const auto corners = static_cast<std::uint32_t>(cell(0).size());
    Run({kind + " without a restart index", primitive, Joined({cell(1), cell(4)}), {}, 0x12u});
    Run({kind + " with a restart between two primitives", primitive, Joined({cell(1), {Restart}, cell(4)}), {}, 0x12u});
    const auto mixed = Joined({{0u, 1u, Restart}, cell(1), {8u, Restart, Restart}, cell(3), cell(5), {24u, 25u}});
    Run({kind + " with incomplete primitives before restarts and at the end", primitive, mixed, {}, 0x2au});
    Run({kind + " with only incomplete primitives", primitive, {0u, 1u, Restart, 4u, 5u, Restart}, {}, 0u});
    Run({kind + " with only restart indices", primitive, {Restart, Restart, Restart, Restart, Restart}, {}, 0u});
    Run({kind + " that reads zeros past the index buffer", primitive, Joined({{0u, 1u, Restart}, cell(6), cell(7)}), {}, 0x40u, 3u + corners});
    Run({"indirect " + kind + " over all indices", primitive, mixed, {{static_cast<std::uint32_t>(mixed.size()), 0u}}, 0x2au});
    Run({"indirect " + kind + " from the first restart index", primitive, mixed, {{corners + 2u, 2u}}, 0x02u});
    Run({"two indirect " + kind + " draws", primitive, mixed, {{corners + 3u, 0u}, {corners + 1u, 5u + corners}}, 0x0au});
    Run({"indirect " + kind + " without a complete primitive", primitive, mixed, {{4u, 0u}}, 0u});
}

}

int main() {
    try {
        {
            const auto device = OpenVulkanTestDevice();
            if (!device) return VulkanTestSkipped;
        }
        Memory = static_cast<Guest*>(::operator new(GuestBytes, std::align_val_t{GuestBytes}));
        {
            GuestAllocations::Mutation mutation;
            mutation.Add(Memory, GuestBytes, true, true, true);
        }
        Registered(VertexHeader, VertexCode.data(), sizeof(VertexCode), 2);
        Registered(PixelHeader, PixelCode.data(), sizeof(PixelCode), 1);
        ListsRestart("quad list", QuadList);
        ListsRestart("rectangle list", 7);
        ListsRestart("rectangle list of type 17", 17);
        AgcDriverShutdown_nid_postfix();
        std::puts("restart indices end the primitives of quad and rectangle lists in direct and indirect draws");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        AgcDriverShutdown_nid_postfix();
        return 1;
    }
}
