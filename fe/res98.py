"""Pulls Windows 98 Setup's own dialog icons out of the CD's W98SETUP.BIN
(mini/) into out/fe/res98, with an .rc for XPSETUP.EXE. Nothing is redrawn."""
import os, struct, sys
src, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
d = open(src, 'rb').read()
ne = struct.unpack_from('<I', d, 0x3c)[0]
rt = ne + struct.unpack_from('<H', d, ne + 0x24)[0]
shift = struct.unpack_from('<H', d, rt)[0]; p = rt + 2; res = {}
while True:
    t = struct.unpack_from('<H', d, p)[0]
    if t == 0: break
    n = struct.unpack_from('<H', d, p + 2)[0]; p += 8
    for i in range(n):
        off, ln, fl, rid = struct.unpack_from('<HHHH', d, p); p += 12
        res[(t, rid & 0x7fff)] = d[off << shift:(off << shift) + (ln << shift)]
rc = []
for i in range(1, 6):                       # 1 setup computer, 2-5 magnifier frames
    dib = res[(0x8003, i)]
    hs, w, h, pl, bpp = struct.unpack_from('<IiiHH', dib, 0)
    ico = struct.pack('<HHH', 0, 1, 1) + struct.pack('<BBBBHHII', w, h // 2, 16, 0, 1, bpp, len(dib), 22) + dib
    open(f'{out}/i{i}.ico', 'wb').write(ico)
    rc.append(f'{i} ICON "res98/i{i}.ico"')
# the CD drive its "File Copying Problem" window has when copying from a CD (SETUPX.DLL)
d = open(sys.argv[3], 'rb').read()
ne = struct.unpack_from('<I', d, 0x3c)[0]
rt = ne + struct.unpack_from('<H', d, ne + 0x24)[0]
shift = struct.unpack_from('<H', d, rt)[0]; p = rt + 2
while True:
    t, n = struct.unpack_from('<HH', d, p)
    if t == 0: break
    p += 8
    for i in range(n):
        off, ln, fl, rid = struct.unpack_from('<HHHH', d, p); p += 12
        if (t, rid) == (0x8003, 0x8007):
            dib = d[off << shift:(off << shift) + (ln << shift)]
            w, h, pl, bpp = struct.unpack_from('<iiHH', dib, 4)
            open(f'{out}/i6.ico', 'wb').write(struct.pack('<HHH', 0, 1, 1) + struct.pack(
                '<BBBBHHII', w, h // 2, 16, 0, 1, bpp, len(dib), 22) + dib)
            rc.append('6 ICON "res98/i6.ico"')
open(f'{out}/../xpsetup.rc', 'w').write('\n'.join(rc) + '\n')
