#!/usr/bin/env python3
"""Show or set the "PSVR supported" bit in a PS4 param.sfo.

The bit (ATTRIBUTE 0x00004000) is documented on psdevwiki.com/ps4/Param.sfo.
`set` writes <file>.bak first and never overwrites an existing backup.

    python sfo_vr_flag.py show param.sfo
    python sfo_vr_flag.py set  param.sfo
"""
import os
import struct
import sys

PSVR_SUPPORTED = 0x00004000
MAGIC = b"\x00PSF"
FORMAT_INT32 = 0x0404
HEADER = struct.Struct("<4sIIII")  # magic, version, key table, data table, entry count
ENTRY = struct.Struct("<HHIII")    # key offset, format, length, max length, data offset
MAX_ENTRIES = 256


class SfoError(ValueError):
    pass


def find_attribute(data):
    """Return the file offset of the ATTRIBUTE value, validating everything on the way."""
    if len(data) < HEADER.size:
        raise SfoError("file is shorter than a PSF header")
    magic, _version, key_table, data_table, count = HEADER.unpack_from(data, 0)
    if magic != MAGIC:
        raise SfoError("not a param.sfo (bad magic)")
    if count > MAX_ENTRIES or HEADER.size + count * ENTRY.size > len(data):
        raise SfoError("index table does not fit in the file")
    if key_table > len(data) or data_table > len(data):
        raise SfoError("table offset is past the end of the file")

    found = None
    for index in range(count):
        key_offset, fmt, length, max_length, data_offset = ENTRY.unpack_from(
            data, HEADER.size + index * ENTRY.size)
        start = key_table + key_offset
        end = data.find(b"\x00", start)
        if start >= len(data) or end < 0:
            raise SfoError("key name runs past the end of the file")
        value_at = data_table + data_offset
        if length > max_length or value_at + max_length > len(data):
            raise SfoError("value runs past the end of the file")
        if data[start:end] == b"ATTRIBUTE":
            if fmt != FORMAT_INT32 or length != 4 or max_length < 4:
                raise SfoError("ATTRIBUTE is not a 32-bit integer")
            if found is not None:
                raise SfoError("ATTRIBUTE appears twice")
            found = value_at
    if found is None:
        raise SfoError("no ATTRIBUTE entry")
    return found


def read_attribute(data):
    return struct.unpack_from("<I", data, find_attribute(data))[0]


def with_psvr_bit(data):
    offset = find_attribute(data)
    out = bytearray(data)
    struct.pack_into("<I", out, offset, read_attribute(data) | PSVR_SUPPORTED)
    return bytes(out)


def set_file(path):
    """Set the bit. Returns False when it was already set and nothing was written."""
    with open(path, "rb") as handle:
        original = handle.read()
    patched = with_psvr_bit(original)
    if patched == original:
        return False
    with open(path + ".bak", "xb") as handle:  # fails if a backup already exists
        handle.write(original)
    temporary = path + ".tmp"
    with open(temporary, "wb") as handle:
        handle.write(patched)
        handle.flush()
        os.fsync(handle.fileno())
    os.replace(temporary, path)
    with open(path, "rb") as handle:
        if handle.read() != patched:
            raise SfoError("readback does not match, restore the .bak")
    return True


def main(argv):
    if len(argv) != 3 or argv[1] not in ("show", "set"):
        print(__doc__)
        return 2
    command, path = argv[1], argv[2]
    try:
        with open(path, "rb") as handle:
            before = read_attribute(handle.read())
        state = "set" if before & PSVR_SUPPORTED else "not set"
        print(f"ATTRIBUTE = 0x{before:08x}, PSVR supported: {state}")
        if command == "set":
            if set_file(path):
                print(f"ATTRIBUTE = 0x{before | PSVR_SUPPORTED:08x}, backup at {path}.bak")
            else:
                print("already set, nothing written")
    except FileExistsError:
        print(f"error: {path}.bak already exists, move it away first", file=sys.stderr)
        return 1
    except (OSError, SfoError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
