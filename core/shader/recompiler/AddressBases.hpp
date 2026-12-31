#ifndef CORE_SHADER_RECOMPILER_ADDRESSBASES_HPP
#define CORE_SHADER_RECOMPILER_ADDRESSBASES_HPP

#include "IntermediateRepresentation/IrProgram.hpp"
#include "Recompiler.hpp"
#include <cstdint>
#include <span>
#include <vector>

namespace ShaderRecompiler {

[[nodiscard]] std::vector<AddressBase> CollectAddressBases(const IrProgram& program, std::span<const std::uint32_t> userDataRegisters);

}

#endif
