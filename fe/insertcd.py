"""setupdd's own "Insert the CD labeled" message (9061 in USETUP.EXE's message table) with the
name this CD has in TXTSETUP.SIF, as RCDATA 2: paragraphs, each NUL-terminated, then an
empty one.  setupdd itself reports a CD taken out in mid-copy only as a file it cannot copy.

    insertcd.py USETUP.EXE TXTSETUP.SIF outdir rcfile"""
import os
import re
import struct
import sys

exe, sif, out_dir, rcfile = sys.argv[1:5]
d = open(exe, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]
osz = struct.unpack_from('<H', d, pe + 20)[0]
opt = pe + 24
secs = [struct.unpack_from('<8sIIII', d, opt + osz + i * 40) for i in range(nsec)]


def off(rva):
    return next(rva - va + ro for _, vs, va, rs, ro in secs if va <= rva < va + max(vs, rs))


base = off(struct.unpack_from('<I', d, opt + 96 + 16)[0])


def entries(o):
    nn, ni = struct.unpack_from('<HH', d, o + 12)
    return [struct.unpack_from('<II', d, o + 16 + 8 * i) for i in range(nn + ni)]


def message(want):
    for typ, sub in entries(base):
        if typ != 11:                                 # RT_MESSAGETABLE
            continue
        for _, s2 in entries(base + (sub & 0x7fffffff)):
            for _, leaf in entries(base + (s2 & 0x7fffffff)):
                b = off(struct.unpack_from('<I', d, base + leaf)[0])
                for i in range(struct.unpack_from('<I', d, b)[0]):
                    lo, hi, o = struct.unpack_from('<III', d, b + 4 + 12 * i)
                    q = b + o
                    for mid in range(lo, hi + 1):
                        n, uni = struct.unpack_from('<HH', d, q)
                        if mid == want:
                            return d[q + 4:q + n].decode('utf-16le' if uni else 'cp1252').rstrip('\0')
                        q += n
    raise KeyError(want)


raw = open(sif, 'rb').read()
text = raw.decode('utf-16') if raw[:2] == b'\xff\xfe' else raw.decode('cp1252')
names = dict(re.findall(r'(?mi)^(cdname|spcdname)\s*=\s*"([^"]+)"', text))
label = names.get('spcdname') or names['cdname']      # a service pack CD goes by its own name
paras = [' '.join(re.sub(r'[^ -~\n]', ' ', p).split()) for p in re.split(r'\n\s*\n', message(9061).replace('\r', '')) if p.strip()]
paras = [p.replace('%%I', '').replace('%1', '"%s"' % label) for p in paras]
assert len(paras) == 4 and label in paras[1], paras
# "Insert the CD labeled:" + its name + "into your CD-ROM drive." is one sentence
paras = [' '.join(paras[:3]), paras[3]]
open(os.path.join(out_dir, 'insertcd.bin'), 'wb').write(
    b''.join(p.encode('cp1252') + b'\0' for p in paras) + b'\0')
with open(rcfile, 'a') as f:
    f.write('2 RCDATA "res98/insertcd.bin"\n')
print('insert:', ' / '.join(paras))
