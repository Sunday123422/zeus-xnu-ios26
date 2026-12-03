#!/bin/bash
# Stage Apple's open source HFS for the NEGRONI built-in filesystem (bsd/negroni_hfs) on xnu-12377.
# This is the 12377 replacement for slop's 0026-stage-hfs.sh (which pairs hfs-627 with xnu-8796).
# apply-series.py runs it from the XNU source root after the base patches, before the series.
#
# Offline fallback: if a checkout of the sources exists (HFS_SRC, or ~/zeus-cache/hfs715),
# it is used instead of the git fetch; the build Mac's own network cannot reach github.
set -euo pipefail

[[ "${MACHINE_CONFIG:-}" == NEGRONI ]] || exit 0
if [[ "${MACOS_VERSION:-}" != "26.5" ]]; then
    echo 'NEGRONI HFS integration for 12377 requires MACOS_VERSION=26.5' >&2
    exit 1
fi
[[ -f bsd/kern/bsd_init.c ]] || exit 1

hfs_sha=124b970fd5390f1c2cd6f985478616a04f6eeb1f
hfs_src=${HFS_SRC:-}
if [[ -z "$hfs_src" && -f "$HOME/zeus-cache/hfs715/core/hfs.h" ]]; then
    hfs_src=$HOME/zeus-cache/hfs715
fi

hfs_tmp=
if [[ -z "$hfs_src" ]]; then
    # hfs-715.120.4 is the tag published with the macOS 26.5 (xnu-12377.121.6) sources.
    # Fetch the immutable commit, never a moving branch/tag.
    hfs_tmp=$(mktemp -d)
    trap 'rm -rf "$hfs_tmp"' EXIT
    git init -q "$hfs_tmp"
    git -C "$hfs_tmp" fetch -q --depth 1 \
        https://github.com/apple-oss-distributions/hfs "$hfs_sha"
    git -C "$hfs_tmp" checkout -q FETCH_HEAD
    [[ "$(git -C "$hfs_tmp" rev-parse HEAD)" == "$hfs_sha" ]]
    hfs_src=$hfs_tmp
else
    echo "using cached hfs sources: $hfs_src"
fi

python3 - "$hfs_src" <<'PY'
from pathlib import Path
import shutil
import sys

source = Path(sys.argv[1])
target = Path('bsd/negroni_hfs')
if target.exists():
    raise SystemExit(f'refusing to overwrite existing HFS sources: {target}')
# Preserve upstream copyright/license headers; no downloaded sources in git.
for directory in ('core', 'hfs_encodings'):
    shutil.copytree(source / directory, target / directory)

# NEGRONI has no AppleKeyStore (content protection is not built, see
# negroni_hfs_compat.h); its header is only needed for the key-wrapping API.
path = target / 'core' / 'hfs_iokit.h'
text = path.read_text()
include = '#include <AppleKeyStore/AppleKeyStoreFSServices.h>\n'
first = 'int hfs_unwrap_key('
end = '__END_DECLS'
if text.count(include) != 1 or text.count(first) != 1 or text.count(end) != 1:
    raise SystemExit(f'HFS source changed: {path}')
text = text.replace(include, '#if CONFIG_PROTECT\n' + include + '#endif\n')
i, j = text.index(first), text.index(end)
text = text[:i] + '#if CONFIG_PROTECT\n' + text[i:j].rstrip('\n') + '\n#endif\n\n' + text[j:]
path.write_text(text)
PY

# Kernel builds use -nostdinc; HFS's kext-config.h needs the SDK's target macros.
hfs_sdk=$(xcrun --sdk macosx --show-sdk-path)
cp "$hfs_sdk/usr/include/TargetConditionals.h" bsd/negroni_hfs/
echo "Staged hfs-715.120.4 ($hfs_sha) for NEGRONI on xnu-12377"
