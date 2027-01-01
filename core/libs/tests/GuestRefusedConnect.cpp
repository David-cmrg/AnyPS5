#include "prx/libkernel/include/Api.hpp"
#include "prx/libc/include/Api.hpp"
#include "prx/libSceNet/include/Net.hpp"
#include "prx/libc/include/general/VabiMacros.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {

constexpr int GuestInet = 2;
constexpr int GuestStream = 1;
constexpr int GuestConnectionRefused = 61;
constexpr int GuestInvalid = 22;
constexpr int GuestInProgress = 36;
constexpr int GuestAlready = 37;
constexpr int GuestIsConnected = 56;
constexpr std::uint32_t GuestReadableBytes = 0x4004667f;
constexpr auto RefusalLimit = std::chrono::milliseconds(1000);

void Require(bool value) { if (!value) std::abort(); }

struct BoundLoopback {
    std::array<std::uint8_t, 16> address;
    int descriptor;
};

BoundLoopback BindLoopback() {
    std::array<std::uint8_t, 16> address{16, 2, 0, 0, 127, 0, 0, 1};
    const int descriptor = socket_nid_postfix(GuestInet, GuestStream, 0);
    Require(descriptor >= 0);
    Require(bind_nid_postfix(descriptor, address.data(), address.size()) == 0);
    std::uint32_t length = address.size();
    Require(getsockname_nid_postfix(descriptor, address.data(), &length) == 0);
    Require(address[2] != 0 || address[3] != 0);
    return {address, descriptor};
}

template<typename TConnect>
bool ConnectsOnceBacklogDrains(TConnect connect) {
    std::array<std::uint8_t, 16> address{16, 2, 0, 0, 127, 0, 0, 1};
    const int listener = socket_nid_postfix(GuestInet, GuestStream, 0);
    Require(listener >= 0);
    Require(bind_nid_postfix(listener, address.data(), address.size()) == 0);
    std::uint32_t length = address.size();
    Require(getsockname_nid_postfix(listener, address.data(), &length) == 0);
    Require(listen_nid_postfix(listener, 1) == 0);
    const int queued = socket_nid_postfix(GuestInet, GuestStream, 0);
    Require(queued >= 0 && connect_nid_postfix(queued, address.data(), address.size()) == 0);
    std::thread acceptor([listener] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const int accepted = accept_nid_postfix(listener, nullptr, nullptr);
        Require(accepted >= 0 && close_nid_postfix(accepted) == 0);
    });
    const bool connected = connect(address);
    acceptor.join();
    Require(close_nid_postfix(queued) == 0 && close_nid_postfix(listener) == 0);
    return connected;
}

struct KernelCalls {
    static int Open(bool nonblocking) {
        const int descriptor = socket_nid_postfix(GuestInet, GuestStream, 0);
        Require(descriptor >= 0 && (!nonblocking || fcntl_nid_postfix(descriptor, 4, 4) == 0));
        return descriptor;
    }
    static void Block(int descriptor) { Require(fcntl_nid_postfix(descriptor, 4, 0) == 0); }
    static int Error(int result) { return result == -1 ? *__error_nid_postfix() : result; }
    static int Connect(int descriptor, const std::array<std::uint8_t, 16>& address) { return Error(connect_nid_postfix(descriptor, address.data(), address.size())); }
    static int Bind(int descriptor, const std::array<std::uint8_t, 16>& address) { return Error(bind_nid_postfix(descriptor, address.data(), address.size())); }
    static int Listen(int descriptor) { return Error(listen_nid_postfix(descriptor, 4)); }
    static int Name(int descriptor, std::array<std::uint8_t, 16>& address) {
        std::uint32_t length = address.size();
        return Error(getsockname_nid_postfix(descriptor, address.data(), &length));
    }
    static int Accept(int descriptor) { return accept_nid_postfix(descriptor, nullptr, nullptr); }
    static int Readable(int descriptor, int* count) { return Error(ioctl_nid_postfix(descriptor, GuestReadableBytes, count)); }
    static void Close(int descriptor) { Require(close_nid_postfix(descriptor) == 0); }
};

