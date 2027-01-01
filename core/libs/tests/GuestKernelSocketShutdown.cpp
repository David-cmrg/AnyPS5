#include "prx/libkernel/include/Api.hpp"
#include "prx/libc/include/Api.hpp"
#include "prx/libc/include/general/VabiMacros.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <thread>

namespace {

constexpr int ShutRd = 0;
constexpr int ShutWr = 1;
constexpr int ShutRdWr = 2;

constexpr int ErrorBadDescriptor = 9;
constexpr int ErrorInvalid = 22;
constexpr int ErrorNotSocket = 38;
constexpr int ErrorNotConnected = 57;
constexpr int ErrorConnectionAborted = 53;
constexpr int ErrorWouldBlock = 35;
constexpr int ErrorBrokenPipe = 32;
constexpr int ErrorNotSupported = 45;

constexpr int NoSignal = 0x20000;
constexpr short PollReadable = 0x1;
constexpr short PollWritable = 0x4;
constexpr short PollHangUp = 0x10;

constexpr int SetStatusFlags = 4;
constexpr int NonBlocking = 4;

constexpr int AfUnix = 1;
constexpr int AfInet = 2;
constexpr int SockStream = 1;
constexpr int SockDgram = 2;

void Require(bool condition) {
    if (!condition) {
        std::fprintf(stderr, "assertion failed, errno %d\n", *__error_nid_postfix());
        std::abort();
    }
}

bool Fails(long result, int error) {
    return result == -1 && *__error_nid_postfix() == error;
}

void AuditInvalidDescriptors() {
    Require(Fails(shutdown_nid_postfix(-1, ShutRd), ErrorBadDescriptor));
    Require(Fails(shutdown_nid_postfix(-1, ShutWr), ErrorBadDescriptor));
    Require(Fails(shutdown_nid_postfix(-1, ShutRdWr), ErrorBadDescriptor));
    Require(Fails(shutdown_nid_postfix(-100, ShutRd), ErrorBadDescriptor));
    Require(Fails(shutdown_nid_postfix(1024, ShutRd), ErrorBadDescriptor));
    Require(Fails(shutdown_nid_postfix(65535, ShutWr), ErrorBadDescriptor));

    const int socket = socket_nid_postfix(AfInet, SockStream, 0);
    Require(socket >= 0);
    Require(close_nid_postfix(socket) == 0);
    Require(Fails(shutdown_nid_postfix(socket, ShutRd), ErrorBadDescriptor));
    Require(Fails(shutdown_nid_postfix(socket, ShutWr), ErrorBadDescriptor));
    Require(Fails(shutdown_nid_postfix(socket, ShutRdWr), ErrorBadDescriptor));

    Require(Fails(shutdown_nid_postfix(-1, -1), ErrorBadDescriptor));
    Require(Fails(shutdown_nid_postfix(-1, 3), ErrorBadDescriptor));
    Require(Fails(shutdown_nid_postfix(-1, 999), ErrorBadDescriptor));
}

void AuditNonSocketDescriptors() {
    int ends[2]{-1, -1};
    Require(pipe_nid_postfix(ends) == 0);
    Require(Fails(shutdown_nid_postfix(ends[0], ShutRd), ErrorNotSocket));
    Require(Fails(shutdown_nid_postfix(ends[0], ShutWr), ErrorNotSocket));
    Require(Fails(shutdown_nid_postfix(ends[0], ShutRdWr), ErrorNotSocket));
    Require(Fails(shutdown_nid_postfix(ends[0], -1), ErrorNotSocket));
    Require(Fails(shutdown_nid_postfix(ends[0], 3), ErrorNotSocket));
    Require(Fails(shutdown_nid_postfix(ends[1], ShutRd), ErrorNotSocket));
    Require(close_nid_postfix(ends[0]) == 0);
    Require(close_nid_postfix(ends[1]) == 0);
}

void AuditInvalidHowFlags() {
    const int stream = socket_nid_postfix(AfInet, SockStream, 0);
    Require(stream >= 0);
    for (const int how : {-100, -2, -1, 3, 4, 10, 100}) {
        Require(Fails(shutdown_nid_postfix(stream, how), ErrorInvalid));
    }
    Require(close_nid_postfix(stream) == 0);

    const int datagram = socket_nid_postfix(AfInet, SockDgram, 0);
    Require(datagram >= 0);
    for (const int how : {-50, -1, 3, 5, 256}) {
        Require(Fails(shutdown_nid_postfix(datagram, how), ErrorInvalid));
    }
    Require(close_nid_postfix(datagram) == 0);

    int pair[2]{-1, -1};
    Require(socketpair_nid_postfix(AfUnix, SockStream, 0, pair) == 0);
    for (const int how : {-1, 3, 99}) {
        Require(Fails(shutdown_nid_postfix(pair[0], how), ErrorInvalid));
        Require(Fails(shutdown_nid_postfix(pair[1], how), ErrorInvalid));
    }
    Require(close_nid_postfix(pair[0]) == 0);
    Require(close_nid_postfix(pair[1]) == 0);
}

void AuditNotConnectedSockets() {
    const int stream = socket_nid_postfix(AfInet, SockStream, 0);
    Require(stream >= 0);
    Require(Fails(shutdown_nid_postfix(stream, ShutRd), ErrorNotConnected));
    Require(Fails(shutdown_nid_postfix(stream, ShutWr), ErrorNotConnected));
    Require(Fails(shutdown_nid_postfix(stream, ShutRdWr), ErrorNotConnected));
    Require(close_nid_postfix(stream) == 0);

    const int datagram = socket_nid_postfix(AfInet, SockDgram, 0);
    Require(datagram >= 0);
    Require(Fails(shutdown_nid_postfix(datagram, ShutRd), ErrorNotConnected));
    Require(Fails(shutdown_nid_postfix(datagram, ShutWr), ErrorNotConnected));
    Require(Fails(shutdown_nid_postfix(datagram, ShutRdWr), ErrorNotConnected));
    Require(close_nid_postfix(datagram) == 0);
}

void AuditConnectedSocketPair() {
    {
        int pair[2]{-1, -1};
        Require(socketpair_nid_postfix(AfUnix, SockStream, 0, pair) == 0);
        Require(shutdown_nid_postfix(pair[0], ShutWr) == 0);
        Require(close_nid_postfix(pair[0]) == 0);
        Require(close_nid_postfix(pair[1]) == 0);
    }
    {
        int pair[2]{-1, -1};
        Require(socketpair_nid_postfix(AfUnix, SockStream, 0, pair) == 0);
        Require(shutdown_nid_postfix(pair[0], ShutRd) == 0);
        char buffer[16]{};
        Require(recv_nid_postfix(pair[0], buffer, sizeof(buffer), 0) == 0);
        Require(close_nid_postfix(pair[0]) == 0);
        Require(close_nid_postfix(pair[1]) == 0);
    }
    {
        int pair[2]{-1, -1};
        Require(socketpair_nid_postfix(AfUnix, SockStream, 0, pair) == 0);
        Require(shutdown_nid_postfix(pair[0], ShutRdWr) == 0);
        Require(close_nid_postfix(pair[0]) == 0);
        Require(close_nid_postfix(pair[1]) == 0);
    }
}

void AuditConnectedTcpStream() {
    const int listener = socket_nid_postfix(AfInet, SockStream, 0);
    Require(listener >= 0);
    std::array<std::uint8_t, 16> address{16, AfInet, 0, 0, 127, 0, 0, 1};
    Require(bind_nid_postfix(listener, address.data(), address.size()) == 0);
    Require(listen_nid_postfix(listener, 4) == 0);
    std::uint32_t addressSize = address.size();
    Require(getsockname_nid_postfix(listener, address.data(), &addressSize) == 0);

    {
        const int client = socket_nid_postfix(AfInet, SockStream, 0);
        Require(client >= 0);
        Require(connect_nid_postfix(client, address.data(), address.size()) == 0);
        const int server = accept_nid_postfix(listener, nullptr, nullptr);
        Require(server >= 0);

        Require(shutdown_nid_postfix(client, ShutWr) == 0);
        const char payload[] = "ping";
        Require(send_nid_postfix(server, payload, sizeof(payload), 0) == sizeof(payload));
        char buffer[16]{};
        Require(recv_nid_postfix(client, buffer, sizeof(buffer), 0) == sizeof(payload));
        Require(std::strcmp(buffer, payload) == 0);
        Require(recv_nid_postfix(server, buffer, sizeof(buffer), 0) == 0);

        Require(close_nid_postfix(client) == 0);
        Require(close_nid_postfix(server) == 0);
    }

    {
        const int client = socket_nid_postfix(AfInet, SockStream, 0);
        Require(client >= 0);
        Require(connect_nid_postfix(client, address.data(), address.size()) == 0);
        const int server = accept_nid_postfix(listener, nullptr, nullptr);
        Require(server >= 0);

        Require(shutdown_nid_postfix(client, ShutRd) == 0);
        char buffer[16]{};
        Require(recv_nid_postfix(client, buffer, sizeof(buffer), 0) == 0);

        Require(close_nid_postfix(client) == 0);
        Require(close_nid_postfix(server) == 0);
    }

    {
        const int client = socket_nid_postfix(AfInet, SockStream, 0);
        Require(client >= 0);
        Require(connect_nid_postfix(client, address.data(), address.size()) == 0);
        const int server = accept_nid_postfix(listener, nullptr, nullptr);
        Require(server >= 0);

        Require(shutdown_nid_postfix(client, ShutRdWr) == 0);
        Require(shutdown_nid_postfix(server, ShutRdWr) == 0);

        Require(close_nid_postfix(client) == 0);
        Require(close_nid_postfix(server) == 0);
    }

    Require(close_nid_postfix(listener) == 0);
}

short Polled(int descriptor) {
    GuestPollDescriptor entry{descriptor, PollReadable | PollWritable, 0};
    Require(poll_nid_postfix(&entry, 1, 0) >= 0);
    return entry.revents;
}

short Selected(int descriptor) {
    std::array<std::uint64_t, 16> read{};
    std::array<std::uint64_t, 16> write{};
    const std::uint64_t bit = std::uint64_t{1} << (descriptor % 64);
    read[descriptor / 64] = write[descriptor / 64] = bit;
    const std::int64_t immediately[2]{};
    Require(select_nid_postfix(descriptor + 1, read.data(), write.data(), nullptr, immediately) >= 0);
    return static_cast<short>(((read[descriptor / 64] & bit) != 0 ? PollReadable : 0) | ((write[descriptor / 64] & bit) != 0 ? PollWritable : 0));
}

void AuditConnectAfterShutdown(int how) {
    const int listener = socket_nid_postfix(AfInet, SockStream, 0);
    std::array<unsigned char, 16> address{16, AfInet, 0, 0, 127, 0, 0, 1};
    std::uint32_t size = address.size();
    Require(listener >= 0 && bind_nid_postfix(listener, address.data(), size) == 0 && listen_nid_postfix(listener, 4) == 0);
    Require(getsockname_nid_postfix(listener, address.data(), &size) == 0);

    const int client = socket_nid_postfix(AfInet, SockStream, 0);
    Require(client >= 0 && Fails(shutdown_nid_postfix(client, how), ErrorNotConnected));
    Require(Polled(client) == 0 && Selected(client) == 0);
    char buffer[4]{};
    Require(Fails(recv_nid_postfix(client, buffer, sizeof(buffer), 0), ErrorNotConnected));
    Require(connect_nid_postfix(client, address.data(), size) == 0);
    const int server = accept_nid_postfix(listener, nullptr, nullptr);
    Require(server >= 0 && Polled(client) == PollWritable);
    Require(send_nid_postfix(client, "ping", 4, NoSignal) == 4);
    Require(recv_nid_postfix(server, buffer, sizeof(buffer), 0) == 4 && std::memcmp(buffer, "ping", 4) == 0);
    Require(send_nid_postfix(server, "pong", 4, NoSignal) == 4);
    Require(recv_nid_postfix(client, buffer, sizeof(buffer), 0) == 4 && std::memcmp(buffer, "pong", 4) == 0);
    for (const int descriptor : {client, server, listener}) Require(close_nid_postfix(descriptor) == 0);
}

void AuditDatagramSendAfterShutdown(int how) {
    const int datagram = socket_nid_postfix(AfInet, SockDgram, 0);
    std::array<unsigned char, 16> address{16, AfInet, 0, 0, 127, 0, 0, 1};
    std::uint32_t size = address.size();
    Require(datagram >= 0 && bind_nid_postfix(datagram, address.data(), size) == 0);
    Require(getsockname_nid_postfix(datagram, address.data(), &size) == 0);
    Require(Fails(shutdown_nid_postfix(datagram, how), ErrorNotConnected));
    Require(Fails(send_nid_postfix(datagram, "x", 1, NoSignal), ErrorBrokenPipe));
    Require(Fails(sendto_nid_postfix(datagram, "x", 1, NoSignal, nullptr, 0), ErrorBrokenPipe));
    Require(Fails(sendto_nid_postfix(datagram, "x", 1, NoSignal, address.data(), size), ErrorBrokenPipe));
    Require(close_nid_postfix(datagram) == 0);
}

void AuditListenerShutdown(int how) {
    const int listener = socket_nid_postfix(AfInet, SockStream, 0);
    Require(listener >= 0);
    std::array<unsigned char, 16> address{16, AfInet, 0, 0, 127, 0, 0, 1};
    Require(bind_nid_postfix(listener, address.data(), address.size()) == 0 && listen_nid_postfix(listener, 4) == 0);
    std::uint32_t size = address.size();
    Require(getsockname_nid_postfix(listener, address.data(), &size) == 0);
    auto waiter = std::async(std::launch::async, [listener] { return Fails(accept_nid_postfix(listener, nullptr, nullptr), ErrorConnectionAborted); });
    Require(waiter.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);
    Require(Fails(shutdown_nid_postfix(listener, how), ErrorNotConnected));
    if (waiter.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
        std::fprintf(stderr, "accept still waits 2 s after shutdown %d of its listener\n", how);
        std::_Exit(1);
    }
    Require(waiter.get());
    Require(Polled(listener) == (how == ShutRd ? PollReadable : PollReadable | PollHangUp));
    Require(Selected(listener) == (how == ShutRd ? PollReadable : PollReadable | PollWritable));
    Require(Fails(connect_nid_postfix(listener, address.data(), size), ErrorNotSupported));
    Require(Fails(bind_nid_postfix(listener, address.data(), size), ErrorInvalid));
#ifdef _WIN32
    const int client = socket_nid_postfix(AfInet, SockStream, 0);
    Require(client >= 0 && connect_nid_postfix(client, address.data(), size) == 0);
    int queued = -1;
    for (int attempt = 0; attempt < 1000 && queued < 0; ++attempt) {
        queued = accept_nid_postfix(listener, nullptr, nullptr);
        if (queued >= 0) break;
        Require(*__error_nid_postfix() == ErrorConnectionAborted);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Require(queued >= 0 && close_nid_postfix(queued) == 0 && close_nid_postfix(client) == 0);
#endif
    Require(Fails(accept_nid_postfix(listener, nullptr, nullptr), ErrorConnectionAborted));
    Require(fcntl_nid_postfix(listener, SetStatusFlags, NonBlocking) == 0);
    Require(Fails(accept_nid_postfix(listener, nullptr, nullptr), ErrorWouldBlock));
    Require(close_nid_postfix(listener) == 0);
}

} // namespace

int main() {
    AuditInvalidDescriptors();
    AuditNonSocketDescriptors();
    AuditInvalidHowFlags();
    AuditNotConnectedSockets();
    AuditConnectedSocketPair();
    AuditConnectedTcpStream();
    for (const int how : {ShutRd, ShutWr, ShutRdWr}) {
        AuditConnectAfterShutdown(how);
        AuditListenerShutdown(how);
    }
    AuditDatagramSendAfterShutdown(ShutWr);
    AuditDatagramSendAfterShutdown(ShutRdWr);
    return 0;
}
