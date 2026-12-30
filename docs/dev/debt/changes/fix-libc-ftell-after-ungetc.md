# libc

## add Unknown function info

- [ftell, ftello and fgetpos after ungetc](../../../core/libs/prx/libc/src/FileAndHeap.cpp) (libc) - characters pushed back at the start of a file put the position before it; the three calls and a `SEEK_CUR` seek then fail with `ESPIPE`, as FreeBSD 11.4's [`ftello`](https://github.com/freebsd/freebsd-src/blob/release/11.4.0/lib/libc/stdio/ftell.c#L66-L84) and `_fseeko` do. Not measured on a PS5; the `errno` of the console's `_Fgpos` is unknown. macOS keeps its own `ftello`, which was not run.