struct NetCalls {
    static int Open(bool nonblocking) {
        const int descriptor = sceNetSocket("repeated", GuestInet, GuestStream, 0);
        const int enabled = 1;
        Require(descriptor >= 0 && (!nonblocking || sceNetSetsockopt(descriptor, 0xffff, 0x1200, &enabled, sizeof(enabled)) == 0));
        return descriptor;
    }
    static void Block(int descriptor) {
        const int disabled = 0;
        Require(sceNetSetsockopt(descriptor, 0xffff, 0x1200, &disabled, sizeof(disabled)) == 0);
    }
    static int Error(int result) { return result < 0 ? result & 0xff : result; }
    static int Connect(int descriptor, const std::array<std::uint8_t, 16>& address) { return Error(sceNetConnect(descriptor, address.data(), address.size())); }
    static int Bind(int descriptor, const std::array<std::uint8_t, 16>& address) { return Error(sceNetBind_nid_postfix(descriptor, address.data(), address.size())); }
    static int Listen(int descriptor) { return Error(sceNetListen(descriptor, 4)); }
    static int Name(int descriptor, std::array<std::uint8_t, 16>& address) {
        std::uint32_t length = address.size();
        return Error(sceNetGetsockname(descriptor, address.data(), &length));
    }
    static int Accept(int descriptor) { return sceNetAccept(descriptor, nullptr, nullptr); }
    static int Readable(int descriptor, int* count) { return Error(sceNetIoctl(descriptor, GuestReadableBytes, count)); }
    static void Close(int descriptor) { Require(sceNetSocketClose(descriptor) == 0); }
};

template<typename TCalls>
int SettledConnect(int descriptor, const std::array<std::uint8_t, 16>& address) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    int error = TCalls::Connect(descriptor, address);
    while ((error == GuestInProgress || error == GuestAlready) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        error = TCalls::Connect(descriptor, address);
    }
    return error;
}

template<typename TCalls>
void CheckRepeatedConnect(const std::array<std::uint8_t, 16>& refused) {
    const std::array<std::uint8_t, 16> any{16, 2, 0, 0, 127, 0, 0, 1};
    auto listening = any;
    const int listener = TCalls::Open(false);
    Require(TCalls::Bind(listener, any) == 0 && TCalls::Listen(listener) == 0 && TCalls::Name(listener, listening) == 0);
    int queued = -1;
    Require(TCalls::Readable(listener, &queued) == 0 && queued == 0);

    const int client = TCalls::Open(true);
    const int first = TCalls::Connect(client, listening);
    Require(first == 0 || first == GuestInProgress);
    Require(SettledConnect<TCalls>(client, listening) == GuestIsConnected);
    Require(TCalls::Connect(client, listening) == GuestIsConnected && TCalls::Bind(client, any) == GuestInvalid);
    const int accepted = TCalls::Accept(listener);
    Require(accepted >= 0 && TCalls::Connect(accepted, listening) == GuestIsConnected && TCalls::Bind(accepted, any) == GuestInvalid);
    queued = -1;
    Require(TCalls::Readable(listener, &queued) == 0 && queued == 0);
    for (const int descriptor : {client, accepted, listener}) TCalls::Close(descriptor);

    for (const bool nonblocking : {false, true}) {
        const int failing = TCalls::Open(nonblocking);
        Require(SettledConnect<TCalls>(failing, refused) == GuestConnectionRefused);
        Require(TCalls::Bind(failing, any) == GuestInvalid);
        TCalls::Close(failing);
    }
}

#ifdef __linux__
template<typename TCalls>
void CheckConnectWhileConnecting() {
    std::array<std::uint8_t, 16> address{16, 2, 0, 0, 127, 0, 0, 1};
    const int listener = TCalls::Open(false);
    Require(TCalls::Bind(listener, address) == 0 && TCalls::Listen(listener) == 0 && TCalls::Name(listener, address) == 0);
    std::vector<int> clients;
    bool waiting = false;
    while (!waiting && clients.size() < 16) {
        clients.push_back(TCalls::Open(true));
        const int first = TCalls::Connect(clients.back(), address);
        Require(first == 0 || first == GuestInProgress);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const int second = TCalls::Connect(clients.back(), address);
        Require(second == GuestIsConnected || second == GuestAlready);
        waiting = second == GuestAlready;
    }
    Require(waiting);
    const int connecting = clients.back();
    TCalls::Block(connecting);
    const auto start = std::chrono::steady_clock::now();
    Require(TCalls::Connect(connecting, address) == GuestAlready && std::chrono::steady_clock::now() - start < RefusalLimit);
    const std::array<std::uint8_t, 16> multicast{16, 2, 1, 1, 224, 0, 0, 1};
    Require(TCalls::Connect(connecting, multicast) == GuestAlready);
    for (const int descriptor : clients) TCalls::Close(descriptor);
    TCalls::Close(listener);
}
#endif

