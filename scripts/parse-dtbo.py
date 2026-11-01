#!/usr/bin/env python3
"""Minimal Android DTBO + flattened-device-tree parser.

No libfdt dependency: walks the FDT structure block by hand.
Used to recover zeus hardware facts (SPI instance, GPIOs, panel timing)
straight from the backed-up dtbo partition.
"""
import struct
import sys
import zlib

DTBO_MAGIC = 0xD7B7AB1E
FDT_MAGIC = 0xD00DFEED

FDT_BEGIN_NODE = 1
FDT_END_NODE = 2
FDT_PROP = 3
FDT_NOP = 4
FDT_END = 9


def dtbo_entries(blob):
    # AOSP stores dt_table_header little-endian, but QCOM bootloader-produced
    # dtbo images in the wild are big-endian. Detect instead of assuming.
    for end in ("<", ">"):
        magic = struct.unpack_from(end + "I", blob, 0)[0]
        if magic == DTBO_MAGIC:
            order = end
            break
    else:
        raise SystemExit("not a DTBO image (magic %08x / %08x)"
                         % (struct.unpack_from("<I", blob, 0)[0],
                            struct.unpack_from(">I", blob, 0)[0]))
    total_size, header_size, entry_size, count, off, page, ver = struct.unpack_from(
        order + "7I", blob, 4)
    out = []
    for i in range(count):
        p = off + i * entry_size
        dt_size, dt_off, dt_id, dt_rev = struct.unpack_from(order + "4I", blob, p)
        custom = struct.unpack_from(order + "4I", blob, p + 16) if entry_size >= 32 else (0, 0, 0, 0)
        out.append(dict(index=i, size=dt_size, offset=dt_off, id=dt_id,
                        rev=dt_rev, custom=custom))
    return out, total_size, ver


def maybe_inflate(data):
    """dtbo entries are conventionally gzip-compressed FDTs."""
    if len(data) >= 2 and data[0] == 0x1F and data[1] == 0x8B:
        return zlib.decompress(data, 16 + zlib.MAX_WBITS)
    return data


class Fdt:
    def __init__(self, blob):
        (magic, totalsize, off_struct, off_strings, off_rsvmap, version,
         last_comp, boot_cpuid, size_strings, size_struct) = struct.unpack_from(
             ">10I", blob, 0)
        if magic != FDT_MAGIC:
            raise ValueError("bad FDT magic %08x" % magic)
        self.blob = blob
        self.off_struct = off_struct
        self.off_strings = off_strings
        self.size_struct = size_struct
        self.version = version
        self.totalsize = totalsize

    def _string(self, off):
        end = self.blob.index(b"\0", self.off_strings + off)
        return self.blob[self.off_strings + off:end].decode("utf-8", "replace")

    def walk(self):
        """Yield (path, props dict) for every node."""
        p = self.off_struct
        path = []
        props = {}
        while True:
            tag = struct.unpack_from(">I", self.blob, p)[0]
            p += 4
            if tag == FDT_BEGIN_NODE:
                end = self.blob.index(b"\0", p)
                name = self.blob[p:end].decode("utf-8", "replace")
                p = end + 1
                p = (p + 3) & ~3
                path.append(name)
                props = {}
            elif tag == FDT_END_NODE:
                full = "/" + "/".join(x for x in path if x)
                yield full, props
                if path:
                    path.pop()
                props = {}
            elif tag == FDT_PROP:
                ln, nameoff = struct.unpack_from(">II", self.blob, p)
                p += 8
                val = self.blob[p:p + ln]
                p = (p + ln + 3) & ~3
                props[self._string(nameoff)] = val
            elif tag == FDT_NOP:
                continue
            elif tag == FDT_END:
                return
            else:
                raise ValueError("bad FDT tag %d at %d" % (tag, p))


def fmt_prop(val):
    """Render a property value in the most useful of string/u32/bytes form."""
    if len(val) and val[-1] == 0 and all(32 <= c < 127 or c == 0 for c in val):
        try:
            return repr(val[:-1].decode("ascii"))
        except UnicodeDecodeError:
            pass
    if len(val) % 4 == 0 and len(val):
        words = struct.unpack(">%dI" % (len(val) // 4), val)
        if all(w < 0x10000 for w in words):
            words_le = struct.unpack("<%dI" % (len(val) // 4), val)
            return "u32be=%s u32le=%s" % (list(words), list(words_le))
        return "u32be=%s" % (list(words),)
    return val.hex()


def main():
    path = sys.argv[1]
    grep = sys.argv[2].lower() if len(sys.argv) > 2 else None
    blob = open(path, "rb").read()
    entries, total, ver = dtbo_entries(blob)
    print("DTBO v%d total=%d entries=%d" % (ver, total, len(entries)))
    for e in entries:
        raw = blob[e["offset"]:e["offset"] + e["size"]]
        try:
            fdt_blob = maybe_inflate(raw)
            fdt = Fdt(fdt_blob)
        except Exception as exc:  # noqa: BLE001
            print("  [%02d] id=%08x rev=%08x  <unparsable: %s>" % (e["index"], e["id"], e["rev"], exc))
            continue
        model = ""
        nodes = list(fdt.walk())
        for p, pr in nodes:
            if p == "/" and "model" in pr:
                model = pr["model"].rstrip(b"\0").decode("utf-8", "replace")
        print("  [%02d] id=%08x rev=%08x size=%-8d nodes=%-5d model=%s"
              % (e["index"], e["id"], e["rev"], e["size"], len(nodes), model))

    if len(sys.argv) > 3:
        sel = int(sys.argv[3])
        raw = blob[entries[sel]["offset"]:entries[sel]["offset"] + entries[sel]["size"]]
        fdt = Fdt(maybe_inflate(raw))
        for p, pr in fdt.walk():
            hay = (p + " " + " ".join(pr.keys()) + " " + " ".join(
                fmt_prop(v) for v in pr.values())).lower()
            if grep and grep not in hay:
                continue
            print("\n" + p)
            for k, v in pr.items():
                print("    %-28s %s" % (k, fmt_prop(v)))


if __name__ == "__main__":
    main()
