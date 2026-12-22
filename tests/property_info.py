#!/usr/bin/env python3
"""Write the smallest /dev/__properties__/property_info that Android 12 accepts: one context and one type for each name."""
import pathlib
import struct
import sys

data = bytearray(24)


def words(*values):
    offset = len(data)
    data.extend(struct.pack(f"<{len(values)}I", *values))
    return offset


def string(text):
    offset = len(data)
    data.extend(text.encode() + b"\0")
    data.extend(b"\0" * (-len(data) % 4))
    return offset


def table(text):
    offset = words(1, 0)
    struct.pack_into("<I", data, offset + 4, string(text))
    return offset


contexts = table("u:object_r:default_prop:s0")
types = table("string")
entry = words(string("root"), len("root"), 0, 0)
root = words(entry, 0, 0, 0, 0, 0, 0)
struct.pack_into("<6I", data, 0, 1, 1, len(data), contexts, types, root)

directory = pathlib.Path(sys.argv[1])
directory.mkdir(parents=True, exist_ok=True)
(directory / "property_info").write_bytes(data)
(directory / "property_info").chmod(0o644)
