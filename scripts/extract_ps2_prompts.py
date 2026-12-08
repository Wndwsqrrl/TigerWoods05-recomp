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


def fend_resources(d):
    """(type, bytes) for each SHDR resource, Rdat blocks decompressed."""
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
                cur[1] += d[off + 0x14:off + size]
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


if __name__ == '__main__':
    main()
