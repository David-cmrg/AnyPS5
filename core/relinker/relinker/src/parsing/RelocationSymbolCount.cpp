#include <relinker/parsing/RelocationSymbolCount.hpp>
#include <elfpatcher/general/ElfConstants.hpp>
#include <algorithm>
#include <cstring>
#include <optional>

namespace Relinker {

std::uint64_t ReadRelocationSymbolCount(
    const std::span<const std::uint8_t> bytes,
    const std::span<const Domain::ProgramHeader> headers,
    const std::span<const Domain::DynamicTag> tags) {
    using namespace Elfpatcher;
    const auto find = [&](const std::int64_t standard, const std::int64_t os) {
        std::optional<Domain::DynamicTag> result;
        for (const auto& tag : tags) {
            if (tag.Tag != standard && tag.Tag != os) continue;
            if (result && (result->Tag != tag.Tag || result->Value != tag.Value))
                throw Domain::RelinkerException("Conflicting relocation table tags");
            result = tag;
        }
        return result;
    };
    const auto fileOffset = [&](const Domain::DynamicTag& address, const std::uint64_t size) {
        const bool sce = address.Tag == DT_OS_RELA || address.Tag == DT_OS_JMPREL;
        bool hasSegment = false;
        for (const auto& header : headers) {
            if (header.Type != (sce ? PT_SCE_DYNLIBDATA : PT_LOAD)) continue;
            hasSegment = true;
            const auto base = sce ? 0 : header.MappedAddress;
            if (address.Value < base || address.Value - base > header.FileSize || size > header.FileSize - (address.Value - base)) continue;
            if (header.Offset > bytes.size() || header.FileSize > bytes.size() - header.Offset) continue;
            return header.Offset + (address.Value - base);
        }
        if (sce && !hasSegment && address.Value <= bytes.size() && size <= bytes.size() - address.Value) return address.Value;
        throw Domain::RelinkerException("Relocation table is not file-backed", address.Value);
    };
    std::uint64_t count = 0;
    const auto scan = [&](const std::optional<Domain::DynamicTag>& address, const std::optional<Domain::DynamicTag>& size) {
        if (!size || size->Value == 0) return;
        if (!address || size->Value % kRelaEntrySize != 0)
            throw Domain::RelinkerException("Incomplete or invalid relocation table");
        const auto begin = fileOffset(*address, size->Value);
        for (std::uint64_t offset = 0; offset < size->Value; offset += kRelaEntrySize) {
            std::uint64_t info = 0;
            std::memcpy(&info, bytes.data() + begin + offset + 8, sizeof(info));
            if (static_cast<std::uint32_t>(info) != R_X86_64_NONE)
                count = std::max(count, (info >> 32) + 1);
        }
    };
    scan(find(DT_RELA, DT_OS_RELA), find(DT_RELASZ, DT_OS_RELASZ));
    scan(find(DT_JMPREL, DT_OS_JMPREL), find(DT_PLTRELSZ, DT_OS_PLTRELSZ));
    return count;
}

}
