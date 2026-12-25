#!/usr/bin/env python3
"""Show or set the PSVR bits in a PS4 param.sfo.

Both ATTRIBUTE bits are documented on psdevwiki.com/ps4/Param.sfo:
  0x00004000  PSVR supported
  0x04000000  PSVR required: the PS4 itself asks for the headset when the app starts
              (reported by the ALVR-PS4 project for its own app)
Changing the file writes <file>.bak first and never overwrites an existing backup.

    python sfo_vr_flag.py show    param.sfo
    python sfo_vr_flag.py set     param.sfo    supported
    python sfo_vr_flag.py require param.sfo    supported + required
"""
import os
import struct
import sys

PSVR_SUPPORTED = 0x00004000
PSVR_REQUIRED = 0x04000000
COMMANDS = {"show": 0, "set": PSVR_SUPPORTED, "require": PSVR_SUPPORTED | PSVR_REQUIRED}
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


def with_bits(data, bits=PSVR_SUPPORTED):
    offset = find_attribute(data)
    out = bytearray(data)
    struct.pack_into("<I", out, offset, read_attribute(data) | bits)
    return bytes(out)


def set_file(path, bits=PSVR_SUPPORTED):
    """Set the bits. Returns False when they were already set and nothing was written."""
    with open(path, "rb") as handle:
        original = handle.read()
    patched = with_bits(original, bits)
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
    if len(argv) != 3 or argv[1] not in COMMANDS:
        print(__doc__)
        return 2
    bits, path = COMMANDS[argv[1]], argv[2]
    try:
        with open(path, "rb") as handle:
            before = read_attribute(handle.read())
        supported = "yes" if before & PSVR_SUPPORTED else "no"
        required = "yes" if before & PSVR_REQUIRED else "no"
        print(f"ATTRIBUTE = 0x{before:08x}, PSVR supported: {supported}, required: {required}")
        if bits:
            if set_file(path, bits):
                print(f"ATTRIBUTE = 0x{before | bits:08x}, backup at {path}.bak")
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
