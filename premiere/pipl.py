#!/usr/bin/env python3
"""Writes the PiPL, the resource that describes the effect to Adobe's programs.

usage: pipl.py mac|windows OUT NAME CATEGORY MATCH_NAME ENTRY API_VERSION EFFECT_VERSION FLAGS FLAGS2
mac      OUT is the .rsrc file that belongs in the bundle's Resources
windows  OUT is an .rc file for the resource compiler
API_VERSION is major.minor. What it says has to match what effect.cpp answers.
"""
import struct
import sys

ID = 16000      # the number Adobe's samples use


def properties(mac, name, category, match, entry, api, version, flags, flags2):
    order = ">" if mac else "<"

    def code(text):                         # four letters, in the order of the machine
        return text.encode("ascii") if mac else text.encode("ascii")[::-1]

    def number(value):
        return struct.pack(order + "I", value)

    def pair(a, b):
        return struct.pack(order + "HH", a, b)

    def filled(data):                       # Windows counts the filling as part of the text
        return data if mac else data + bytes(-len(data) % 4)

    def text(value):
        data = value.encode("ascii")
        if not 0 < len(data) <= 31:
            raise SystemExit(f"names are 1 to 31 letters long: {value}")
        return filled(bytes([len(data)]) + data)

    major, minor = (int(n) for n in api.split("."))
    rows = [("kind", code("eFKT")), ("name", text(name)), ("catg", text(category))]
    if mac:
        rows.append(("ma64", text(entry)))
    else:
        rows.append(("8664", filled(entry.encode("ascii") + b"\0")))
    rows += [
        ("ePVR", pair(2, 0)),
        ("eSVR", pair(major, minor)),
        ("eVER", number(version)),
        ("eINF", struct.pack(">H", 0) if mac else number(0)),
        ("eGLO", number(flags)),
        ("eGL2", number(flags2)),
        ("eMNA", text(match)),
        ("aeFL", number(8)),                # what Adobe's samples pass
    ]
    out = b"" if mac else struct.pack("<H", 1)
    out += number(0) + number(len(rows))
    for key, data in rows:
        out += code("8BIM") + code(key) + number(0) + number(len(data)) + data + bytes(-len(data) % 4)
    return out


def resource_file(data):
    """A Mac resource file with this one resource."""
    body = struct.pack(">I", len(data)) + data
    head = struct.pack(">IIII", 256, 256 + len(body), len(body), 50)
    table = head + bytes(8) + struct.pack(">HH", 28, 50)
    table += struct.pack(">H4sHH", 0, b"PiPL", 0, 10)
    table += struct.pack(">hHII", ID, 0xFFFF, 0, 0)
    assert len(table) == 50
    return head + bytes(240) + body + table


def main():
    if len(sys.argv) != 11 or sys.argv[1] not in ("mac", "windows"):
        raise SystemExit(__doc__)
    mac, out, words, numbers = sys.argv[1] == "mac", sys.argv[2], sys.argv[3:8], sys.argv[8:]
    data = properties(mac, *words, *(int(n, 0) for n in numbers))
    if mac:
        with open(out, "wb") as f:
            f.write(resource_file(data))
    else:
        with open(out, "w") as f:
            f.write(f"{ID} PiPL BEGIN\n")
            f.write(",\n".join(f"0x{n:04X}" for (n,) in struct.iter_unpack("<H", data)))
            f.write("\nEND\n")


main()
