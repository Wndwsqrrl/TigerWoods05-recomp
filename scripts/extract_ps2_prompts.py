#!/usr/bin/env python3
"""Build the PlayStation button prompt pack from the PS2 release of the game.

Both releases ship the front-end button icons as the same 64x64 sheets, one
per button, in DATA/FEND (COMMON_FE_PS2.ILB / COMMON_FE_XBOX.ILB inside the
FEND archive). Each sheet holds a 32x32 icon per platform: PlayStation at the
top left, Xbox at the top right. For every sheet this writes the PS2 sheet
with its PlayStation icon copied over the Xbox one to

    <out>/<xbox_hash>.png

where <xbox_hash> is the runtime's texture hash (gfx_nv2a.cpp hash_guest) of
the Xbox sheet, so tex_replace.cpp swaps it in under RECOMP_BUTTON_PROMPTS=ps
(or auto with a PlayStation pad on port 0).

    python scripts/extract_ps2_prompts.py --ps2-iso "<PS2 disc>.iso"
        [--xbox-fend game_data/Data/FEnd/FEnd.xbx] [--out assets/prompts_ps]
        [--preview build/prompts_ps_preview.png]

It also writes the PS2 controller-diagram loading screen of each language
(DATA/LOAD/<LANG>/LOAD0, a PS2 IPU picture) to <out>/load/<lang>_0.png, shown
in place of the Xbox one in the same prompt modes.

Nothing from either disc is stored in the repository; the output folder is
gitignored.
"""

import argparse
import os
import struct
import sys
import zlib

# Xbox sheet name -> button it stands for on each pad (the sheets are named
# after the PlayStation button; the Xbox icon in the same sheet is the button
# with that function on Xbox).
SHEETS = {
    'x': 'Cross / A',
    'circle': 'Circle / Y',
    'square': 'Square / X',
    'triangle': 'Triangle / B',
    'l1': 'L1 / White',
    'l2': 'L2 / White',
    'r1': 'R1 / Black',
    'r2': 'R2 / Black',
    'start': 'Start / Start',
    'select': 'Select / Back',
}

LOAD_SCREENS = ('english', 'french', 'german')


# --- ISO 9660 -----------------------------------------------------------------

