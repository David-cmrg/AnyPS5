#include "AddressBases.hpp"
#include <algorithm>
#include <optional>

namespace ShaderRecompiler {

namespace {

std::optional<AddressBaseWord> BaseWord(const IrValue* value, std::span<const std::uint32_t> userDataRegisters) {
    if (value == nullptr) return std::nullopt;
    value = value->Resolve();
    if (value->Opcode() == IrOpcode::GetUserData && value->ArgumentCount() != 0u && value->Argument(0) != nullptr) {
        const auto found = std::ranges::lower_bound(userDataRegisters, value->Argument(0)->Register().index);
        if (found == userDataRegisters.end() || *found != value->Argument(0)->Register().index) return std::nullopt;
        return AddressBaseWord{AddressBaseSource::ShaderData, static_cast<std::uint32_t>(found - userDataRegisters.begin())};
    }
    if (value->Opcode() == IrOpcode::ReadConst && value->ArgumentCount() == 2u && value->Argument(1) != nullptr) {
        const auto* slot = value->Argument(1)->Resolve();
        if (!slot->HasImmediate()) return std::nullopt;
        return AddressBaseWord{AddressBaseSource::FlattenedSrt, slot->ImmediateU32()};
    }
    return std::nullopt;
}

}

std::vector<AddressBase> CollectAddressBases(const IrProgram& program, std::span<const std::uint32_t> userDataRegisters) {
    std::vector<AddressBase> bases;
    if (!program.Info().usesDma) return bases;
    const auto& memory = program.Resources().memoryInfo;
    for (const auto& block : program.Blocks()) {
        for (const auto* instruction : block->Instructions()) {
            if (AddressOpcodeInfoOf(instruction->Opcode()).access == AddressAccess::None || instruction->ArgumentCount() == 0u || instruction->Argument(0) == nullptr) continue;
            const auto index = instruction->Flags<MemoryFlags>().index;
            if (index >= memory.size() || memory[index].planningOnly) continue;
            const auto* handle = instruction->Argument(0)->Resolve();
            if (handle->Opcode() != IrOpcode::GetAddressResource || handle->ArgumentCount() != 2u) continue;
            const auto low = BaseWord(handle->Argument(0), userDataRegisters);
            const auto high = BaseWord(handle->Argument(1), userDataRegisters);
            if (!low || !high) continue;
            const AddressBase base{*low, *high};
            if (std::ranges::find(bases, base) == bases.end()) bases.push_back(base);
        }
    }
    return bases;
}

}
