#include "prx/libkernel/include/Api.hpp"
#include "prx/libc/include/Api.hpp"
#include "SceTypes.hpp"
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <thread>

static constexpr int Unix = 1;
static constexpr int Stream = 1;
static constexpr int Datagram = 2;
static constexpr int SequencedPacket = 5;
static constexpr int Peek = 0x2;
static constexpr int DontWait = 0x80;
static constexpr int NoSignal = 0x20000;
static constexpr int SocketLevel = 0xffff;
static constexpr int SocketError = 0x1007;
static constexpr int Rights = 1;
static constexpr int EventAdd = 0x1;
static constexpr int EventClear = 0x20;
static constexpr short ReadFilter = -1;
static constexpr int BrokenPipe = 32;
static constexpr int WouldBlock = 35;
static constexpr int DestinationRequired = 39;
static constexpr int ConnectionReset = 54;
static constexpr short In = 0x1;
static constexpr short Out = 0x4;
static constexpr short HangUp = 0x10;
static constexpr short ReadNormal = 0x40;
static constexpr short IgnoreEof = 0x2000;

static void RequireAt(bool value, int line) {
    if (value) return;
    std::fprintf(stderr, "check in line %d failed, errno %d\n", line, *__error_nid_postfix());
    std::abort();
}
#define Require(value) RequireAt((value), __LINE__)

static bool FailsWith(std::int64_t result, int error) {
    return result == -1 && *__error_nid_postfix() == error;
}

static int Polled(int descriptor, short events) {
    GuestPollDescriptor entry{descriptor, events, 0};
    const int ready = poll_nid_postfix(&entry, 1, 0);
    return ready == (entry.revents != 0 ? 1 : 0) ? entry.revents : -1;
}

static bool Selected(int descriptor, bool write) {
    std::uint64_t set[16]{};
    set[descriptor / 64] = std::uint64_t{1} << (descriptor % 64);
    const KernelTimeval none{};
    return select_nid_postfix(descriptor + 1, write ? nullptr : set, write ? set : nullptr, nullptr, &none) == 1;
}

static int OpenWithClosedPeer(int type, const char* queued) {
    int pair[2] = {-1, -1};
    Require(socketpair_nid_postfix(Unix, type, 0, pair) == 0);
    if (queued) Require(send_nid_postfix(pair[0], queued, std::strlen(queued), 0) == static_cast<std::int64_t>(std::strlen(queued)));
    Require(close_nid_postfix(pair[0]) == 0);
    return pair[1];
}

static void CheckHangUp(int type) {
    char received[8]{};
    const int ended = OpenWithClosedPeer(type, nullptr);
    Require(Polled(ended, 0) == HangUp);
    Require(Polled(ended, In) == (In | HangUp));
    Require(Polled(ended, Out) == HangUp);
    Require(Polled(ended, In | ReadNormal | Out) == (In | ReadNormal | HangUp));
    Require(Polled(ended, static_cast<short>(Out | IgnoreEof)) == Out);
    Require(Selected(ended, false) && Selected(ended, true));
    Require(recv_nid_postfix(ended, received, sizeof(received), 0) == 0);
    Require(FailsWith(send_nid_postfix(ended, "x", 1, NoSignal), BrokenPipe));
    Require(close_nid_postfix(ended) == 0);

    const int filled = OpenWithClosedPeer(type, "left");
    Require(Polled(filled, In | Out) == (In | HangUp));
    Require(recv_nid_postfix(filled, received, sizeof(received), 0) == 4 && std::memcmp(received, "left", 4) == 0);
    Require(Polled(filled, In | Out) == (In | HangUp));
    Require(recv_nid_postfix(filled, received, sizeof(received), 0) == 0);
    Require(close_nid_postfix(filled) == 0);

    int pair[2] = {-1, -1};
    Require(socketpair_nid_postfix(Unix, type, 0, pair) == 0);
    const int copy = dup_nid_postfix(pair[0]);
    Require(copy >= 0 && close_nid_postfix(pair[0]) == 0);
    Require(Polled(pair[1], In | Out) == Out);
    std::thread closer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        Require(close_nid_postfix(copy) == 0);
    });
    GuestPollDescriptor waiting{pair[1], 0, 0};
    Require(poll_nid_postfix(&waiting, 1, 5000) == 1 && waiting.revents == HangUp);
    closer.join();
    Require(close_nid_postfix(pair[1]) == 0);
}