template<typename TConnect>
bool RefusedAtOnce(TConnect connect) {
    const auto start = std::chrono::steady_clock::now();
    const bool refused = connect();
    return refused && std::chrono::steady_clock::now() - start < RefusalLimit;
}

}

int main() {
    Require(sceNetInit_nid_postfix() == 0);
    const auto [address, reservation] = BindLoopback();
    const auto [listenerAddress, listener] = BindLoopback();
    Require(listen_nid_postfix(listener, 1) == 0);
    Require(connect_nid_postfix(reservation, listenerAddress.data(), listenerAddress.size()) == 0);
    const int reservationPeer = accept_nid_postfix(listener, nullptr, nullptr);
    Require(reservationPeer >= 0);
    Require(close_nid_postfix(listener) == 0);
    Require(RefusedAtOnce([&] {
        const int descriptor = socket_nid_postfix(GuestInet, GuestStream, 0);
        Require(descriptor >= 0);
        const bool refused = connect_nid_postfix(descriptor, address.data(), address.size()) == -1 && *__error_nid_postfix() == GuestConnectionRefused;
        Require(close_nid_postfix(descriptor) == 0);
        return refused;
    }));
    Require(RefusedAtOnce([&] {
        const int descriptor = sceNetSocket("refused", GuestInet, GuestStream, 0);
        Require(descriptor >= 0);
        const bool refused = sceNetConnect(descriptor, address.data(), address.size()) == static_cast<int>(0x80410100u | GuestConnectionRefused)
            && *sceNetErrnoLoc() == GuestConnectionRefused;
        Require(sceNetSocketClose(descriptor) == 0);
        return refused;
    }));
    Require(ConnectsOnceBacklogDrains([](const std::array<std::uint8_t, 16>& listening) {
        const int descriptor = socket_nid_postfix(GuestInet, GuestStream, 0);
        Require(descriptor >= 0);
        const bool connected = connect_nid_postfix(descriptor, listening.data(), listening.size()) == 0;
        Require(close_nid_postfix(descriptor) == 0);
        return connected;
    }));
    Require(ConnectsOnceBacklogDrains([](const std::array<std::uint8_t, 16>& listening) {
        const int descriptor = sceNetSocket("backlog", GuestInet, GuestStream, 0);
        Require(descriptor >= 0);
        const bool connected = sceNetConnect(descriptor, listening.data(), listening.size()) == 0;
        Require(sceNetSocketClose(descriptor) == 0);
        return connected;
    }));
    const int nonblocking = sceNetSocket("retry", GuestInet, GuestStream, 0);
    Require(nonblocking >= 0);
    const int enabled = 1;
    Require(sceNetSetsockopt(nonblocking, 0xffff, 0x1200, &enabled, sizeof(enabled)) == 0);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    int result = sceNetConnect(nonblocking, address.data(), address.size());
    while ((*sceNetErrnoLoc() == 36 || *sceNetErrnoLoc() == 37) && result != 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        result = sceNetConnect(nonblocking, address.data(), address.size());
    }
    Require(result == static_cast<int>(0x80410100u | GuestConnectionRefused) && *sceNetErrnoLoc() == GuestConnectionRefused);
    Require(sceNetSocketClose(nonblocking) == 0);
    CheckRepeatedConnect<KernelCalls>(address);
    CheckRepeatedConnect<NetCalls>(address);
#ifdef __linux__
    CheckConnectWhileConnecting<KernelCalls>();
    CheckConnectWhileConnecting<NetCalls>();
#endif
    Require(close_nid_postfix(reservation) == 0 && close_nid_postfix(reservationPeer) == 0);
}
