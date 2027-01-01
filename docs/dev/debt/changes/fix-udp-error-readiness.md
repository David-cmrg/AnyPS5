# libkernel

## add Functional

- [Pending error on a datagram socket](../../../core/libs/prx/libkernel/Socket/src/Udp.cpp) (libkernel) - unmeasured on a console. When a connected UDP socket has an ICMP port-unreachable reply pending, `poll` reports it through the requested read and write events and never as `POLLERR`, also on a libSceNet socket, as FreeBSD 11.4's [`sopoll_generic`](https://github.com/freebsd/freebsd-src/blob/release/11.4.0/sys/kern/uipc_socket.c#L3068-L3074) does. Known gaps on Linux: a `kevent` or equeue event reports the same error with `EV_EOF`, where [`filt_soread`](https://github.com/freebsd/freebsd-src/blob/release/11.4.0/sys/kern/uipc_socket.c#L3330) fires without it, and [`sceNetEpollWait`](../../../core/libs/prx/libSceNet/Export.cpp) reports it as bit 8 without the requested read event; what the console reports there is not known.