static std::int64_t ReceiveMessage(int descriptor, int flags) {
    char received[8]{};
    KernelIovec vector{received, sizeof(received)};
    GuestMsghdr message{};
    message.iov = &vector;
    message.iovLength = 1;
    return recvmsg_nid_postfix(descriptor, &message, flags);
}

static std::int64_t SendMessage(int descriptor) {
    char text[] = "x";
    KernelIovec vector{text, 1};
    GuestMsghdr message{};
    message.iov = &vector;
    message.iovLength = 1;
    return sendmsg_nid_postfix(descriptor, &message, NoSignal);
}

static void CheckResetOnReceive() {
    char received[8]{};
    const std::function<std::int64_t(int)> receives[] = {
        [&](int descriptor) { return recv_nid_postfix(descriptor, received, sizeof(received), 0); },
        [&](int descriptor) { return recv_nid_postfix(descriptor, nullptr, 0, 0); },
        [&](int descriptor) { return recvfrom_nid_postfix(descriptor, received, sizeof(received), 0, nullptr, nullptr); },
        [&](int descriptor) { return read_nid_postfix(descriptor, received, sizeof(received)); },
        [&](int descriptor) { return ReceiveMessage(descriptor, 0); },
    };
    for (const auto& receive : receives) {
        const int ended = OpenWithClosedPeer(Datagram, "left");
        Require(Polled(ended, In | Out) == (In | Out));
        Require(recv_nid_postfix(ended, received, sizeof(received), 0) == 4 && std::memcmp(received, "left", 4) == 0);
        Require(Polled(ended, In | Out) == (In | Out) && Polled(ended, In) == In && Polled(ended, 0) == 0);
        Require(Polled(ended, static_cast<short>(In | IgnoreEof)) == In);
        Require(Selected(ended, false) && Selected(ended, true));
        Require(FailsWith(recv_nid_postfix(ended, received, sizeof(received), Peek), ConnectionReset));
        Require(FailsWith(ReceiveMessage(ended, Peek), ConnectionReset));
        Require(FailsWith(receive(ended), ConnectionReset));
        Require(FailsWith(recv_nid_postfix(ended, received, sizeof(received), DontWait), WouldBlock));
        Require(Polled(ended, In | Out) == Out && !Selected(ended, false));
        Require(FailsWith(send_nid_postfix(ended, "x", 1, NoSignal), DestinationRequired));
        Require(close_nid_postfix(ended) == 0);
    }
}

static void CheckResetOnSend() {
    char received[8]{};
    const std::function<std::int64_t(int)> sends[] = {
        [](int descriptor) { return send_nid_postfix(descriptor, "x", 1, NoSignal); },
        [](int descriptor) { return sendto_nid_postfix(descriptor, "x", 1, NoSignal, nullptr, 0); },
        [](int descriptor) { return write_nid_postfix(descriptor, "x", 1); },
        [](int descriptor) { return SendMessage(descriptor); },
    };
    for (const auto& send : sends) {
        const int ended = OpenWithClosedPeer(Datagram, "left");
        Require(FailsWith(send(ended), ConnectionReset));
        Require(FailsWith(send(ended), DestinationRequired));
        Require(recv_nid_postfix(ended, received, sizeof(received), 0) == 4 && std::memcmp(received, "left", 4) == 0);
        Require(FailsWith(recv_nid_postfix(ended, received, sizeof(received), DontWait), WouldBlock));
        Require(close_nid_postfix(ended) == 0);
    }
}

