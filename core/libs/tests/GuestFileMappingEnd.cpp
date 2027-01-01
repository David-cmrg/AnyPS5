#include "prx/libkernel/include/Api.hpp"
#include "prx/libc/include/Api.hpp"
#include "prx/libc/include/general/VabiMacros.hpp"
#include "prx/libkernel/KernelErrors.hpp"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <source_location>
#include <string>
#include <vector>

namespace {
constexpr std::size_t Page = 0x4000;
constexpr int Read = 1;
constexpr int ReadWrite = 3;
constexpr int Shared = 1;
constexpr int Private = 2;
constexpr int Fault = 14;
constexpr int CreateReadWrite = 0x202;

void Require(bool condition, std::source_location location = std::source_location::current()) {
    if (condition) return;
    std::fprintf(stderr, "file mapping end check failed at line %u\n", static_cast<unsigned>(location.line()));
    std::abort();
}

unsigned char ByteAt(std::size_t offset) {
    return static_cast<unsigned char>(offset % 251 + 1);
}

std::vector<unsigned char> Bytes(std::size_t offset, std::size_t count) {
    std::vector<unsigned char> bytes(count);
    for (std::size_t index = 0; index < count; ++index) bytes[index] = ByteAt(offset + index);
    return bytes;
}

class TemporaryFile {
public:
    explicit TemporaryFile(std::size_t bytes) : _path("anyps5-file-mapping-end-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".bin"), _descriptor(open_nid_postfix(_path.c_str(), CreateReadWrite, 0600)) {
        Require(_descriptor >= 0);
        const auto content = Bytes(0, bytes);
        Require(bytes == 0 || sceKernelPwrite(_descriptor, content.data(), bytes, 0) == static_cast<std::int64_t>(bytes));
    }
    ~TemporaryFile() {
        Require(close_nid_postfix(_descriptor) == 0);
        std::filesystem::remove(_path);
    }
    TemporaryFile(const TemporaryFile&) = delete;
    TemporaryFile& operator=(const TemporaryFile&) = delete;
    int Descriptor() const { return _descriptor; }
    const char* Path() const { return _path.c_str(); }
    std::size_t Size() const { return static_cast<std::size_t>(std::filesystem::file_size(_path)); }

private:
    std::string _path;
    int _descriptor;
};

class Mapping {
public:
    Mapping(int descriptor, std::size_t bytes, int protection, int kind, std::int64_t offset = 0) : _address(static_cast<unsigned char*>(mmap_nid_postfix(nullptr, bytes, protection, kind, descriptor, offset))), _bytes(bytes) {
        Require(_address != reinterpret_cast<void*>(static_cast<std::uintptr_t>(-1)));
    }
    ~Mapping() { Require(munmap_nid_postfix(_address, _bytes) == 0); }
    Mapping(const Mapping&) = delete;
    Mapping& operator=(const Mapping&) = delete;
    unsigned char* Address() const { return _address; }
    volatile unsigned char& operator[](std::size_t offset) const { return _address[offset]; }

private:
    unsigned char* _address;
    std::size_t _bytes;
};

bool Readable(const TemporaryFile& sink, const void* address, std::size_t bytes) {
    const auto written = sceKernelPwrite(sink.Descriptor(), address, bytes, 0);
    Require(written == static_cast<std::int64_t>(bytes) || written == SCE_KERNEL_ERROR_EFAULT);
    return written >= 0;
}

void CheckContent(const Mapping& mapping, std::size_t first, std::size_t fileBytes, std::size_t pages) {
    for (std::size_t at = 0; at < pages * Page; ++at) Require(mapping[at] == (first + at < fileBytes ? ByteAt(first + at) : 0));
}

void CheckRestOfThePage(std::size_t fileBytes) {
    const TemporaryFile file(fileBytes);
    const TemporaryFile sink(0);
    const std::size_t pages = (fileBytes + Page - 1) / Page;
    for (const int kind : {Shared, Private}) {
        for (const int protection : {Read, ReadWrite}) {
            const Mapping mapping(file.Descriptor(), (pages + 2) * Page, protection, kind);
            CheckContent(mapping, 0, fileBytes, pages);
            Require(Readable(sink, mapping.Address(), pages * Page));
            Require(!Readable(sink, mapping.Address() + pages * Page, 1));
            Require(!Readable(sink, mapping.Address() + (pages + 1) * Page, 1));
            if (protection == Read) continue;
            const std::size_t last = pages * Page - 1;
            const unsigned char original = mapping[last];
            mapping[last] = 0x5a;
            Require(mapping[last] == 0x5a);
            Require(mprotect_nid_postfix(mapping.Address(), pages * Page, Read) == 0);
            Require(Readable(sink, mapping.Address(), pages * Page));
            *__error_nid_postfix() = 0;
            Require(pread_nid_postfix(file.Descriptor(), mapping.Address() + last, 1, 0) == -1 && *__error_nid_postfix() == Fault);
            Require(mprotect_nid_postfix(mapping.Address(), pages * Page, ReadWrite) == 0);
            Require(pread_nid_postfix(sink.Descriptor(), mapping.Address() + last, 1, 0) == 1 && mapping[last] == ByteAt(0));
            mapping[last] = original;
        }
        const Mapping lastPage(file.Descriptor(), Page, Read, kind, static_cast<std::int64_t>((pages - 1) * Page));
        if (kind == Private) CheckContent(lastPage, (pages - 1) * Page, fileBytes, 1);
    }
    Require(file.Size() == fileBytes);
}

#ifdef __linux__
template<typename Grow>
void CheckGrowth(const Grow& grow) {
    constexpr std::size_t before = Page + 0x10;
    constexpr std::size_t middle = Page + 0x1800;
    constexpr std::size_t after = Page * 2;
    for (const int kind : {Shared, Private}) {
        const TemporaryFile file(before);
        const Mapping whole(file.Descriptor(), Page * 3, ReadWrite, kind);
        const Mapping last(file.Descriptor(), Page, Read, kind, Page);
        Require(mprotect_nid_postfix(whole.Address() + Page, Page, Read) == 0);
        {
            const Mapping gone(file.Descriptor(), Page * 2, Read, kind);
            Require(gone[Page * 2 - 1] == 0);
        }
        grow(file, before, middle);
        Require(file.Size() == middle);
        for (const auto at : {before, middle - 1}) Require(whole[at] != 0 && whole[at] == last[at - Page]);
        for (const auto at : {middle, after - 1}) Require(whole[at] == 0 && last[at - Page] == 0);
        *__error_nid_postfix() = 0;
        Require(pread_nid_postfix(file.Descriptor(), whole.Address() + middle - 1, 1, 0) == -1 && *__error_nid_postfix() == Fault);
        grow(file, middle, after + 1);
        for (std::size_t at = before; at < after; ++at) Require(whole[at] == ByteAt(at) && last[at - Page] == ByteAt(at));
        Require(whole[after] == ByteAt(after));
        if (kind == Private) continue;
        Require(mprotect_nid_postfix(whole.Address() + Page, Page, ReadWrite) == 0);
        whole[after - 1] = 0x5a;
        unsigned char stored = 0;
        Require(sceKernelPread(file.Descriptor(), &stored, 1, after - 1) == 1 && stored == 0x5a && last[Page - 1] == 0x5a);
    }
}

void CheckGrowthRoutes() {
    CheckGrowth([](const TemporaryFile& file, std::size_t from, std::size_t to) {
        const auto bytes = Bytes(from, to - from);
        Require(sceKernelPwrite(file.Descriptor(), bytes.data(), bytes.size(), static_cast<std::int64_t>(from)) == static_cast<std::int64_t>(bytes.size()));
    });
    CheckGrowth([](const TemporaryFile& file, std::size_t from, std::size_t to) {
        const auto bytes = Bytes(from, to - from);
        Require(lseek_nid_postfix(file.Descriptor(), static_cast<std::int64_t>(from), 0) == static_cast<std::int64_t>(from));
        Require(write_nid_postfix(file.Descriptor(), reinterpret_cast<const char*>(bytes.data()), static_cast<std::int64_t>(bytes.size())) == static_cast<std::int64_t>(bytes.size()));
    });
    CheckGrowth([](const TemporaryFile& file, std::size_t from, std::size_t to) {
        auto bytes = Bytes(from, to - from);
        const KernelIovec parts[2] = {{bytes.data(), 1}, {bytes.data() + 1, bytes.size() - 1}};
        Require(sceKernelPwritev(file.Descriptor(), parts, 2, static_cast<std::int64_t>(from)) == static_cast<std::int64_t>(bytes.size()));
    });
    CheckGrowth([](const TemporaryFile& file, std::size_t from, std::size_t to) {
        auto bytes = Bytes(from, to - from);
        KernelAioRwRequest request{};
        request.offset = static_cast<std::int64_t>(from);
        request.nbyte = bytes.size();
        request.buf = bytes.data();
        KernelAioResult done{};
        request.result = &done;
        request.fd = file.Descriptor();
        std::int32_t id = 0;
        Require(sceKernelAioSubmitWriteCommands(&request, 1, 3, &id) == 0);
        std::int32_t state = 0;
        Require(sceKernelAioWaitRequest(id, &state, nullptr) == 0);
        Require(done.return_value == static_cast<std::int64_t>(bytes.size()));
        Require(sceKernelAioDeleteRequest(id, &state) == 0);
    });
}

void CheckPrivateBytesStay() {
    const TemporaryFile file(0x10);
    const Mapping written(file.Descriptor(), Page, ReadWrite, Private);
    const Mapping untouched(file.Descriptor(), Page, ReadWrite, Private);
    written[Page - 1] = 0x5a;
    const auto bytes = Bytes(0x10, Page - 0x10);
    Require(sceKernelPwrite(file.Descriptor(), bytes.data(), bytes.size(), 0x10) == static_cast<std::int64_t>(bytes.size()));
    Require(written[Page - 1] == 0x5a && written[Page - 2] == 0);
    Require(untouched[Page - 1] == ByteAt(Page - 1));
    written[Page - 2] = 0x5b;
    Require(sceKernelFtruncate(file.Descriptor(), Page * 2) == 0);
    Require(written[Page - 1] == 0x5a && written[Page - 2] == 0x5b);
}

void CheckTruncate(bool byPath) {
    const TemporaryFile file(0x10);
    const Mapping mapping(file.Descriptor(), Page, ReadWrite, Shared);
    Require(mapping[Page - 1] == 0);
    Require((byPath ? sceKernelTruncate_nid_postfix(file.Path(), Page) : sceKernelFtruncate(file.Descriptor(), Page)) == 0);
    Require(mapping[0] == ByteAt(0) && mapping[Page - 1] == 0);
    mapping[Page - 1] = 0x5a;
    unsigned char stored = 0;
    Require(sceKernelPread(file.Descriptor(), &stored, 1, Page - 1) == 1 && stored == 0x5a);
}

void CheckSharedMemoryObject() {
    const int descriptor = shm_open_nid_postfix(reinterpret_cast<const char*>(1), 2, 0600);
    Require(descriptor >= 0 && ftruncate_nid_postfix(descriptor, 0x1001) == 0);
    {
        const Mapping mapping(descriptor, Page, ReadWrite, Shared);
        Require(mapping[0x1000] == 0 && mapping[Page - 1] == 0);
        Require(ftruncate_nid_postfix(descriptor, Page) == 0);
        mapping[Page - 1] = 0x5a;
        const Mapping second(descriptor, Page, Read, Shared);
        Require(second[Page - 1] == 0x5a);
    }
    Require(close_nid_postfix(descriptor) == 0);
}
#endif
}

int main() {
    for (const std::size_t bytes : {std::size_t{1}, std::size_t{0xfff}, std::size_t{0x1000}, std::size_t{0x1001}, std::size_t{0x3000}, std::size_t{0x3001}, Page, Page + 1, Page + 0x1238}) CheckRestOfThePage(bytes);
#ifdef __linux__
    CheckGrowthRoutes();
    CheckPrivateBytesStay();
    CheckTruncate(false);
    CheckTruncate(true);
    CheckSharedMemoryObject();
#endif
}
