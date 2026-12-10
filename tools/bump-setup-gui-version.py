#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Same-length version bump of the prebuilt warlords3-setup-gui wizard (window title/welcome text
"realmrun vX.Y.Z" and the online-wizard download name "warlords3-native-port-X.Y.Z-linux-").
The wizard has no source in this repo yet (BACKLOG); until it does, a release re-labels the previous
release's binary. Only bytes of the version text change; the ELF layout is untouched.
usage: bump-setup-gui-version.py OLD NEW IN OUT   (OLD/NEW must have equal length, e.g. 1.1.0 1.1.1)"""
import re, sys
old, new, src, dst = sys.argv[1:5]
assert len(old) == len(new), 'versions must have equal length'
b = bytearray(open(src, 'rb').read())
pat = re.compile(rb'(?<=v|-)' + re.escape(old.encode()))
hits = [m.start() for m in pat.finditer(b)]
ctx = [bytes(b[max(0, h - 12):h]) for h in hits]
ok = [c.endswith(b' v') or c.endswith(b'native-port-') for c in ctx]
if not hits or not all(ok):
    sys.exit('unexpected contexts: %r' % list(zip(hits, ctx)))
for h in hits:
    b[h:h + len(old)] = new.encode()
assert len(b) == len(open(src, 'rb').read())
open(dst, 'wb').write(bytes(b))
print('patched %d occurrence(s) %s -> %s: %s' % (len(hits), old, new, dst))
