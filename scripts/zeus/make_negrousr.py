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
    elif which == '59':
        build('work/payload-59-noop.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h56_noop.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '62':
        build('work/payload-62-h41-h58.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h41.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h58.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '61':
        build('work/payload-61-h40-h58.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h40.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h58.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '60':
        build('work/payload-60-h39-h57.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h39.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h57.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '58':
        build('work/payload-58-h55.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h55.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '57':
        build('work/payload-57-h54.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h54.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '56':
        build('work/payload-56-h53.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h53.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '55':
        build('work/payload-55-h52.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h52.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '54':
        build('work/payload-54-h51.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h51.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '53':
        build('work/payload-53-h50.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h50.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '52':
        build('work/payload-52-h49.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h49.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '51':
        build('work/payload-51-h48.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h48.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '50':
        build('work/payload-50-h47.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h47.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '49':
        build('work/payload-49-h46.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h46.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '48':
        build('work/payload-48-clearpinfo.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject_h45.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '47':
        build('work/payload-47-injectpext.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '46':
        build('work/payload-46-injectphotos.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '45':
        build('work/payload-45-injectupdate.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '44':
        build('work/payload-44-injectflat.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '43':
        build('work/payload-43-injectpoll.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '42':
        build('work/payload-42-injectstore.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '41':
        build('work/payload-41-storeinspect.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '40':
        build('work/payload-40-h38legacy.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h38.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '39':
        build('work/payload-39-appexinfo.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '38':
        build('work/payload-38-h37enc.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h37.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '37':
        build('work/payload-37-b64fix.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '36':
        build('work/payload-36-b64gallery.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '35':
        build('work/payload-35-h25logprobe.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h36.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/h25.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '34':
        build('work/payload-34-h35minprobe.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h35.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '33':
        build('work/payload-33-probecompact.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h34.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '32':
        build('work/payload-32-h34refresh.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h34.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '31':
        build('work/payload-31-h33cand.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h33.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '30':
        build('work/payload-30-probe21gallery.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h32.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '29':
        build('work/payload-29-h32static.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h32.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '28':
        build('work/payload-28-h31reset.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h31.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '27':
        build('work/payload-27-h30append.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h30.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '26':
        build('work/payload-26-h29createposter.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h29.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '25':
        build('work/payload-25-h28filelog.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h28.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '24':
        build('work/payload-24-h27diag.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h27.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '23':
        build('work/payload-23-h26injectposter.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h26.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '22':
        build('work/payload-22-h25launcher.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h25.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '21':
        build('work/payload-21-launcherprobe20.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/launcher', 0o100755, 'work/launcher'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-launcher.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '20':
        build('work/payload-20-probe20ent.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe20'),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-inject.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '19':
        build('work/payload-19-probe19inject.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe19'),
            ('/private/var/db/zeusprobe/inject.dylib', 0o100755, 'work/inject.dylib'),
            ('/private/var/db/zeusprobe/inject.log', 0o100666, b''),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-inject.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '18':
        build('work/payload-18-bundleprobe18.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe18'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-bundle.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '17':
        build('work/payload-17-bundleprobe17.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe17'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-bundle.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '16':
        build('work/payload-16-bundleprobe16.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe16'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-bundle.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '15':
        build('work/payload-15-bundleprobe15.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe15'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-bundle.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '14':
        build('work/payload-14-bundleprobe14.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe14'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-bundle.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '13':
        build('work/payload-13-bundleprobe13.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app', 0o040755, b''),
            ('/private/var/db/zeusprobe/PosterBoard.app/Info.plist', 0o100644, 'work/PosterBoard-Info.plist'),
            ('/private/var/db/zeusprobe/PosterBoard.app/PosterBoard', 0o100755, 'work/zeusprobe13'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-bundle.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '12':
        build('work/payload-12-h24probe12.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe12'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-now.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '11':
        build('work/payload-11-h24probe11now.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe11'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-now.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '10':
        build('work/payload-10-h24probe11.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h24.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe11'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '9':
        build('work/payload-9-h23probe10.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h23.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe10'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '8':
        build('work/payload-8-h22probe9.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h22.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe9'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '7':
        build('work/payload-7-h21probe8.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e-h21.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe8'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe-mobile.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe-mobile.plist'),
        ])
    elif which == '6':
        build('work/payload-6-probe7.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe7'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '5':
        build('work/payload-5-dirprobe.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Containers/Shared/SystemGroup', 0o040777, b''),
            ('/private/var/db/zeusprobe', 0o040755, b''),
            ('/private/var/db/zeusprobe/zeusprobe', 0o100755, 'work/zeusprobe6'),
            ('/System/Library/xpc/launchd.plist', 0o100644, 'work/launchd-cache-probe.plist'),
            ('/System/Library/LaunchDaemons/com.zeus.probe.plist', 0o100644, 'work/com.zeus.probe.plist'),
        ])
    elif which == '4':
        build('work/payload-4-posterdir.bin', [
            ('/System/Library/Extensions/NegroniMetal.bundle/NegroniMetal', 0o100755, 'work/NegroniMetal-arm64e.bin'),
            ('/private/var/db/negronimetal/metal.log', 0o100666, b''),
            ('/private/var/db/negronimetal/env', 0o100666,
             b'NEGRONIMETAL_OPEN_MS=120000\nNEGRONIMETAL_STRIKE_LIMIT=4\n'),
            ('/private/var/mobile/Library/PosterBoard', 0o040777, b''),
            ('/private/var/mobile/Library/PosterBoard/DataStore', 0o040777, b''),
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
