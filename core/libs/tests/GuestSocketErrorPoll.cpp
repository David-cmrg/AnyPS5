#include "prx/libkernel/include/Api.hpp"
#include "prx/libc/include/Api.hpp"
#include "prx/libSceNet/include/Net.hpp"
#include "SceTypes.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {

constexpr int GuestInet = 2;
constexpr int GuestStream = 1;
constexpr int GuestDatagram = 2;
constexpr int GuestConnectionRefused = 61;
constexpr int GuestWouldBlock = 35;
constexpr std::array<std::uint8_t, 16> Loopback{16, 2, 0, 0, 127, 0, 0, 1};

void Require(bool condition, const char* message) {
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s, guest errno %d\n", message, *__error_nid_postfix());
    std::abort();
}

struct KernelCalls {
    static int Open(int type) {
        const int descriptor = socket_nid_postfix(GuestInet, type, 0);
        Require(descriptor >= 0 && fcntl_nid_postfix(descriptor, 4, 4) == 0, "open a nonblocking socket");
        return descriptor;
    }
    static bool Bind(int descriptor) { return bind_nid_postfix(descriptor, Loopback.data(), Loopback.size()) == 0; }
    static bool Name(int descriptor, std::array<std::uint8_t, 16>& address) {
        std::uint32_t length = address.size();
        return getsockname_nid_postfix(descriptor, address.data(), &length) == 0;
    }
    static bool Connect(int descriptor, const std::array<std::uint8_t, 16>& address) { return connect_nid_postfix(descriptor, address.data(), address.size()) == 0; }
    static bool Listen(int descriptor) { return listen_nid_postfix(descriptor, 1) == 0; }
    static int Accept(int descriptor) { return accept_nid_postfix(descriptor, nullptr, nullptr); }
    static bool CloseWithReset(int descriptor) {
        const int linger[2]{1, 0};
        return setsockopt_nid_postfix(descriptor, 0xffff, 0x80, linger, sizeof(linger)) == 0 && close_nid_postfix(descriptor) == 0;
    }
    static bool Send(int descriptor) { return send_nid_postfix(descriptor, "x", 1, 0) == 1; }
    static int ReceiveError(int descriptor) {
        char byte;
        return recv_nid_postfix(descriptor, &byte, 1, 0) < 0 ? *__error_nid_postfix() : 0;
    }
    static void Close(int descriptor) { Require(close_nid_postfix(descriptor) == 0, "close a socket"); }
};

struct NetCalls {
    static int Open(int type) {
        const int descriptor = sceNetSocket("pending", GuestInet, type, 0);
        const int enabled = 1;
        Require(descriptor >= 0 && sceNetSetsockopt(descriptor, 0xffff, 0x1200, &enabled, sizeof(enabled)) == 0, "open a nonblocking libSceNet socket");
        return descriptor;
    }
    static bool Bind(int descriptor) { return sceNetBind_nid_postfix(descriptor, Loopback.data(), Loopback.size()) == 0; }
    static bool Name(int descriptor, std::array<std::uint8_t, 16>& address) {
        std::uint32_t length = address.size();
        return sceNetGetsockname(descriptor, address.data(), &length) == 0;
    }
    static bool Connect(int descriptor, const std::array<std::uint8_t, 16>& address) { return sceNetConnect(descriptor, address.data(), address.size()) == 0; }
    static bool Listen(int descriptor) { return sceNetListen(descriptor, 1) == 0; }
    static int Accept(int descriptor) { return sceNetAccept(descriptor, nullptr, nullptr); }
    static bool CloseWithReset(int descriptor) {
        const int linger[2]{1, 0};
        return sceNetSetsockopt(descriptor, 0xffff, 0x80, linger, sizeof(linger)) == 0 && sceNetSocketClose(descriptor) == 0;
    }
    static bool Send(int descriptor) { return sceNetSend(descriptor, "x", 1, 0) == 1; }
    static int ReceiveError(int descriptor) {
        char byte;
        return sceNetRecv(descriptor, &byte, 1, 0) < 0 ? *sceNetErrnoLoc() : 0;
    }
    static void Close(int descriptor) { Require(sceNetSocketClose(descriptor) == 0, "close a libSceNet socket"); }
};

constexpr short In = 0x1;
constexpr short Out = 0x4;
constexpr short HangUp = 0x10;

int Poll(int descriptor, short events, int timeout, short& reported) {
    GuestPollDescriptor entry{descriptor, events, 0};
    const int ready = poll_nid_postfix(&entry, 1, timeout);
    reported = entry.revents;
    return ready;
}

#ifdef __linux__
template<typename TCalls>
int ConnectedToClosedPort() {
    auto address = Loopback;
    const int closed = TCalls::Open(GuestDatagram);
    Require(TCalls::Bind(closed) && TCalls::Name(closed, address), "reserve a port");
    const int client = TCalls::Open(GuestDatagram);
    Require(TCalls::Bind(client), "bind the client");
    TCalls::Close(closed);
    Require(TCalls::Connect(client, address), "connect to the closed port");
    return client;
}

