#ifndef RELINKER_PARSING_RELOCATIONSYMBOLCOUNT_HPP
#define RELINKER_PARSING_RELOCATIONSYMBOLCOUNT_HPP

#include <domain/Types.hpp>
#include <span>

namespace Relinker {

std::uint64_t ReadRelocationSymbolCount(
    std::span<const std::uint8_t> bytes,
    std::span<const Domain::ProgramHeader> headers,
    std::span<const Domain::DynamicTag> tags);

}

#endif
