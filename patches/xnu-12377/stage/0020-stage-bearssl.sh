#!/bin/bash
# Stage BearSSL (pinned, portable constant-time AES/MD5/SHA) for NEGRONI on xnu-12377.
# Same staging as slop's 0020-stage-bearssl.sh, with an offline fallback: if a checkout of
# the sources exists (BEARSSL_SRC, or ~/zeus-cache/bearssl), use it instead of the git fetch.
set -euo pipefail
[[ "${MACHINE_CONFIG:-}" == NEGRONI ]] || exit 0
[[ -f libkern/crypto/corecrypto_aes.c ]] || exit 1
bearssl_sha=7bea48e5e850ab4cafbe68d3765cdaba13a86d6f

bearssl_src=${BEARSSL_SRC:-}
if [[ -z "$bearssl_src" && -f "$HOME/zeus-cache/bearssl/inc/bearssl.h" ]]; then
    bearssl_src=$HOME/zeus-cache/bearssl
fi

bearssl_tmp=
if [[ -z "$bearssl_src" ]]; then
    bearssl_tmp=$(mktemp -d)
    trap 'rm -rf "$bearssl_tmp"' EXIT
    git init -q "$bearssl_tmp"
    git -C "$bearssl_tmp" fetch -q --depth 1 \
        https://www.bearssl.org/git/BearSSL "$bearssl_sha"
    git -C "$bearssl_tmp" checkout -q FETCH_HEAD
    [[ "$(git -C "$bearssl_tmp" rev-parse HEAD)" == "$bearssl_sha" ]]
    bearssl_src=$bearssl_tmp
else
    echo "using cached BearSSL sources: $bearssl_src"
fi

python3 - "$bearssl_src" <<'PY'
from pathlib import Path
import shutil
import sys

source = Path(sys.argv[1])
target = Path('libkern/crypto/negroni_bearssl')
if target.exists():
    raise SystemExit(f'refusing to overwrite existing AES source: {target}')
shutil.copytree(source / 'inc', target / 'inc')
(target / 'src/symcipher').mkdir(parents=True)
for file in ('inner.h', 'config.h'):
    shutil.copy2(source / 'src' / file, target / 'src' / file)
# XNU exports machine/limits.h instead of the userspace limits.h.
header = target / 'src/inner.h'
text = header.read_text()
assert text.count('#include <limits.h>') == 1
header.write_text(text.replace('#include <limits.h>',
    '#if defined(KERNEL)\n#include <machine/limits.h>\n'
    '#else\n#include <limits.h>\n#endif'))
for name in ('aes_ct', 'aes_ct_enc', 'aes_ct_dec', 'aes_ct_cbcenc', 'aes_ct_cbcdec'):
    shutil.copy2(source / 'src/symcipher' / (name + '.c'),
                 target / 'src/symcipher' / (name + '.c'))
# MD5, SHA-1 and SHA-384/512 for the legacy hash APIs, with their codecs.
for name in ('hash/md5.c', 'codec/dec32le.c', 'codec/enc32le.c',
             'hash/sha1.c', 'codec/dec32be.c', 'codec/enc32be.c',
             'hash/sha2big.c', 'codec/dec64be.c', 'codec/enc64be.c'):
    (target / 'src' / name).parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source / 'src' / name, target / 'src' / name)
shutil.copy2(source / 'LICENSE.txt', target / 'LICENSE.txt')
PY
echo "Staged BearSSL portable AES, MD5, SHA-1 and SHA-384/512 ($bearssl_sha) for NEGRONI"
