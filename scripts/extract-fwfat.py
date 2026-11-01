#!/usr/bin/env python3
"""List / extract files from a Qualcomm firmware partition (FAT16, no LFN needed).

`bluetooth_a` / `bluetooth_b` on zeus are plain FAT16 volumes, not raw blobs.
Knowing the exact filenames is what tells you which transport and which
firmware-load protocol a chip needs, so this is worth doing properly rather
than grepping strings out of the image.

usage:
    extract-fwfat.py <image>                list
    extract-fwfat.py <image> --extract DIR  extract
"""
import os
import sys


class Fat16:
    def __init__(self, data):
        self.d = data
        self.bps = int.from_bytes(data[11:13], "little")
        self.spc = data[13]
        self.rsvd = int.from_bytes(data[14:16], "little")
        self.nfats = data[16]
        self.rootent = int.from_bytes(data[17:19], "little")
        self.fatsz = int.from_bytes(data[22:24], "little")
        self.cluster_bytes = self.bps * self.spc
        self.fat_off = self.rsvd * self.bps
        self.root_off = (self.rsvd + self.nfats * self.fatsz) * self.bps
        self.data_off = self.root_off + self.rootent * 32

    def next_cluster(self, cl):
        return int.from_bytes(self.d[self.fat_off + cl * 2:self.fat_off + cl * 2 + 2],
                              "little")

    def chain(self, cl, limit=1 << 20):
        out = []
        while 2 <= cl < 0xFFF8 and len(out) < limit:
            out.append(cl)
            cl = self.next_cluster(cl)
        return out

    def read(self, cl, size):
        buf = bytearray()
        for c in self.chain(cl):
            off = self.data_off + (c - 2) * self.cluster_bytes
            buf += self.d[off:off + self.cluster_bytes]
            if len(buf) >= size:
                break
        return bytes(buf[:size])

    def _dir_bytes(self, cl, size):
        if cl == 0:                             # root directory
            return self.d[self.root_off:self.root_off + self.rootent * 32]
        return self.read(cl, size or (len(self.chain(cl)) * self.cluster_bytes))

    def _parse_dir(self, raw):
        """Yield (name, attr, size, first_cluster) from a flat directory blob."""
        lfn = []
        for i in range(0, len(raw) - 31, 32):
            e = raw[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5:
                lfn = []
                continue
            attr = e[11]
            if attr == 0x0F:                    # long-filename slot
                chunk = e[1:11] + e[14:26] + e[28:32]
                lfn.insert(0, chunk.decode("utf-16-le", "ignore").split("\0")[0])
                continue
            if attr & 0x08:                     # volume label
                lfn = []
                continue
            base = e[0:8].decode("latin-1").rstrip()
            ext = e[8:11].decode("latin-1").rstrip()
            # "." and ".." must not be rebuilt as "base + '.' + ext": for the
            # root parent that yields ".." which then strips to "" and the
            # walker recurses into its own directory forever.
            if e[0:1] == b".":
                short = base + ext
            else:
                short = base + ("." + ext if ext else "")
            name = "".join(lfn) if lfn else short
            lfn = []
            yield (name, attr, int.from_bytes(e[28:32], "little"),
                   int.from_bytes(e[26:28], "little"))

    def walk(self, cl=0, prefix="", depth=0):
        """Recursively yield (path, attr, size, first_cluster)."""
        if depth > 8:
            return
        for name, attr, size, first in self._parse_dir(self._dir_bytes(cl, 0)):
            if name in ("", ".", ".."):
                continue
            path = prefix + name
            yield path, attr, size, first
            if attr & 0x10:
                yield from self.walk(first, path + "/", depth + 1)


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__.strip().splitlines()[4].strip())

    data = open(sys.argv[1], "rb").read()
    fs = Fat16(data)
    outdir = None
    if "--extract" in sys.argv:
        outdir = sys.argv[sys.argv.index("--extract") + 1]
        os.makedirs(outdir, exist_ok=True)

    total = 0
    for path, attr, size, cl in fs.walk():
        if attr & 0x10:
            print("DIR  %s" % path)
            continue
        print("FILE %-46s %8d bytes" % (path, size))
        if not outdir:
            continue
        blob = fs.read(cl, size)
        dest = os.path.join(outdir, path.replace("/", "_"))
        with open(dest, "wb") as fh:
            fh.write(blob)
        total += len(blob)
    if outdir:
        print("\nwrote %d bytes to %s" % (total, outdir))


if __name__ == "__main__":
    main()
