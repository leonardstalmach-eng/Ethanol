"""Writes emotes.bin for the plugin: every emote at 15 frames a second, the added turn of each bone and the root's place."""
import struct, sys
import numpy as np
from rig import *; import moves
NUL = 0xFE8F
def tag(n):
    h = 0
    for c in ('SKEL_' + n).upper():
        h = ((h << 4) + ord(c)) & 0xffffffff; g = h & 0xf0000000
        if g: h ^= g >> 24
        h &= ~g & 0xffffffff
    return h % NUL + 0x170
KNOWN = dict(SPINE1=14411, L_THIGH=65478, R_HAND=22798, L_CLAVICLE=30226, NECK0=14283)
assert all(tag(k) == v for k, v in KNOWN.items()), {k: tag(k) for k in KNOWN}
out = [b'EMO1', struct.pack('<i', len(moves.ALL))]
for name, song, fn, beats, bpm in moves.ALL:
    n = max(2, round(beats * 60 / bpm * 15)); rows = []; last = {}
    for i in range(n):
        q, r = turns(solve(fn(beats * i / n))); row = [int(round(v * 1000)) for v in r]
        for b in BONES:
            v = q[b] if b not in last or last[b] @ q[b] >= 0 else -q[b]; last[b] = v; row += [int(round(x * 32000)) for x in v]
        rows.append(row)
    out += [struct.pack('<24s24sfiii', name.encode(), song.encode(), bpm, beats, n, len(BONES)), struct.pack('<%di' % len(BONES), *[0 if b == 'ROOT' else tag(b) for b in BONES]), np.array(rows, '<i2').tobytes()]
open(sys.argv[1], 'wb').write(b''.join(out)); print(len(moves.ALL), 'emotes,', sum(map(len, out)) // 1024, 'KB')
