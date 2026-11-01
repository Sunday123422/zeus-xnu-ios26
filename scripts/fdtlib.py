#!/usr/bin/env python3
"""Minimal flattened-device-tree helpers (no libfdt).

Handles the two containers we care about on this device:
  * Android DTBO images (both little-endian AOSP and big-endian QCOM headers)
  * raw FDT blobs, optionally gzip-compressed inside a dtbo entry

The walker keeps a per-node property stack, so container nodes report their
own properties instead of the last child's.
"""
import struct
import zlib

DTBO_MAGIC = 0xD7B7AB1E
FDT_MAGIC = 0xD00DFEED

FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_NOP = 4
FDT_END = 9

GZIP_MAGIC = b"\x1f\x8b"


def dtbo_entries(blob):
    """Return (entries, version). Each entry is {index, size, offset, id, rev}."""
    order = None
    for end in ("<", ">"):
        if struct.unpack_from(end + "I", blob, 0)[0] == DTBO_MAGIC:
            order = end
            break
    if order is None:
        return None
    (_total, _hdr, entry_size, count, off, _page,
     ver) = struct.unpack_from(order + "7I", blob, 4)
    out = []
    for i in range(count):
        p = off + i * entry_size
        size, eoff, eid, rev = struct.unpack_from(order + "4I", blob, p)
        out.append(dict(index=i, size=size, offset=eoff, id=eid, rev=rev))
    return out, ver


def maybe_inflate(data):
    if data[:2] == GZIP_MAGIC:
        return zlib.decompress(data, 16 + zlib.MAX_WBITS)
    return data


class Fdt:
    def __init__(self, blob):
        (magic, total, self.off_struct, self.off_strings, _rsv, self.version,
         _lc, _bc, self.size_strings,
         self.size_struct) = struct.unpack_from(">10I", blob, 0)
        if magic != FDT_MAGIC:
            raise ValueError("bad FDT magic 0x%08x" % magic)
        self.blob = blob
        self.total = total

    def _str(self, off):
        base = self.off_strings + off
        end = self.blob.index(b"\0", base)
        return self.blob[base:end].decode("utf-8", "replace")

    def walk(self):
        """Yield (path, props) for every node, properties fully populated."""
        blob = self.blob
        p = self.off_struct
        path = []
        stack = [{}]          # parallel to `path`
        while True:
            tag = struct.unpack_from(">I", blob, p)[0]
            p += 4
            if tag == FDT_BEGIN_NODE:
                end = blob.index(b"\0", p)
                name = blob[p:end].decode("utf-8", "replace")
                p = (end + 1 + 3) & ~3
                path.append(name)
                stack.append({})
            elif tag == FDT_END_NODE:
                props = stack.pop()
                yield "/" + "/".join(x for x in path if x), props
                path.pop()
            elif tag == FDT_PROP:
                ln, nameoff = struct.unpack_from(">II", blob, p)
                p += 8
                stack[-1][self._str(nameoff)] = blob[p:p + ln]
                p = (p + ln + 3) & ~3
            elif tag == FDT_NOP:
                continue
            elif tag == FDT_END:
                return
            else:
                raise ValueError("bad FDT tag %d at offset %d" % (tag, p))

    def paths(self):
        return [p for p, _ in self.walk()]


def find_fdts(data):
    """Locate raw FDT blobs inside a boot/vendor_boot image."""
    out, i = [], 0
    while True:
        i = data.find(b"\xd0\x0d\xfe\xed", i)
        if i < 0:
            return out
        total = struct.unpack_from(">I", data, i + 4)[0]
        if 1024 < total < 4 * 1024 * 1024 and i + total <= len(data):
            out.append((i, total))
        i += 1


def as_str(val):
    """Property value -> 'a' 'b' string list."""
    if not val:
        return ""
    parts = [x for x in val.rstrip(b"\0").split(b"\0") if x]
    try:
        return " ".join('"%s"' % x.decode() for x in parts)
    except UnicodeDecodeError:
        return val.hex()


def as_cells(val):
    """Property value -> big-endian cell list (FDT cells are big-endian)."""
    if not val or len(val) % 4:
        return None
    return list(struct.unpack(">%dI" % (len(val) // 4), val))


def fmt(key, val):
    if key in ("compatible", "model", "status", "clock-names", "pinctrl-names",
               "reg-names", "dma-names", "function", "pins", "label",
               "qcom,wireless-fw-name", "fts,fw-name", "fts,limit-name"):
        return as_str(val)
    cells = as_cells(val)
    if cells is not None and all(c < 0x10000000 for c in cells):
        return " ".join("0x%x" % c for c in cells)
    if cells is not None:
        return " ".join("0x%x" % c for c in cells)
    return val.hex()
