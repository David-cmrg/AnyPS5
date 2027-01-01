# libkernel

## add Functional

- [shutdown and accept on a listening socket](../../../core/libs/prx/libkernel/Socket/src/Udp.cpp) (libkernel) - unmeasured on a console. Shutting either side fails with `ENOTCONN`; a blocking `accept` then takes the queued connections and after that fails with `ECONNABORTED`, a non-blocking one with `EAGAIN`, as FreeBSD 11.4's [`soshutdown`](https://github.com/freebsd/freebsd-src/blob/release/11.4.0/sys/kern/uipc_socket.c#L2352-L2383) and [`kern_accept4`](https://github.com/freebsd/freebsd-src/blob/release/11.4.0/sys/kern/uipc_syscalls.c#L383-L392) do. Shutting the write side also ends the listen state, as [`tcp_usrclosed`](https://github.com/freebsd/freebsd-src/blob/release/11.4.0/sys/netinet/tcp_usrreq.c#L2046-L2060) does, but Windows and macOS hosts keep taking new connections. On Linux the host closes the listener for the read side too, so queued connections are lost and new ones are refused.