template<typename TCalls>
void CheckRefusedDatagram() {
    const int client = ConnectedToClosedPort<TCalls>();
    constexpr struct {
        short asked;
        short reported;
    } cases[] = {{0x1, 0x1}, {0x40, 0x40}, {0x4, 0x4}, {0x45, 0x45}};
    for (const auto& check : cases) {
        Require(TCalls::Send(client), "send to the closed port");
        short reported = 0;
        Require(Poll(client, 0x1, 2000, reported) == 1 && reported == 0x1, "poll for input reports the refusal as readable");
        Require(Poll(client, check.asked, 0, reported) == 1 && reported == check.reported, "poll reports a pending error through the requested events only");
        Require(TCalls::ReceiveError(client) == GuestConnectionRefused && TCalls::ReceiveError(client) == GuestWouldBlock, "the refusal is received once");
        Require(Poll(client, 0x1, 0, reported) == 0 && reported == 0, "nothing is left after the refusal");
    }
    Require(TCalls::Send(client), "send to the closed port");
    short reported = 0;
    Require(Poll(client, 0x1, 2000, reported) == 1, "wait for the refusal");
    const auto start = std::chrono::steady_clock::now();
    Require(Poll(client, 0, 100, reported) == 0 && reported == 0, "poll without events ignores the refusal");
    Require(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(90), "poll without events waits for its timeout");
    TCalls::Close(client);
}
#endif

int Select(int descriptor, int milliseconds, bool& readable, bool& writable) {
    std::array<std::uint64_t, 16> read{}, write{};
    const auto word = static_cast<std::size_t>(descriptor / 64);
    const std::uint64_t bit = std::uint64_t{1} << (descriptor % 64);
    read[word] = write[word] = bit;
    const KernelTimeval limit{milliseconds / 1000, milliseconds % 1000 * 1000};
    const int ready = select_nid_postfix(descriptor + 1, read.data(), write.data(), nullptr, &limit);
    readable = (read[word] & bit) != 0;
    writable = (write[word] & bit) != 0;
    return ready;
}

template<typename TCalls>
void CheckUnconnectedStream() {
    const int stream = TCalls::Open(GuestStream);
    for (const bool bound : {false, true}) {
        if (bound) Require(TCalls::Bind(stream), "bind the unconnected stream");
        short reported = 0;
        for (const short events : {In, Out, static_cast<short>(In | Out), short{0}})
            Require(Poll(stream, events, 0, reported) == 0 && reported == 0, "an unconnected stream is not ready");
        auto start = std::chrono::steady_clock::now();
        Require(Poll(stream, In | Out, 100, reported) == 0 && reported == 0, "poll on an unconnected stream times out");
        Require(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(90), "poll on an unconnected stream waits");
        bool readable = true;
        bool writable = true;
        start = std::chrono::steady_clock::now();
        Require(Select(stream, 100, readable, writable) == 0 && !readable && !writable, "select on an unconnected stream times out");
        Require(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(90), "select on an unconnected stream waits");
    }
    TCalls::Close(stream);
}

template<typename TCalls>
void CheckRefusedStream() {
    auto address = Loopback;
    const int closed = TCalls::Open(GuestStream);
    Require(TCalls::Bind(closed) && TCalls::Name(closed, address), "reserve a stream port");
    TCalls::Close(closed);
    const int client = TCalls::Open(GuestStream);
    Require(!TCalls::Connect(client, address), "start the connect to the closed port");
    short reported = 0;
    Require(Poll(client, In | Out, 2000, reported) == 1 && reported == (In | HangUp), "a refused stream is readable and hung up");
    Require(Poll(client, Out, 0, reported) == 1 && reported == HangUp, "a refused stream is hung up for a writer");
    bool readable = false;
    bool writable = false;
    Require(Select(client, 0, readable, writable) == 2 && readable && writable, "select reports a refused stream as ready");
    Require(TCalls::ReceiveError(client) == GuestConnectionRefused, "the refusal is received");
    TCalls::Close(client);
}

template<typename TCalls>
void CheckResetStream() {
    auto address = Loopback;
    const int listener = TCalls::Open(GuestStream);
    Require(TCalls::Bind(listener) && TCalls::Name(listener, address) && TCalls::Listen(listener), "listen");
    const int client = TCalls::Open(GuestStream);
    TCalls::Connect(client, address);
    short reported = 0;
    Require(Poll(listener, In, 2000, reported) == 1 && reported == In, "the listener is readable");
    const int server = TCalls::Accept(listener);
    Require(server >= 0 && TCalls::CloseWithReset(client), "reset the accepted connection");
    Require(Poll(server, In | Out, 2000, reported) == 1, "wait for the reset");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (reported != (In | HangUp) && std::chrono::steady_clock::now() < deadline) Poll(server, In | Out, 0, reported);
    Require(reported == (In | HangUp), "a reset stream is readable and hung up");
    bool readable = false;
    bool writable = false;
    Require(Select(server, 0, readable, writable) == 2 && readable && writable, "select reports a reset stream as ready");
    TCalls::Close(server);
    TCalls::Close(listener);
}

}

int main() {
    Require(sceNetInit_nid_postfix() == 0, "initialize libSceNet");
#ifdef __linux__
    CheckRefusedDatagram<KernelCalls>();
    CheckRefusedDatagram<NetCalls>();
#endif
    CheckUnconnectedStream<KernelCalls>();
    CheckUnconnectedStream<NetCalls>();
    CheckRefusedStream<KernelCalls>();
    CheckRefusedStream<NetCalls>();
    CheckResetStream<KernelCalls>();
    CheckResetStream<NetCalls>();
}