static void CheckOtherReaders() {
    char received[8]{};
    const int read = OpenWithClosedPeer(Datagram, nullptr);
    int error = -1;
    std::uint32_t length = sizeof(error);
    Require(getsockopt_nid_postfix(read, SocketLevel, SocketError, &error, &length) == 0 && error == ConnectionReset);
    Require(getsockopt_nid_postfix(read, SocketLevel, SocketError, &error, &length) == 0 && error == 0);
    Require(FailsWith(recv_nid_postfix(read, received, sizeof(received), DontWait), WouldBlock));
    Require(close_nid_postfix(read) == 0);

    for (const int flags : {EventAdd, EventAdd | EventClear}) {
        const int watched = OpenWithClosedPeer(Datagram, nullptr);
        const int queue = kqueue_nid_postfix();
        KernelEvent event{};
        event.ident = static_cast<std::uintptr_t>(watched);
        event.filter = ReadFilter;
        event.flags = static_cast<std::uint16_t>(flags);
        const KernelTimespec none{};
        Require(queue >= 0 && kevent_nid_postfix(queue, &event, 1, nullptr, 0, &none) == 0);
        Require(kevent_nid_postfix(queue, nullptr, 0, &event, 1, &none) == 1 && event.data == 0);
        Require(FailsWith(recv_nid_postfix(watched, received, sizeof(received), 0), ConnectionReset));
        Require(kevent_nid_postfix(queue, nullptr, 0, &event, 1, &none) == 0);
        Require(close_nid_postfix(queue) == 0 && close_nid_postfix(watched) == 0);
    }

    const int waited = OpenWithClosedPeer(Datagram, nullptr);
    KernelEqueue equeue = 0;
    KernelEvent ready{};
    int count = 0;
    std::uint32_t timeout = 1000000;
    Require(sceKernelCreateEqueue(&equeue, "closed peer") == 0);
    Require(sceKernelAddReadEvent(equeue, waited, 1, nullptr) == 0);
    Require(sceKernelWaitEqueue(equeue, &ready, 1, &count, &timeout) == 0 && count == 1);
    Require(FailsWith(recv_nid_postfix(waited, received, sizeof(received), 0), ConnectionReset));
    Require(sceKernelDeleteEqueue(equeue) == 0 && close_nid_postfix(waited) == 0);

    const int sendShut = OpenWithClosedPeer(Datagram, nullptr);
    Require(shutdown_nid_postfix(sendShut, 1) == 0);
    Require(FailsWith(send_nid_postfix(sendShut, "x", 1, NoSignal), BrokenPipe));
    Require(FailsWith(recv_nid_postfix(sendShut, received, sizeof(received), 0), ConnectionReset));
    Require(close_nid_postfix(sendShut) == 0);

    const int receiveShut = OpenWithClosedPeer(Datagram, "left");
    Require(shutdown_nid_postfix(receiveShut, 0) == 0);
    Require(FailsWith(recv_nid_postfix(receiveShut, received, sizeof(received), 0), ConnectionReset));
    Require(recv_nid_postfix(receiveShut, received, sizeof(received), 0) == 0);
    Require(close_nid_postfix(receiveShut) == 0);
}

static void CheckPassedEnd(int type) {
    struct {
        std::uint32_t length = 20;
        int level = SocketLevel;
        int type = Rights;
        int padding = 0;
        int descriptor = -1;
        int tail = 0;
    } control;
    int carrier[2] = {-1, -1};
    int pair[2] = {-1, -1};
    Require(socketpair_nid_postfix(Unix, Stream, 0, carrier) == 0 && socketpair_nid_postfix(Unix, type, 0, pair) == 0);
    control.descriptor = pair[0];
    char text[] = "x";
    KernelIovec vector{text, 1};
    GuestMsghdr message{};
    message.iov = &vector;
    message.iovLength = 1;
    message.control = &control;
    message.controlLength = sizeof(control);
    Require(sendmsg_nid_postfix(carrier[0], &message, 0) == 1);
    Require(close_nid_postfix(pair[0]) == 0);
    control.descriptor = -1;
    message.controlLength = sizeof(control);
    Require(recvmsg_nid_postfix(carrier[1], &message, 0) == 1 && control.descriptor >= 0);
    char received[8]{};
    Require(Polled(pair[1], In | Out) == Out);
    Require(send_nid_postfix(pair[1], "there", 5, NoSignal) == 5);
    Require(recv_nid_postfix(control.descriptor, received, sizeof(received), 0) == 5 && std::memcmp(received, "there", 5) == 0);
    Require(send_nid_postfix(control.descriptor, "back", 4, NoSignal) == 4);
    Require(recv_nid_postfix(pair[1], received, sizeof(received), 0) == 4 && std::memcmp(received, "back", 4) == 0);
    for (const int descriptor : {carrier[0], carrier[1], pair[1], control.descriptor}) Require(close_nid_postfix(descriptor) == 0);
}

int main() {
    CheckHangUp(Stream);
    CheckHangUp(SequencedPacket);
    CheckResetOnReceive();
    CheckResetOnSend();
    CheckOtherReaders();
    CheckPassedEnd(Stream);
    CheckPassedEnd(Datagram);
    return 0;
}
