#!/usr/bin/env python3
import struct, sys
from pathlib import Path
TOTAL = 8192 * 4096
def build(out, entries):
    hdr = bytearray(4096)
    hdr[0:8] = b'NEGROUSR'
    struct.pack_into('<II', hdr, 8, 1, len(entries))
    data = bytearray()
    for i, (path, mode, src) in enumerate(entries):
        pb = path.encode('ascii')
        if len(pb) > 95: raise SystemExit('path too long '+path)
        off = 4096 + len(data)
        if isinstance(src, (bytes, bytearray)): d = bytes(src)
        else: d = Path(src).read_bytes()
        if (off + len(d)) > TOTAL: raise SystemExit('payload too big')
        e = bytearray(108)
        e[0:len(pb)] = pb
        struct.pack_into('<III', e, 96, mode, len(d), off)
        hdr[16+i*108:16+(i+1)*108] = e
        data += d
        data += b'\0' * ((-len(d)) % 4096)
        print(f'  {i}: {path} mode={oct(mode)} size={len(d)} off={off}')
    buf = bytes(hdr) + bytes(data)
    buf += b'\0' * (TOTAL - len(buf))
    Path(out).write_bytes(buf)
    print('wrote', out, len(buf), 'entries', len(entries), 'used', 4096+len(data))
if __name__ == '__main__':
    which = sys.argv[1]
    if which == 'T':
        build('work/payload-T-turnip.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/libvulkan_freedreno.dylib', 0o100755, 'work/libvulkan_freedreno-arm64e.dylib'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
        ])
    elif which == '0':
        build('work/payload-0-restorecache.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache.plist'),
        ])
    elif which == '3':
        build('work/payload-3-h20.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h20.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache.plist'),
        ])
    elif which == '2':
        build('work/payload-2-probe3c2.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe6'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == 'S':
        build('work/payload-S-probe3c.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe3'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe.plist'),
        ])
    elif which == 'R':
        build('work/payload-R-probe3.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe3'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == 'Q':
        build('work/payload-Q-probe.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == 'P':
        build('work/payload-P-plugin.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
        ])
