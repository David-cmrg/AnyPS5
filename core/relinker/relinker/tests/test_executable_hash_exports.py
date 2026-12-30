"""An executable without DT_OS_SYMTABSZ declares its exports through DT_HASH or DT_GNU_HASH alone, as GNU ld
and lld write it. Its exports are kept on every target. A plain name gets the '#guest' suffix of bundled modules
on Linux and macOS, so a host library cannot bind to it; a name with '#' qualifiers and every name of an
executable with DT_OS_SYMTABSZ stay unsuffixed. A zero-size untyped symbol outside every PT_LOAD segment, such as
_end, and a symbol with GNU unique binding, which GCC gives inline variables, are reported and left out; a
nameless symbol is left out. Other exports follow the same rules as with DT_OS_SYMTABSZ."""

from pathlib import Path
import struct
import sys
import tempfile

from test_executable_export_bounds import FUNC, GLOBAL, LOCAL, NOTYPE, OBJECT, TARGETS, fail_lines, relink
from test_executable_export_bounds import image as single_symbol_image
from test_gnu_hash_analysis import name_hash
from test_linux_executable_exports import DT_GNU_HASH, DT_HASH, DT_OS_SYMTABSZ, DT_STRSZ, DT_STRTAB, DT_SYMTAB
from test_linux_executable_exports import dynamic_tags, file_offset, read_cstr
from test_macos_executable_exports import exports as macos_exports
from test_windows_executable_exports import exports as windows_exports

GNU_UNIQUE = 10
SYMBOLS = [
    ("malloc", FUNC, GLOBAL, 0, 0x200, 6),
    ("table", OBJECT, GLOBAL, 0, 0x1100, 8),
    ("qualified#A#B", FUNC, GLOBAL, 0, 0x200, 6),
    ("__bss_start", NOTYPE, GLOBAL, 0, 0x1ff0, 0),
    ("_etext", NOTYPE, GLOBAL, 0, 0x2000, 0),
    ("_end", NOTYPE, GLOBAL, 0, 0x2008, 0),
    ("unique", OBJECT, GNU_UNIQUE, 0, 0x1100, 8),
    ("", FUNC, GLOBAL, 0, 0x200, 6),
    ("hidden", FUNC, GLOBAL, 2, 0x200, 6),
    ("local", FUNC, LOCAL, 0, 0x200, 6),
]
PLAIN = {"malloc", "table", "__bss_start"}


def sysv_hash(names):
    return DT_HASH, struct.pack("<III", 1, len(names) + 1, 1) + struct.pack(f"<{len(names) + 1}I", 0, *range(2, len(names) + 1), 0)


def gnu_hash(names):
    chain = [name_hash(name) & ~1 for name in names]
    chain[-1] |= 1
    return DT_GNU_HASH, struct.pack("<IIIIQI", 1, 1, 1, 0, 0xffffffffffffffff, 1) + struct.pack(f"<{len(chain)}I", *chain)


def empty_gnu_hash(names):
    return DT_GNU_HASH, struct.pack("<IIIIQI", 1, 1, 1, 0, 0, 0)


def image(symbols, table):
    data = single_symbol_image("", NOTYPE, 0, 0, LOCAL, 0, 0, False)
    strings = b"\0"
    for index, (name, kind, binding, visibility, value, size) in enumerate(symbols):
        name_offset = len(strings) if name else 0
        if name:
            strings += name.encode() + b"\0"
        struct.pack_into("<IBBHQQ", data, 0x4918 + index * 24, name_offset, binding << 4 | kind, visibility, 1, value, size)
    data[0x4600:0x4600 + len(strings)] = strings
    struct.pack_into("<Q", data, 0x4800 + 1 * 16 + 8, len(strings))
    if table is None:
        tag, value = DT_OS_SYMTABSZ, (len(symbols) + 1) * 24
    else:
        tag, content = table([symbol[0] for symbol in symbols])
        value = 0xb00
        data[0x4b00:0x4b00 + len(content)] = content
    struct.pack_into("<qQ", data, 0x4800 + 7 * 16, tag, value)
    return data


def linux_exports(data):
    tags = dynamic_tags(data)
    strings, symbols = file_offset(data, tags[DT_STRTAB]), file_offset(data, tags[DT_SYMTAB])
    count, = struct.unpack_from("<I", data, file_offset(data, tags[DT_HASH]) + 4)
    entries = [struct.unpack_from("<IBBHQQ", data, symbols + index * 24) for index in range(1, count)]
    return {read_cstr(data, strings, tags[DT_STRSZ], entry[0]) for entry in entries if entry[3] != 0}


def exported_names(data, target):
    if target == "windows":
        return set(windows_exports(data))
    if target == "macos":
        return {name.removeprefix("_") for name in macos_exports(data)} - {"_mh_execute_header"}
    return linux_exports(data)


def main():
    relinker = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="anyps5-hash-exports-") as directory:
        for flags, target in TARGETS.items():
            suffix = "" if target == "windows" else "#guest"
            for table in (sysv_hash, gnu_hash):
                run = f"{table.__name__}-{target}"
                result, output = relink(relinker, directory, run, image(SYMBOLS, table), flags)
                assert result.returncode == 0, (run, result.stdout, result.stderr)
                expected = {name + suffix for name in PLAIN} | {"qualified"}
                assert exported_names(output.read_bytes(), target) == expected, (run, exported_names(output.read_bytes(), target))
                for marker, address in (("_etext", "0x2000"), ("_end", "0x2008")):
                    message = f"Executable marker {marker} at {address} is outside every PT_LOAD segment and is not exported"
                    assert result.stdout.count(message) == 1, (run, result.stdout)
                message = "Executable symbol unique has GNU unique binding and is not exported"
                assert result.stdout.count(message) == 1, (run, result.stdout)

                outside = [("table", OBJECT, GLOBAL, 0, 0x9000, 8)]
                result, output = relink(relinker, directory, "outside-" + run, image(outside, table), flags)
                assert result.returncode == 2 and not output.exists(), (run, result.stdout, result.stderr)
                assert fail_lines(result.stderr) == [
                    "FAIL: Executable export table at 0x9000 (8 bytes) does not fit inside a PT_LOAD segment (offset 0x4918)"], (run, result.stderr)

            run = f"empty-{target}"
            result, output = relink(relinker, directory, run, image(SYMBOLS, empty_gnu_hash), flags)
            assert result.returncode == 0, (run, result.stdout, result.stderr)
            assert exported_names(output.read_bytes(), target) == set(), (run, exported_names(output.read_bytes(), target))

            run = f"sized-{target}"
            result, output = relink(relinker, directory, run, image(SYMBOLS[:3], None), flags)
            assert result.returncode == 0, (run, result.stdout, result.stderr)
            assert exported_names(output.read_bytes(), target) == {"malloc", "table", "qualified"}, (run, exported_names(output.read_bytes(), target))
    print("Executable hash export tests passed")


if __name__ == "__main__":
    main()
