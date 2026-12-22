"""Pulls XP's own 16-colour setup screen out of the XP CD for XPSETUP.EXE.

    resxp.py USETUP.EXE tahoma.ttf outdir rcfile

USETUP.EXE (the CD's I386\\SYSTEM32\\SMSS.EXE) carries the finished 640x480 screen
setupdd shows during an upgrade (bitmap 101) and the 20 frames of its dots (501-520).
The screen goes in as pieces, so no resource is over 64K:

    701, 702   the bands                     704  the left panel while copying
    705        the billboard                 703  the left panel before that

703 is not in XP: there "Collecting information" is the current step, and there is no
bar yet. It is put together from the same screen's own parts; only the two step names
XP never shows as still to come are drawn, in the CD's Tahoma as the others are."""
import os
import struct
import sys
from PIL import Image, ImageDraw, ImageFont

exe, font, out_dir, rcfile = sys.argv[1:5]
d = open(exe, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]
osz = struct.unpack_from('<H', d, pe + 20)[0]
opt = pe + 24
secs = [struct.unpack_from('<8sIIII', d, opt + osz + i * 40) for i in range(nsec)]


def off(rva):
    for _, vs, va, rs, ro in secs:
        if va <= rva < va + max(vs, rs):
            return rva - va + ro
    raise ValueError(hex(rva))


base = off(struct.unpack_from('<I', d, opt + 96 + 2 * 8)[0])


def entries(o):
    nn, ni = struct.unpack_from('<HH', d, o + 12)
    return [struct.unpack_from('<II', d, o + 16 + 8 * i) for i in range(nn + ni)]


NAVY, WHITE, RED = (0, 0, 128), (255, 255, 255), (255, 0, 0)
BACK = (128, 0, 128)            # XPSETUP.EXE turns this palette entry into XP's navy; 3.1 keeps its own
# the 16 colours of a VGA display, in the order Windows keeps them
VGA = [(0, 0, 0), (128, 0, 0), (0, 128, 0), (128, 128, 0), NAVY, BACK, (0, 128, 128),
       (192, 192, 192), (128, 128, 128), RED, (0, 255, 0), (255, 255, 0), (0, 0, 255),
       (255, 0, 255), (0, 255, 255), WHITE]


def picture(dib):
    hs, w, h, _, bpp, comp = struct.unpack_from('<IiiHHI', dib, 0)
    assert bpp == 4 and comp == 0
    n = struct.unpack_from('<I', dib, 32)[0] or 16
    pal = [tuple(dib[hs + i * 4:hs + i * 4 + 3][::-1]) for i in range(n)]
    stride, o = (w * 4 + 31) // 32 * 4, hs + n * 4
    im = Image.new('RGB', (w, h))
    im.putdata([pal[(dib[o + (h - 1 - y) * stride + x // 2] >> (0 if x & 1 else 4)) & 15]
                for y in range(h) for x in range(w)])
    return im


bitmaps = {}
for typ, sub in entries(base):
    if typ == 2:                                      # RT_BITMAP
        for rid, s2 in entries(base + (sub & 0x7fffffff)):
            for _, leaf in entries(base + (s2 & 0x7fffffff)):
                rva, size = struct.unpack_from('<II', d, base + leaf)
                bitmaps[rid] = picture(d[off(rva):off(rva) + size])

rc = []


def save(im, rid):                                    # -> 4bpp .bmp and its line in the .rc
    w, h = im.size
    px = im.load()
    stride = (w * 4 + 31) // 32 * 4
    bits = bytearray()
    for y in reversed(range(h)):
        line = bytearray(stride)
        for x in range(w):
            c = px[x, y]
            line[x // 2] |= VGA.index(BACK if c == NAVY else c) << (0 if x & 1 else 4)
        bits += line
    assert len(bits) < 65000
    pal = b''.join(bytes((b, g, r, 0)) for r, g, b in VGA)
    with open(os.path.join(out_dir, f'x{rid}.bmp'), 'wb') as f:
        f.write(struct.pack('<2sIHHI', b'BM', 118 + len(bits), 0, 0, 118) +
                struct.pack('<IiiHHIIiiII', 40, w, h, 1, 4, 0, len(bits), 0, 0, 16, 0) + pal + bits)
    rc.append(f'{rid} BITMAP "res98/x{rid}.bmp"')


# where the pieces go; xpsetup.c has the same numbers
TOP, BOTTOM, LEFT, BOARD = (0, 0, 640, 43), (0, 438, 640, 480), (0, 43, 190, 438), (212, 58, 612, 194)
scr = bitmaps[101]
scr.save(os.path.join(out_dir, 'screen.png'))            # billboards.py checks itself against it
check = Image.new('RGB', (640, 480), NAVY)
for box in (TOP, BOTTOM, LEFT, BOARD):
    check.paste(scr.crop(box), box[:2])
assert check.tobytes() == scr.tobytes(), 'the pieces do not make up the whole screen'
save(scr.crop(TOP), 701)
save(scr.crop(BOTTOM), 702)
save(scr.crop(LEFT), 704)
save(scr.crop(BOARD), 705)

# the left panel before the copying
ask = scr.copy()
STEP = 39                                             # from one step to the next
NAMES = (50, 61, 180, 89)                             # the first step's name
BULLET = (24, 60, 48, 82)
at = lambda box, n: (box[0], box[1] + n * STEP, box[2], box[3] + n * STEP)
current, todo = scr.crop(at(BULLET, 2)), scr.crop(at(BULLET, 3))
for n in range(3):
    ask.paste(todo if n else current, at(BULLET, n)[:2])
name = scr.crop(NAMES)
name.putdata([RED if c == WHITE else c for c in name.get_flattened_data()])
ask.paste(name, NAMES[:2])
tahoma = ImageFont.truetype(font, 11)


def step_name(n, lines):
    x0, y0, x1, y1 = at(NAMES, n)
    ask.paste(NAVY, (x0, y0, x1, y1))
    for i, text in enumerate(lines):
        im = Image.new('1', (130, 20))
        dr = ImageDraw.Draw(im)
        dr.fontmode = '1'
        dr.text((8, 0), text, font=tahoma, fill=1)
        left = im.getbbox()[0]
        ask.paste(WHITE, (53, y0 + 1 + i * 13), im.crop((left, 0, 130, 20)))


step_name(3, ('Installing', 'Windows'))               # XP has this one: the drawing must match it
assert ask.crop(at(NAMES, 3)).tobytes() == scr.crop(at(NAMES, 3)).tobytes(), 'step names come out different'
step_name(1, ('Dynamic', 'Update'))
step_name(2, ('Preparing', 'installation'))
ask.paste(NAVY, (20, 330, 160, 372))                  # no bar yet
save(ask.crop(LEFT), 703)

for i in range(501, 521):
    save(bitmaps[i], i)
with open(rcfile, 'a') as f:
    f.write('\n'.join(rc) + '\n')
print('XP screen:', len(rc), 'pictures')
