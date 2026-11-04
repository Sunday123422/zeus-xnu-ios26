#!/usr/bin/env python3
"""Add a zeus customisation hook to the kernel workflow.

Two edits, both anchored on exact existing text so a changed workflow fails
loudly instead of silently doing nothing:

  1. global env: ZEUS_XNU points at scripts/zeus/early-console.py
  2. a step right after the existing dxb hook that appends our hook to
     dxb/build.sh, so the customisation runs after the negroni series and
     before the compiler starts.
"""

import sys
from pathlib import Path

p = Path("/www/zeus-ios/kbuild/.github/workflows/kernel.yml")
t = p.read_text()

if "ZEUS_XNU" in t:
    print("already patched")
    sys.exit(0)

env_anchor = "  MACHINE_CONFIG: NEGRONI\n"
assert t.count(env_anchor) == 1, "env anchor changed"
t = t.replace(
    env_anchor,
    env_anchor + "  ZEUS_XNU: ${{ github.workspace }}/scripts/zeus/early-console.py\n",
)

step_anchor = "      - name: KDK headers\n"
assert t.count(step_anchor) == 1, "step anchor changed"

step = '''      - name: Patch dxb build.sh (zeus customisation hook)
        run: |
          set -euo pipefail
          python3 -I - dxb/build.sh <<'PY'
          import sys
          p = sys.argv[1]
          t = open(p).read()
          anchor = ('            [ "$rc" = 0 ] || { error "negroni series: unexpected result (series-report.txt)"; exit 1; }\\n'
                    '        fi\\n')
          assert t.count(anchor) == 1, "negroni series hook changed"
          zeus = ('        if [ -n "${ZEUS_XNU:-}" ]; then\\n'
                  '            python3 -I "${ZEUS_XNU}" "${WORK_DIR}/xnu" || { error "zeus customisation failed"; exit 1; }\\n'
                  '        fi\\n')
          open(p, "w").write(t.replace(anchor, anchor + zeus))
          print("zeus hook installed")
          PY

'''

t = t.replace(step_anchor, step + step_anchor)
p.write_text(t)
print("workflow patched: ZEUS_XNU env + hook step")
