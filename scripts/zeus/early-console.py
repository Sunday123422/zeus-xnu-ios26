#!/usr/bin/env python3
"""Point the negroni bootstrap console at zeus's panel.

`osfmk/arm64/negroni_early.c` (added by the negroni series) prints early boot
stages straight into the framebuffer.  Its geometry is compiled for the OnePlus
10 Pro: 1080x2412 with 1080-pixel rows.

zeus is 1440x3200 with 5760-byte rows, so every line lands on the wrong
scanline: the "NEGRONI EARLY nn: ..." text smears and the per-stage bars turn
into a handful of dashes near the bottom of the panel.  That is exactly what
the phone showed after the first successful kernel hand-off -- proof that the
kernel was running, but unreadable.

Run after the negroni series (workflow hook `ZEUS_XNU`) so it edits the final
source.  Idempotent: re-running on an already patched tree is a no-op.
"""

import re
import sys
from pathlib import Path

if len(sys.argv) != 2:
    sys.exit("usage: early-console.py <xnu tree>")

path = Path(sys.argv[1]) / "osfmk/arm64/negroni_early.c"
if not path.is_file():
    sys.exit(f"zeus: {path} missing; is the negroni series applied?")

OLD_NEW = {
    "EARLY_WIDTH": ("1080u", "1440u"),
    "EARLY_HEIGHT": ("2412u", "3200u"),
    "EARLY_STRIDE": ("(4320u / 4)", "(5760u / 4)"),
}

text = path.read_text()
report = []

for name, (old, new) in OLD_NEW.items():
    found = re.search(rf"^#define {name} +{re.escape(old)}[ \t]*$", text, re.M)
    if found:
        text = text[: found.start()] + f"#define {name} {new}" + text[found.end():]
        report.append(f"{name} {old} -> {new}")
        continue

    if re.search(rf"^#define {name} +{re.escape(new)}[ \t]*$", text, re.M):
        report.append(f"{name} already {new}")
        continue

    sys.exit(f"zeus: unexpected {name} definition in {path}")

path.write_text(text)
print("zeus early console: " + "; ".join(report))
