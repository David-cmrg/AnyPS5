#include "prx/libkernel/include/Api.hpp"
#include "prx/libkernel_sys/include/Api.hpp"
#include "prx/libkernel/File/include/FileFlags.hpp"
#include "prx/libc/include/Api.hpp"
#include "prx/libc/include/GuestDirectory.hpp"
#include "SceTypes.hpp"
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

constexpr int AtSymlinkNofollow = 0x200;
constexpr int PcNameMax = 4;
constexpr int GuestEperm = 1;
constexpr int GuestEnoent = 2;
constexpr int GuestEnotdir = 20;
constexpr int DirectoryEntryType = 4;
constexpr int RegularEntryType = 8;

void Require(bool condition, const char* message, const std::string& path) {
    if (condition) return;
    std::fprintf(stderr, "LITERAL FILE NAMES: %s '%s' (errno %d)\n", message, path.c_str(), *__error_nid_postfix());
    std::abort();
}

void Write(const std::string& path, std::size_t size) {
    const std::string text(size, 'x');
    const int descriptor = open_nid_postfix(path.c_str(), SCE_KERNEL_O_WRONLY | SCE_KERNEL_O_CREAT | SCE_KERNEL_O_EXCL, 0644);
    Require(descriptor >= 0, "create", path);
    Require(write_nid_postfix(descriptor, text.data(), size) == static_cast<std::int64_t>(size), "write", path);
    Require(close_nid_postfix(descriptor) == 0, "close", path);
}

FileStat LinkStatus(const std::string& path) {
    FileStat status{};
    Require(lstat_nid_postfix(path.c_str(), &status) == 0, "lstat", path);
    return status;
}

bool IsDirectory(const FileStat& status) {
    return (status.st_mode & 0170000) == 0040000;
}

int ListedType(const std::string& folder, const std::string& name) {
    void* stream = opendir_nid_postfix(folder.c_str());
    Require(stream != nullptr, "opendir", folder);
    int type = -1;
    while (const auto* entry = readdir_nid_postfix(stream))
        if (name == entry->name) type = entry->type;
    Require(closedir_nid_postfix(stream) == 0, "closedir", folder);
    return type;
}

void CheckTrailingSlash(const std::string& path, int expected) {
    const auto slash = path + "/";
    const int descriptor = open_nid_postfix(slash.c_str(), SCE_KERNEL_O_RDONLY | SCE_KERNEL_O_DIRECTORY, 0);
    Require(expected == 0 ? descriptor >= 0 : descriptor == -1 && *__error_nid_postfix() == expected, "open with a trailing slash", path);
    if (descriptor >= 0) Require(close_nid_postfix(descriptor) == 0, "close", path);
    FileStat status{};
    Require(stat_nid_postfix(slash.c_str(), &status) == (expected == 0 ? 0 : -1) && (expected == 0 || *__error_nid_postfix() == expected), "stat with a trailing slash", path);
}

void CheckFile(const std::string& root, int directory, const std::string& name, std::size_t size) {
    const auto path = root + "/" + name;
    Require(LinkStatus(path).st_size == static_cast<std::int64_t>(size), "lstat size", path);
    FileStat status{};
    Require(fstatat_nid_postfix(directory, name.c_str(), &status, AtSymlinkNofollow) == 0, "fstatat", path);
    Require(status.st_size == static_cast<std::int64_t>(size), "fstatat size", path);
    Require(ListedType(root, name) == RegularEntryType, "readdir type", path);
    CheckTrailingSlash(path, GuestEnotdir);
    Require(lchmod_nid_postfix(path.c_str(), 0644) == 0, "lchmod", path);
    Require(pathconf_nid_postfix(path.c_str(), PcNameMax) == 255, "pathconf", path);

    const auto created = root + "/linked.";
    Require(link_nid_postfix(path.c_str(), created.c_str()) == 0, "link", path);
    Require(LinkStatus(created).st_nlink == 2 && LinkStatus(created).st_size == static_cast<std::int64_t>(size), "link target", path);
    Require(unlink_nid_postfix(created.c_str()) == 0, "unlink the link to", path);
    Require(linkat_nid_postfix(directory, name.c_str(), directory, "linked ", 0) == 0, "linkat", path);
    Require(unlink_nid_postfix((root + "/linked ").c_str()) == 0, "unlink the second link to", path);
}

