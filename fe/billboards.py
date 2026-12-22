"""XP's billboards (WINNTBBU.DLL on the XP CD) as pictures for XPSETUP.EXE, set the way
XP sets the one on its 16-colour screen: Arial Bold headline with a black shadow, Tahoma
text, both from the CD, same places, same line heights.

    billboards.py WINNTBBU.DLL tahoma.ttf arialbd.ttf usetup-screen.png outdir rcfile

Billboard n is two black and white bitmaps, 1000+2n (headline) and 1001+2n (text), 400
wide; RCDATA 1 has two bytes for each: 'P'rofessional or 'H'ome, and the text's y."""
import os
import struct
import sys
from PIL import Image, ImageDraw, ImageFont

dll, tahoma, arialbd, screen, out_dir, rcfile = sys.argv[1:7]
d = open(dll, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]
osz = struct.unpack_from('<H', d, pe + 20)[0]
opt = pe + 24
secs = [struct.unpack_from('<8sIIII', d, opt + osz + i * 40) for i in range(nsec)]


def off(rva):
    return next(rva - va + ro for _, vs, va, rs, ro in secs if va <= rva < va + max(vs, rs))


base = off(struct.unpack_from('<I', d, opt + 96 + 2 * 8)[0])


def entries(o):
    nn, ni = struct.unpack_from('<HH', d, o + 12)
    return [struct.unpack_from('<II', d, o + 16 + 8 * i) for i in range(nn + ni)]


strings = {}
for typ, sub in entries(base):
    if typ == 6:                                      # RT_STRING
        for blk, s2 in entries(base + (sub & 0x7fffffff)):
            for _, leaf in entries(base + (s2 & 0x7fffffff)):
                o = off(struct.unpack_from('<I', d, base + leaf)[0])
                for k in range(16):
                    n = struct.unpack_from('<H', d, o)[0]
                    strings[(blk - 1) * 16 + k] = d[o + 2:o + 2 + 2 * n].decode('utf-16le').replace('|', '')
                    o += 2 + 2 * n

X, WIDTH = 217, 386                                   # the text's column on the screen
LEFT = 212                                            # and the bitmaps'
HEAD_Y, HEAD_LINE, BODY_LINE = 66, 24, 15             # tops of capitals; line heights
BOTTOM = 432
head, body = ImageFont.truetype(arialbd, 21), ImageFont.truetype(tahoma, 12)


def wrap(text, font):
    lines = []
    for para in text.replace('\r', '').split('\n'):
        cur = ''
        for word in para.split():
            new = f'{cur} {word}' if cur else word
            if cur and font.getlength(new) > WIDTH:
                lines.append(cur)
                cur = word
            else:
                cur = new
        lines.append(cur)
    return lines


def setting(lines, font, step):
    """1-bit picture; the capitals of line 1 start in row 4"""
    im = Image.new('1', (400, step * len(lines) + 8))
    dr = ImageDraw.Draw(im)
    dr.fontmode = '1'
    probe = Image.new('1', (60, 60))
    pd = ImageDraw.Draw(probe)
    pd.fontmode = '1'
    pd.text((10, 10), 'W', font=font, fill=1)
    top = probe.getbbox()[1] - 10
    for i, t in enumerate(lines):
        dr.text((X - LEFT, 4 - top + i * step), t, font=font, fill=1)
    return im


# the one XP shows on its own screen has to come out the same
scr = Image.open(screen).convert('RGB')
lines = wrap('Windows\u00ae not only starts faster than any previous version, but it also runs your programs more '
             'quickly and reliably than ever. If a program becomes unstable, you can close it without having to '
             'shut down Windows.', body)
im = setting(lines, body, BODY_LINE)
ref = scr.crop((LEFT, 133 - 4, LEFT + 400, 133 - 4 + im.height))
assert [bool(p) for p in im.get_flattened_data()] == [c == (255, 255, 255) for c in ref.get_flattened_data()], 'text differs'
assert wrap('Your computer will be faster and more reliable', head) == ['Your computer will be faster and', 'more reliable']

rc, index = [], bytearray()


def save(im, rid):
    w, h = im.size
    bits = bytearray()
    for y in reversed(range(h)):
        row = im.crop((0, y, w, y + 1)).tobytes()
        bits += row + bytes(-len(row) % 4)
    with open(os.path.join(out_dir, f'x{rid}.bmp'), 'wb') as f:
        f.write(struct.pack('<2sIHHI', b'BM', 62 + len(bits), 0, 0, 62) +
                struct.pack('<IiiHHIIiiII', 40, w, h, 1, 1, 0, len(bits), 0, 0, 2, 0) +
                b'\0\0\0\0\xff\xff\xff\0' + bits)
    rc.append(f'{rid} BITMAP "res98/x{rid}.bmp"')


n = 0
for edition, first, last in (('P', 27, 59), ('H', 300, 340)):
    for i in range(first, last + 1, 2):
        if strings.get(i) and strings.get(i + 1):
            t, b = wrap(strings[i], head), wrap(strings[i + 1].strip(), body)
            y = HEAD_Y + HEAD_LINE * (len(t) - 1) + 43
            assert y + BODY_LINE * len(b) < BOTTOM, strings[i]
            save(setting(t, head, HEAD_LINE), 1000 + 2 * n)
            save(setting(b, body, BODY_LINE), 1001 + 2 * n)
            index += bytes((ord(edition), y))
            n += 1
open(os.path.join(out_dir, 'boards.bin'), 'wb').write(index + b'\0')
rc.append('1 RCDATA "res98/boards.bin"')
with open(rcfile, 'a') as f:
    f.write('\n'.join(rc) + '\n')
print('billboards:', index.count(b'P'), 'Professional,', n, 'in all')