def iso_read(path, inner):
    with open(path, 'rb') as f:
        def rd(lba, n):
            f.seek(lba * 2048)
            return f.read(n)

        rec = rd(16, 2048)[156:190]
        if rd(16, 6)[1:6] != b'CD001':
            sys.exit(f'{path}: not an ISO 9660 image')
        for part in inner.strip('/').split('/'):
            lba, size = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
            data, i, found = rd(lba, size), 0, None
            while i < size:
                n = data[i]
                if n == 0:
                    i = (i // 2048 + 1) * 2048
                    continue
                r = data[i:i + n]
                if r[33:33 + r[32]].decode('ascii', 'replace').split(';')[0].upper() == part.upper():
                    found = r
                    break
                i += n
            if found is None:
                sys.exit(f'{path}: {inner} not found')
            rec = found
        lba, size = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
        return rd(lba, size)


# --- FEND archive ---------------------------------------------------------------

def rdat_decompress(src, want):
    """The title's own block decoder (Xbox sub_0017FF20)."""
    out = bytearray()
    i = 0
    while len(out) < want:
        b0, b1 = src[i], src[i + 1]
        i += 2
        w = (b0 << 8) | b1
        if (w & 0x8800) == 0x8800:
            c = (w >> 12) & 7
            if c == 0:                       # literal run
                n = w & 0x7FF
                out += src[i:i + n]
                i += n
            else:                            # fill with one earlier byte
                dist = ((w >> 5) & 0x38) | c
                out += bytes([out[-dist]]) * (b1 + 3)
        else:                                # back reference
            n = (w >> 12) & 7
            if n == 7:
                n = src[i] + 7
                i += 1
            n += 3
            p = len(out) - (w & 0xFFF)
            if b0 & 0x80:                    # copied backwards
                p += 2
                for k in range(n):
                    out.append(out[p - k])
            else:
                for k in range(n):
                    out.append(out[p + k])
    return bytes(out)


def fend_resources(d, streamed=False):
    """(type, bytes) for each SHDR resource, Rdat blocks decompressed.

    streamed: the archive's large resources are split into 8 KB chunks that
    all carry the 44-byte block Rdat has before its size word (DATA/LOAD), so
    an SDAT chunk's bytes start at 0x40; the small ones do not."""
    res, cur, off = [], None, 0
    while off + 8 <= len(d):
        tag = d[off:off + 4][::-1]
        if tag == b'FILL':                   # pads to the next 8 KB sector
            off = (off // 0x2000 + 1) * 0x2000
            continue
        size = struct.unpack_from('<I', d, off + 4)[0]
        if size < 8:
            break
        if tag == b'SHOC':
            sub = d[off + 16:off + 20][::-1]
            if sub == b'SHDR':
                cur = [d[off + 24:off + 28][::-1], bytearray()]
                res.append(cur)
            elif sub == b'Rdat' and cur:
                cur[1] += rdat_decompress(d[off + 0x44:off + size], struct.unpack_from('<I', d, off + 0x40)[0])
            elif sub == b'SDAT' and cur:
                big = streamed and struct.unpack_from('<II', d, off + 0x14) == (6, 0)
                cur[1] += d[off + (0x40 if big else 0x14):off + size]
        off += size
    return [(t, bytes(b)) for t, b in res]


def ilib_entries(d):
    """name -> chunk dict for each TXF (PS2) / TXX (Xbox) texture."""
    n = struct.unpack_from('<I', d, 8)[0]
    out = {}
    for k in range(n):
        p = struct.unpack_from('<I', d, 16 + 4 * k)[0] + 0x20
        if d[p:p + 4] not in (b'TXF ', b'TXX '):
            return {}
        p += 8
        e = {}
        while p + 8 <= len(d):
            tag, size = d[p:p + 4], struct.unpack_from('<I', d, p + 4)[0]
            if tag not in (b'HEAD', b'TXHE', b'CLHE', b'TXDA', b'CLDA'):
                break
            e[tag.decode()] = d[p + 8:p + 8 + size]
            p += 8 + size
        if 'TXHE' in e:
            out[e['TXHE'][:32].split(b'\0')[0].decode('latin1')] = e
    return out


def find_sheets(fend):
    for t, data in fend_resources(fend):
        if t == b'ilib':
            e = ilib_entries(data)
            if all(name in e for name in SHEETS):
                return e
    sys.exit('button sheets not found in the FEND archive')


# --- textures -------------------------------------------------------------------

def ps2_rgba(e):
    th = e['TXHE']
    w, h = struct.unpack_from('<HH', th, 64)
    psm = th[72]
    if psm != 0x14:
        sys.exit(f'unexpected PS2 pixel format {psm:#x}')
    clut, pix = e['CLDA'], e['TXDA']
    pal = [bytes(clut[i * 4:i * 4 + 3]) + bytes([min(255, clut[i * 4 + 3] * 2)]) for i in range(16)]
    out = bytearray()
    for i in range(w * h):
        out += pal[(pix[i >> 1] >> (4 * (i & 1))) & 15]
    return w, h, out


def xbox_hash(e):
    """gfx_nv2a.cpp hash_guest over level 0 (DXT3: one byte per texel)."""
    th = e['TXHE']
    w, h = struct.unpack_from('<HH', th, 64)
    if th[72] != 0x0E:
        sys.exit(f'unexpected Xbox texture format {th[72]:#x}')
    data = e['TXDA'][:w * h]
    M = (1 << 64) - 1
    K = 0x100000001B3
    n = len(data)
    h0 = 0x9E3779B97F4A7C15 ^ n
    hs = [h0, h0 ^ 0xC2B2AE3D27D4EB4F, h0 ^ 0x165667B19E3779F9, h0 ^ 0x27D4EB2F165667C5]
    for b in range(n // 32):
        for j in range(4):
            v = struct.unpack_from('<Q', data, b * 32 + j * 8)[0]
            x = ((hs[j] ^ v) * K) & M
            hs[j] = x ^ (x >> 29)
    x = (((hs[0] * K) & M) ^ hs[1]) * K & M
    x = ((((x ^ hs[2]) * K) & M) ^ hs[3]) * K & M
    base = n // 32 * 32
    for j in range((n % 32) // 8):
        v = struct.unpack_from('<Q', data, base + j * 8)[0]
        x = ((x ^ v) * K) & M
        x ^= x >> 29
    return x


# --- loading screens: PS2 IPU pictures ------------------------------------------
#
# Each DATA/LOAD/<LANG>/LOAD<n> holds one 512x448 picture: EA MADk on Xbox,
# an 'ipum' stream on PS2 -- MPEG-2 intra macroblocks in the PS2 IPU's framing
# (one flags byte, then per macroblock: a continuation bit, the macroblock
# type, an optional quantiser, six blocks), 4:2:0, ITU-R 601 YCbCr.

ZIGZAG = [0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20,
          13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52,
          45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63]
ALT_SCAN = [0, 8, 16, 24, 1, 9, 2, 10, 17, 25, 32, 40, 48, 56, 57, 49, 41, 33, 26, 18, 3, 11, 4, 12, 19,
            27, 34, 42, 50, 58, 35, 43, 51, 59, 20, 28, 5, 13, 6, 14, 21, 29, 36, 44, 52, 60, 37, 45, 53,
            61, 22, 30, 7, 15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63]
INTRA_Q = [8, 16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38,
           22, 22, 26, 27, 29, 34, 37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58,
           26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83]
NONLINEAR_Q = [0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20, 22, 24, 28, 32, 36, 40, 44, 48, 52, 56,
               64, 72, 80, 88, 96, 104, 112]
DC_LUMA = {'100': 0, '00': 1, '01': 2, '101': 3, '110': 4, '1110': 5, '11110': 6, '111110': 7,
           '1111110': 8, '11111110': 9, '111111110': 10, '111111111': 11}
DC_CHROMA = {'00': 0, '01': 1, '10': 2, '110': 3, '1110': 4, '11110': 5, '111110': 6, '1111110': 7,
             '11111110': 8, '111111110': 9, '1111111110': 10, '1111111111': 11}
# MPEG-2 table B-14 (DCT coefficients, table zero): code -> (run, level),
# sign bit follows; '10' ends the block, '000001' escapes.
B14 = {
    '11': (0, 1), '011': (1, 1), '0100': (0, 2), '0101': (2, 1), '00101': (0, 3), '00111': (3, 1),
    '00110': (4, 1), '000110': (1, 2), '000111': (5, 1), '000101': (6, 1), '000100': (7, 1),
    '0000110': (0, 4), '0000100': (2, 2), '0000111': (8, 1), '0000101': (9, 1),
    '00100110': (0, 5), '00100001': (0, 6), '00100101': (1, 3), '00100100': (3, 2), '00100111': (10, 1),
    '00100011': (11, 1), '00100010': (12, 1), '00100000': (13, 1),
    '0000001010': (0, 7), '0000001100': (1, 4), '0000001011': (2, 3), '0000001111': (4, 2),
    '0000001001': (5, 2), '0000001110': (14, 1), '0000001101': (15, 1), '0000001000': (16, 1),
    '000000011101': (0, 8), '000000011000': (0, 9), '000000010011': (0, 10), '000000010000': (0, 11),
    '000000011011': (1, 5), '000000010100': (2, 4), '000000011100': (3, 3), '000000010010': (4, 3),
    '000000011110': (6, 2), '000000010101': (7, 2), '000000010001': (8, 2), '000000011111': (17, 1),
    '000000011010': (18, 1), '000000011001': (19, 1), '000000010111': (20, 1), '000000010110': (21, 1),
    '0000000011010': (0, 12), '0000000011001': (0, 13), '0000000011000': (0, 14), '0000000010111': (0, 15),
    '0000000010110': (1, 6), '0000000010101': (1, 7), '0000000010100': (2, 5), '0000000010011': (3, 4),
    '0000000010010': (5, 3), '0000000010001': (9, 2), '0000000010000': (10, 2), '0000000011111': (22, 1),
    '0000000011110': (23, 1), '0000000011101': (24, 1), '0000000011100': (25, 1), '0000000011011': (26, 1),
}
for _i, _c in enumerate(['00000000011111', '00000000011110', '00000000011101', '00000000011100',
                         '00000000011011', '00000000011010', '00000000011001', '00000000011000',
                         '00000000010111', '00000000010110', '00000000010101', '00000000010100',
                         '00000000010011', '00000000010010', '00000000010001', '00000000010000']):
    B14[_c] = (0, 16 + _i)
for _i, _c in enumerate(['000000000011000', '000000000010111', '000000000010110', '000000000010101',
                         '000000000010100', '000000000010011', '000000000010010', '000000000010001',
                         '000000000010000']):
    B14[_c] = (0, 32 + _i)
for _i, _c in enumerate(['000000000011111', '000000000011110', '000000000011101', '000000000011100',
                         '000000000011011', '000000000011010', '000000000011001']):
    B14[_c] = (1, 8 + _i)
for _i, _c in enumerate(['0000000000010011', '0000000000010010', '0000000000010001', '0000000000010000']):
    B14[_c] = (1, 15 + _i)
B14.update({'0000000000010100': (6, 3), '0000000000011010': (11, 2), '0000000000011001': (12, 2),
            '0000000000011000': (13, 2), '0000000000010111': (14, 2), '0000000000010110': (15, 2),
            '0000000000010101': (16, 2), '0000000000011111': (27, 1), '0000000000011110': (28, 1),
            '0000000000011101': (29, 1), '0000000000011100': (30, 1), '0000000000011011': (31, 1)})


class Bits:
    def __init__(self, data):
        self.s = ''.join(f'{b:08b}' for b in data)
        self.p = 0

    def get(self, n):
        v = int(self.s[self.p:self.p + n], 2) if n else 0
        self.p += n
        return v

    def vlc(self, table, longest):
        for n in range(1, longest + 1):
            c = self.s[self.p:self.p + n]
            if c in table:
                self.p += n
                return table[c]
        raise ValueError(f'bad code at bit {self.p}')


_COS = [[(0.5 ** 0.5 if u == 0 else 1.0) * 0.5 * __import__('math').cos((2 * x + 1) * u * 3.141592653589793 / 16)
         for u in range(8)] for x in range(8)]


def idct8x8(c):
    tmp = [[sum(_COS[y][v] * c[v * 8 + u] for v in range(8) if c[v * 8 + u]) for u in range(8)] for y in range(8)]
    return [[sum(_COS[x][u] * tmp[y][u] for u in range(8)) for x in range(8)] for y in range(8)]


def ipu_decode(d):
    """RGBA bytes of the first picture of an 'ipum' stream."""
    i = d.find(b'ipum')
    if i < 0:
        raise ValueError('no ipum stream')
    w, h = struct.unpack_from('<HH', d, i + 8)
    bs = Bits(d[i + 16:])
    flags = bs.get(8)
    if flags & 0x80 or flags & 0x20:
        raise ValueError(f'unsupported IPU flags {flags:#x}')
    prec, q_nonlinear, scan = flags & 3, flags & 0x40, ALT_SCAN if flags & 0x10 else ZIGZAG
    dc_mult, longest = 8 >> prec, 16
    Y = [[0] * w for _ in range(h)]
    Cb = [[0] * (w // 2) for _ in range(h // 2)]
    Cr = [[0] * (w // 2) for _ in range(h // 2)]
    dc = [128 << prec] * 3
    qscale = 0
    for my in range(0, h, 16):
        for mx in range(0, w, 16):
            if (mx or my) and not bs.get(1):
                raise ValueError('macroblock continuation bit missing')
            quant = False
            if not bs.get(1):
                if not bs.get(1):
                    raise ValueError('bad macroblock type')
                quant = True
            field = bs.get(1) if flags & 4 else 0
            if quant:
                q = bs.get(5)
                qscale = NONLINEAR_Q[q] if q_nonlinear else q * 2
            for n in range(6):
                comp = 0 if n < 4 else n - 3
                size = bs.vlc(DC_LUMA if comp == 0 else DC_CHROMA, 10)
                diff = 0
                if size:
                    v = bs.get(size)
                    diff = v if v >= 1 << (size - 1) else v - (1 << size) + 1
                dc[comp] += diff
                blk = [0] * 64
                blk[0] = dc[comp] * dc_mult
                k, total = 0, blk[0]
                while True:
                    if bs.s[bs.p:bs.p + 2] == '10':
                        bs.p += 2
                        break
                    if bs.s[bs.p:bs.p + 6] == '000001':
                        bs.p += 6
                        run = bs.get(6)
                        level = bs.get(12)
                        if level >= 2048:
                            level -= 4096
                    else:
                        run, level = bs.vlc(B14, longest)
                        if bs.get(1):
                            level = -level
                    k += run + 1
                    if k > 63:
                        raise ValueError('coefficient past the block')
                    j = scan[k]
                    v = abs(level) * qscale * INTRA_Q[j] >> 4
                    v = -v if level < 0 else v
                    blk[j] = max(-2048, min(2047, v))
                    total += blk[j]
                if not total & 1:
                    blk[63] ^= 1
                px = idct8x8(blk)
                if comp == 0:
                    bx, by = mx + (n & 1) * 8, my + (n >> 1) * (1 if field else 8)
                    step = 2 if field else 1
                    for y in range(8):
                        row = Y[by + y * step]
                        for x in range(8):
                            row[bx + x] = px[y][x]
                else:
                    plane = Cb if comp == 1 else Cr
                    for y in range(8):
                        row = plane[my // 2 + y]
                        for x in range(8):
                            row[mx // 2 + x] = px[y][x]
    out = bytearray(w * h * 4)
    o = 0
    for y in range(h):
        yr, cbr, crr = Y[y], Cb[y >> 1], Cr[y >> 1]
        for x in range(w):
            yy = 1.164 * (yr[x] - 16)
            cb, cr = cbr[x >> 1] - 128, crr[x >> 1] - 128
            r, g, b = yy + 1.596 * cr, yy - 0.392 * cb - 0.813 * cr, yy + 2.017 * cb
            out[o] = min(255, max(0, int(r + 0.5)))
            out[o + 1] = min(255, max(0, int(g + 0.5)))
            out[o + 2] = min(255, max(0, int(b + 0.5)))
            out[o + 3] = 255
            o += 4
    return w, h, out


def write_png(path, w, h, rgba):
    raw = b''.join(b'\0' + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))

    def chunk(t, b):
        return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xFFFFFFFF)

    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--ps2-iso', required=True, help='PS2 disc image (ISO 9660)')
    ap.add_argument('--xbox-fend', default=os.path.join('game_data', 'Data', 'FEnd', 'FEnd.xbx'))
    ap.add_argument('--out', default=os.path.join('assets', 'prompts_ps'))
    ap.add_argument('--preview', help='also write a strip of the extracted icons here')
    a = ap.parse_args()

    ps2 = find_sheets(iso_read(a.ps2_iso, 'DATA/FEND/FEND.PS2'))
    with open(a.xbox_fend, 'rb') as f:
        xb = find_sheets(f.read())
    os.makedirs(a.out, exist_ok=True)
    strip = []
    for name, label in SHEETS.items():
        w, h, px = ps2_rgba(ps2[name])
        q = w // 2
        for y in range(h // 2):              # PlayStation icon over the Xbox one
            row = y * w * 4
            px[row + q * 4:row + w * 4] = px[row:row + q * 4]
        hx = xbox_hash(xb[name])
        write_png(os.path.join(a.out, f'{hx:016X}.png'), w, h, px)
        strip.append((w, h, px))
        print(f'{hx:016X}  {name:<8} {label}')
    if a.preview:
        w, h = strip[0][0], strip[0][1]
        out = bytearray(w * len(strip) * h * 4)
        for k, (_, _, px) in enumerate(strip):
            for y in range(h):
                o = (y * w * len(strip) + k * w) * 4
                out[o:o + w * 4] = px[y * w * 4:(y + 1) * w * 4]
        os.makedirs(os.path.dirname(a.preview) or '.', exist_ok=True)
        write_png(a.preview, w * len(strip), h, out)
    print(f'{len(strip)} prompt sheet(s) -> {a.out}')

    # The controller diagram loading screen (LOAD0; the other 31 are course
    # art with no buttons), per language. tex_replace.cpp swaps it in for the
    # picture the title decodes from Data/Load/<lang>/Load0.xbx.
    for lang in LOAD_SCREENS:
        d = [b for t, b in fend_resources(iso_read(a.ps2_iso, f'DATA/LOAD/{lang.upper()}/LOAD0.PS2'), True)
             if t == b'load']
        if not d:
            print(f'{lang}: no load picture')
            continue
        w, h, px = ipu_decode(d[0])
        os.makedirs(os.path.join(a.out, 'load'), exist_ok=True)
        write_png(os.path.join(a.out, 'load', f'{lang}_0.png'), w, h, px)
        print(f'load/{lang}_0.png  {w}x{h} controller diagram')


if __name__ == '__main__':
    main()