void CheckSymbolicLink(const std::string& path) {
    const std::string target = "target.";
    if (symlink_nid_postfix(target.c_str(), path.c_str()) != 0) {
        Require(*__error_nid_postfix() == GuestEperm, "symlink", path);
        return;
    }
    Require((LinkStatus(path).st_mode & 0170000) == 0120000, "symlink type", path);
    char contents[64];
    Require(readlink_nid_postfix(path.c_str(), contents, sizeof(contents)) == static_cast<std::int64_t>(target.size()), "readlink", path);
    Require(unlink_nid_postfix(path.c_str()) == 0, "unlink the symbolic link", path);
}

void CheckDirectory(const std::string& path) {
    const auto inside = path + "/inside.";
    CheckTrailingSlash(path, GuestEnoent);
    Require(mkdir_nid_postfix(path.c_str(), 0755) == 0, "mkdir", path);
    CheckTrailingSlash(path, 0);
    Write(inside, 7);
    Require(IsDirectory(LinkStatus(path)), "lstat type", path);
    Require(LinkStatus(inside).st_size == 7, "lstat below", path);
    const auto separator = path.find_last_of('/');
    Require(ListedType(path.substr(0, separator), path.substr(separator + 1)) == DirectoryEntryType, "readdir type", path);
    Require(ListedType(path, "inside.") == RegularEntryType, "readdir type below", path);
    FileStream* stream = fopen_nid_postfix(path.c_str(), "r");
    Require(stream != nullptr, "fopen", path);
    Require(fclose_nid_postfix(stream) == 0, "fclose", path);
    Require(unlink_nid_postfix(inside.c_str()) == 0, "unlink below", path);
    Require(rmdir_nid_postfix(path.c_str()) == 0, "rmdir", path);
}

}

int main() {
    const std::string root = "anyps5-literal-names-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    Require(mkdir_nid_postfix(root.c_str(), 0755) == 0, "mkdir", root);
    const int directory = open_nid_postfix(root.c_str(), SCE_KERNEL_O_RDONLY | SCE_KERNEL_O_DIRECTORY, 0);
    Require(directory >= 0, "open", root);

    const std::vector<std::string> names{"plain", "plain.", "plain ", "con", "nul.txt", "com1.log"};
    for (std::size_t i = 0; i < names.size(); ++i) Write(root + "/" + names[i], 10 + i);
    for (std::size_t i = 0; i < names.size(); ++i) CheckFile(root, directory, names[i], 10 + i);
    for (const auto& name : names) Require(unlink_nid_postfix((root + "/" + name).c_str()) == 0, "unlink", name);

    for (const std::string name : {"folder", "folder.", "folder ", "aux.folder"}) CheckDirectory(root + "/" + name);

    std::vector<std::string> parents;
    std::string parent = root;
    while (parent.size() < 300) {
        parent += "/" + std::string(60, 'd');
        Require(mkdir_nid_postfix(parent.c_str(), 0755) == 0, "mkdir", parent);
        parents.push_back(parent);
    }
    CheckDirectory(parent + "/folder");
    for (auto made = parents.rbegin(); made != parents.rend(); ++made) Require(rmdir_nid_postfix(made->c_str()) == 0, "rmdir", *made);

    Require(close_nid_postfix(directory) == 0, "close", root);

    for (const std::string name : {"link", "link.", "link ", "nul"}) CheckSymbolicLink(root + "/" + name);
    Require(rmdir_nid_postfix(root.c_str()) == 0, "rmdir", root);
}
