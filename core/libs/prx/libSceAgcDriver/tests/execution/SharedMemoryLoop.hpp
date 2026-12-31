#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_TESTS_EXECUTION_SHAREDMEMORYLOOP_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_TESTS_EXECUTION_SHAREDMEMORYLOOP_HPP

#include <array>
#include <cstdint>
#include <vector>

namespace SharedMemoryLoop {

inline constexpr std::uint32_t LdsDwords = 384u;

inline std::vector<std::uint32_t> Caller(std::uint32_t lanes) {
    return {
        0xd8780500u, 0x00000000u, lanes == 64u ? 0x8f15860eu : 0x8f15850eu, 0x4a060015u, 0x34040682u, 0xe0301000u, 0x80000102u, 0xe0301000u, 0x80011402u, 0xbf8c3f70u, 0xe0701000u, 0x80010002u,
        0x7e300300u, 0xe0c85000u, 0x80011802u, 0xbf8c3f70u, 0xbbfd0000u, 0xbeaa047eu, 0xbe960380u, 0x36080083u, 0x4a080881u, 0x340a0084u, 0x7e0c02ffu, 0x00000400u,
        0x7e0e0280u, 0xd8340000u, 0x00000706u, 0xd8380100u, 0x00040105u, 0xd8340008u, 0x00000005u, 0xd8d80000u, 0x08000005u, 0xd8800004u, 0x09000405u, 0x7e1c0287u,
        0x36160081u, 0x7da41681u, 0xd8d80008u, 0x0e000005u, 0xbefe042au, 0x8f148416u, 0xf4080406u, 0xfa000270u, 0xbf8cc07fu, 0xf4240208u, 0x28000000u, 0xbf8cc07fu,
        0xd8d80000u, 0x01000005u, 0xbe8e0308u, 0xbe8f0309u, 0xbe8e210eu, 0xd8340000u, 0x00000105u, 0x7e140281u, 0xd8000000u, 0x00000a06u, 0xd8000004u, 0x00000405u,
        0x7e020280u, 0x80168116u, 0x7da20816u, 0xbf89ffe9u, 0xbefe042au, 0xd8d80000u, 0x01000005u, 0xd8dc0201u, 0x0a000005u, 0xd8d80000u, 0x0c000006u, 0xd8e80500u,
        0x0d000000u, 0x4a021101u, 0x4a021301u, 0x4a021501u, 0x4a021701u, 0x4a021901u, 0x4a021b01u, 0x4a021d01u, 0xe0301000u, 0x80011102u, 0xbf8c3f70u, 0x4a022901u,
        0x4a023101u, 0x4a022301u, 0xe0701000u, 0x80010102u, 0xbf810000u,
    };
}

inline const std::array<std::vector<std::uint32_t>, 3>& Callees() {
    static const std::array<std::vector<std::uint32_t>, 3> callees{{
        {0xd8d80008u, 0x0a000005u, 0x4a141481u, 0xd8340008u, 0x00000a05u, 0x4a020285u, 0xd8780500u, 0x00000100u, 0xbe80200eu},
        {0x4a0202c0u, 0xbe80200eu},
        {0x34020281u, 0xd8000008u, 0x00000405u, 0xbe80200eu},
    }};
    return callees;
}

inline std::uint32_t Expected(std::uint32_t input, std::uint32_t output, std::uint32_t lane, std::uint32_t lanes) {
    const auto calls = (lane & 3u) + 1u;
    auto value = input;
    auto calleeSlot = lane;
    auto byte = lane;
    for (std::uint32_t call = 0; call < calls; ++call) {
        switch (call % 3u) {
            case 0:
                value += 5u;
                ++calleeSlot;
                byte = value & 0xffu;
                break;
            case 1: value += 64u; break;
            default:
                value <<= 1u;
                calleeSlot += calls;
                break;
        }
    }
    const auto readBeforeLoop = input + calls + ((lane & 1u) != 0u ? lane : 7u);
    const auto callerSlot = 2u * calls + calls * calls;
    const auto callsOfGroup = lanes / 4u * 10u;
    const auto outputReads = output + lane + 2u * lane;
    return value + readBeforeLoop + callerSlot + calleeSlot + callsOfGroup + byte + outputReads;
}

}

#endif
