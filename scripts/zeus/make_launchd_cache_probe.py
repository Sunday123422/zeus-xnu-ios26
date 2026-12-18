#!/usr/bin/env python3
"""Build a modified launchd service cache for zeus probe experiments.

launchd on iOS 26 loads system services from the signed binary plist
/System/Library/xpc/launchd.plist (via launchd_cache_loader), not by scanning
/System/Library/LaunchDaemons. This script adds one RunAtLoad LaunchDaemon
entry to that cache; the NEGROUSR payload then writes it back to the root
filesystem at boot. The original cache must be kept for restoring.
"""
import plistlib, sys
src = sys.argv[1] if len(sys.argv) > 1 else 'work/launchd-cache.plist'
out = sys.argv[2] if len(sys.argv) > 2 else 'work/launchd-cache-probe.plist'
prog = sys.argv[3:] or ['/private/var/db/zeusprobe/zeusprobe', '20']
p = plistlib.load(open(src, 'rb'))
key = '/System/Library/LaunchDaemons/com.zeus.probe.plist'
p['LaunchDaemons'][key] = {
    'Label': 'com.zeus.probe',
    'ProgramArguments': prog,
    'RunAtLoad': True,
    'KeepAlive': False,
    'ThrottleInterval': 10,
    'StandardOutPath': '/dev/console',
    'StandardErrorPath': '/dev/console',
}
with open(out, 'wb') as f:
    plistlib.dump(p, f, fmt=plistlib.FMT_BINARY, sort_keys=False)
print('wrote', out)
