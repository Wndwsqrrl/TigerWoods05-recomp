#!/usr/bin/env python3
"""Import a PS2 or Original Xbox Tiger Woods PGA TOUR 2005 save.

    python scripts/import_ps2_save.py                      pick a save in a window
    python scripts/import_ps2_save.py --gui                the same window, no picker yet
    python scripts/import_ps2_save.py <save> [--slot N] [--saves saves] [--json]
    python scripts/import_ps2_save.py <save> --inspect     look only, write nothing

Needs Python 3.8 or newer and nothing else: no game files, no disc image, no
extra packages. The window needs tkinter (on Linux often its own package,
python3-tk).

PS2 saves are converted to an Xbox profile. <save> is one of

    .psu                  EMS / uLaunchELF export
    .cbs                  CodeBreaker export
    .max                  Action Replay MAX export
    .ps2 .mcd .bin        whole memory card image (PCSX2 or raw, with or without ECC)
    BASLUS-21002          the raw save folder, or the file of that name in it

Original Xbox saves are copied and re-signed for this runtime. <save> is a
UDATA folder, its 45410054 folder, one save folder in that, or a profile file
("User 1"). Profiles, settings and replays are all taken.

A .zip of any of these works too.

--json prints one JSON object and nothing else: {"ok": true, "kind": ...,
"imported": [...], "profile": {...}} or {"ok": false, "code": ..., "error": ...}.
The exit code is 0, or 1 on a failure.

The Xbox profile ("User N", saves/UDATA/45410054/<folder>/) is

    0x00  u32   format version (8)
    0x04  u32   0x33333333
    0x08  ...   profile record, 0x16728 bytes (zeroed by the title's
                default-profile routine at 0x0009F200)
    +     u8[4] save format bytes 0B 0A 0A 33 (the title checks the 0B)
    +     u32   the title's checksum of everything above (sub_0009B860):
                reflected CRC-32, polynomial 0x09823B6E, init/xorout ~0
    +     20    HMAC-SHA1 of everything above, keyed with the kernel's
                XboxSignatureKey (16 zero bytes in this runtime; saves made
                on a console are re-signed at boot, RECOMP_BYPASS_HMAC)

The PS2 save file (BASLUS-21002/BASLUS-21002, 404768 bytes) holds the
title's settings and leaderboards, then a run of 0x33 fill, then the
profile record (0x8D10 in a retail save), 0x16770 bytes against the Xbox
build's 0x16728. The two builds share the record's structures; PS2 packs
a few of them differently. SEGMENTS converts the whole record (offsets
from the Xbox title's own accessors, aligned against a retail PS2 save):

    Xbox             PS2              contents
    0x0000-0x0074    0x0000-0x0074    in use, name, unlock flags
    0x0074 u32       0x0073 u8        (byte on PS2)
    0x0078-0x0708    0x0074-0x0704    unlock pairs, money and earnings,
                                      career stats, ratings, the nine
                                      pro shop / reward unlock tables
    0x0708 5x0xFC0   0x0718 5x0xFE0   suspended rounds, one per game mode
                                      (a memcpy of the live round state,
                                      which the builds lay out differently:
                                      not carried over; name copy only)
    0x55C8-0x56C6    0x5678-0x5776    golfer / attire data
    0x56CC u32[30]   0x5776 u8[30]    event status
    0x5744 u16[30]   0x5794 u16[30]   event dates
    0x5784-0x59A8    0x57D0-0x59F4    tour records
    0x59A8-0x164DC   0x59F0-0x16524   golfer (0x5C28, a copy of the live
                                      golfer: game face, attributes,
                                      equipment), rewards, course records,
                                      legend pursuit, unlock bits
    0x164FC-0x166EC  0x16550-0x167C0  swing set: six entries of ratings
                                      and quaternions, 16-byte aligned on
                                      PS2 (0x4C vs 0x60 per entry)
    0x166EC-0x16700  0x167C0-0x167D4  legend coins (earned alongside money)
    0x16700-0x16728  0x167D8-0x16800  time stamp (u64, 8-aligned on PS2)

The PS2 record is 0x16800 bytes. Everything else in the Xbox record is
zero, as the title's default-profile routine leaves it.

Checked with a retail PS2 profile: the converted save loads with its Game
Face, attire and equipment, and My Records/Rewards shows its full career
(earnings, legend coins, legend tour 36/36, trophy balls 19/23, golfers and
courses unlocked, pro shop items, handicap, records).
"""

import argparse
import hashlib
import hmac
import io
import json
import os
import secrets
import shutil
import struct
import sys
import tempfile
import zipfile
import zlib

TITLE_ID = '45410054'
RECORD_SIZE = 0x16728
HEADER = struct.pack('<II', 8, 0x33333333)
VERSION = bytes((0x0B, 0x0A, 0x0A, 0x33))
SIG_KEY = bytes(16)          # this runtime's XboxSignatureKey
XBOX_FILE_SIZE = len(HEADER) + RECORD_SIZE + len(VERSION) + 4 + 20
PS2_FOLDERS = ('BASLUS-21002', 'BASLUS-21003', 'BU_BASLUS-21002', 'BU_BASLUS-21003')
MAX_SLOT = 99


class SaveError(Exception):
    """A failure to tell the user about; code is for programs."""

    def __init__(self, code, text):
        super().__init__(text)
        self.code = code

# (name, Xbox record offset, PS2 record offset, kind). The PS2 build's
# record is laid out like the Xbox one at the start, 4 bytes shorter from the
# money fields on, and longer again further in; only fields whose PS2 offset
# is known are carried over.
FIELDS = [
    ('in use', 0x0000, 0x0000, 'u8'),
    ('name', 0x0001, 0x0001, 'name'),
    ('earnings', 0x011C, 0x0118, 'u32'),     # career total
    ('money', 0x0124, 0x0120, 'u32'),        # spendable; the HUD's figure
    ('legend coins', 0x166EC, 0x167C0, 'u32'),   # spendable; earned with money
    ('coins earned', 0x166F0, 0x167C4, 'u32'),   # "Legend coin earnings"
    ('time stamp', 0x16700, 0x167D8, 'u64'),
]
PS2_RECORD_SIZE = 0x16800
PS2_HEAD = 0x200             # bytes plausible_record looks at

# (Xbox start, Xbox end, PS2 start, kind): 'copy' copies bytes; 'u8>u32'
# and 'u8>u32x' widen PS2 bytes to Xbox dwords (one entry, or an array).
SEGMENTS = [
    (0x0000, 0x0074, 0x0000, 'copy'),
    (0x0074, 0x0078, 0x0073, 'u8>u32'),
    (0x0078, 0x0708, 0x0074, 'copy'),
    (0x55C8, 0x56C6, 0x5678, 'copy'),
    (0x56CC, 0x5744, 0x5776, 'u8>u32'),
    (0x5744, 0x5780, 0x5794, 'copy'),
    (0x5784, 0x59A8, 0x57D0, 'copy'),
    (0x59A8, 0x164DC, 0x59F0, 'copy'),
    # 0x164FC: swing set (sub at 0x000F1939 copies it from the live
    # golfer), converted by convert_swing_set below.
    (0x166EC, 0x16700, 0x167C0, 'copy'),
    (0x16700, RECORD_SIZE, 0x167D8, 'copy'),   # u64 is 8-aligned on PS2
]
# Swing set: a byte and a float, then six entries of five 0-100 ratings,
# three quaternions and two floats. The PS2 compiler aligns the quaternions
# (and so the block and each entry) to 16 bytes.
SWING_XBOX, SWING_PS2 = 0x164FC, 0x16550
SWING_ENTRIES = 6
SWING_XBOX_ENTRY, SWING_PS2_ENTRY = 0x4C, 0x60
SWING_XBOX_FIRST, SWING_PS2_FIRST = 0x08, 0x10
SWING_PARTS = [   # (Xbox entry offset, PS2 entry offset, size)
    (0x00, 0x00, 0x14),   # ratings
    (0x14, 0x20, 0x30),   # three quaternions
    (0x44, 0x50, 0x08),   # two floats
]
# Suspended rounds: five blocks of the live round state (0x334CD0), one per
# game mode. The title writes the golfer's name into each (at +0x32) when
# the profile is made; an empty block with the name is "no round".
ROUND_BLOCKS = [0x0708 + i * 0xFC0 for i in range(5)]
ROUND_NAME = 0x32

# The nine unlock tables the title's lookup (sub_00050920) reads, Xbox
# offsets: (label, offset, stride, count); an entry's first byte is set
# when it is unlocked.
UNLOCKS = [
    ('tournament trophies', 0x01B8, 8, 35),
    ('table 1', 0x02D0, 4, 12),
    ('table 2', 0x0300, 4, 7),
    ('table 5', 0x031C, 4, 113),
    ('legend tour', 0x04E0, 6, 36),
    ('trophy balls', 0x05B8, 4, 23),
    ('table 7', 0x0614, 4, 61),
]


# --- PS2 containers ---------------------------------------------------------------

def read_psu(data):
    files, off = {}, 0
    if len(data) < 512:
        raise ValueError('too short for a .psu')
    mode, _, count = struct.unpack_from('<HHI', data, 0)
    if not mode & 0x20:
        raise ValueError('not a .psu (first entry is not a directory)')
    off = 512
    for _ in range(count):
        if off + 512 > len(data):
            break
        mode, _, size = struct.unpack_from('<HHI', data, off)
        name = data[off + 0x40:off + 0x40 + 448].split(b'\0')[0].decode('latin1')
        off += 512
        if mode & 0x10:      # file
            files[name] = data[off:off + size]
            off += (size + 1023) & ~1023
    return files


def lzari_decode(src, out_size):
    """Haruhiko Okumura's LZARI (N 4096, F 60), as Action Replay MAX uses."""
    N, F, THRESHOLD = 4096, 60, 2
    N_CHAR = 256 - THRESHOLD + F
    M = 15
    Q1, Q2, Q3, Q4 = 1 << M, 2 << M, 3 << M, 4 << M
    MAX_CUM = Q1 - 1
    char_to_sym = [0] * N_CHAR
    sym_to_char = [0] * (N_CHAR + 1)
    sym_freq = [0] * (N_CHAR + 1)
    sym_cum = [0] * (N_CHAR + 1)
    pos_cum = [0] * (N + 1)
    for sym in range(N_CHAR, 0, -1):
        ch = sym - 1
        char_to_sym[ch] = sym
        sym_to_char[sym] = ch
        sym_freq[sym] = 1
        sym_cum[sym - 1] = sym_cum[sym] + sym_freq[sym]
    for i in range(N, 0, -1):
        pos_cum[i - 1] = pos_cum[i] + 10000 // (i + 200)

    bitpos = [0]

    def bit():
        p = bitpos[0]
        bitpos[0] += 1
        b = src[p >> 3] if (p >> 3) < len(src) else 0
        return (b >> (7 - (p & 7))) & 1

    def update(sym):
        if sym_cum[0] >= MAX_CUM:
            c = 0
            for i in range(N_CHAR, 0, -1):
                sym_cum[i] = c
                sym_freq[i] = (sym_freq[i] + 1) >> 1
                c += sym_freq[i]
            sym_cum[0] = c
        i = sym
        while sym_freq[i] == sym_freq[i - 1]:
            i -= 1
        if i < sym:
            ch_i, ch_sym = sym_to_char[i], sym_to_char[sym]
            sym_to_char[i], sym_to_char[sym] = ch_sym, ch_i
            char_to_sym[ch_i], char_to_sym[ch_sym] = sym, i
        sym_freq[i] += 1
        while i > 0:
            i -= 1
            sym_cum[i] += 1

    st = {'low': 0, 'high': Q4, 'value': 0}
    for _ in range(M + 2):
        st['value'] = 2 * st['value'] + bit()

    def renorm():
        while True:
            if st['low'] >= Q2:
                st['value'] -= Q2; st['low'] -= Q2; st['high'] -= Q2
            elif st['low'] >= Q1 and st['high'] <= Q3:
                st['value'] -= Q1; st['low'] -= Q1; st['high'] -= Q1
            elif st['high'] > Q2:
                break
            st['low'] += st['low']
            st['high'] += st['high']
            st['value'] = 2 * st['value'] + bit()

    def decode_char():
        rng = st['high'] - st['low']
        x = ((st['value'] - st['low'] + 1) * sym_cum[0] - 1) // rng
        i, j = 1, N_CHAR
        while i < j:
            k = (i + j) // 2
            if sym_cum[k] > x:
                i = k + 1
            else:
                j = k
        sym = i
        st['high'] = st['low'] + (rng * sym_cum[sym - 1]) // sym_cum[0]
        st['low'] += (rng * sym_cum[sym]) // sym_cum[0]
        renorm()
        ch = sym_to_char[sym]
        update(sym)
        return ch

    def decode_pos():
        rng = st['high'] - st['low']
        x = ((st['value'] - st['low'] + 1) * pos_cum[0] - 1) // rng
        i, j = 1, N
        while i < j:
            k = (i + j) // 2
            if pos_cum[k] > x:
                i = k + 1
            else:
                j = k
        pos = i - 1
        st['high'] = st['low'] + (rng * pos_cum[pos]) // pos_cum[0]
        st['low'] += (rng * pos_cum[pos + 1]) // pos_cum[0]
        renorm()
        return pos

    text = bytearray(b' ' * N)
    r = N - F
    out = bytearray()
    while len(out) < out_size:
        c = decode_char()
        if c < 256:
            out.append(c)
            text[r] = c
            r = (r + 1) & (N - 1)
        else:
            i = (r - decode_pos() - 1) & (N - 1)
            for k in range(c - 255 + THRESHOLD):
                b = text[(i + k) & (N - 1)]
                out.append(b)
                text[r] = b
                r = (r + 1) & (N - 1)
    return bytes(out[:out_size])


def read_max(data):
    if data[:12] != b'Ps2PowerSave':
        raise ValueError('not an Action Replay .max')
    csize, nfiles, dsize = struct.unpack_from('<III', data, 0x50)
    stream = data[0x5C:]
    if len(stream) >= 4 and struct.unpack_from('<I', stream, 0)[0] == dsize:
        stream = stream[4:]
    s = lzari_decode(stream, dsize)
    files, off = {}, 0
    for _ in range(nfiles):
        size, name = struct.unpack_from('<I32s', s, off)
        off += 36
        files[name.split(b'\0')[0].decode('latin1')] = s[off:off + size]
        off += size
        off = ((off + 8 + 15) & ~15) - 8
    return files


# CodeBreaker's fixed RC4 state, as published in mymc's ps2save.py (Ross Ridge,
# public domain), and the layout it describes.
CBS_STATE = bytes.fromhex(
    '5f1f856f31aa3b1821b9ce1c074c9cb481b8ef9859aef926e380a3292d735162'
    '7c6446f4341af6e1ba3a0d82790a5c1671498eac8c9f351945943f560c91000b'
    'd7b0dd3966a176521357f3bb4ee5dcf06584b2d6df153c631d8914bdd236feb1'
    'ca8ba4c69e674737426d6a039270057d962f4090c4f13e3d01f7681ec3fc72b5'
    '54cfe741e44d835512220978fadea7060823bf0fccc19761c54ae6a011c2ea74'
    '0287d5d19db77e386053958d2577105e9b7fd86edaa22e204fcd8fcbbe5ae0ed'
    '2c9ad4e2afd0a9e8ad7abca8f2eeebf5a69928246c2b755df8d38617fbc07bb3'
    '58dbc74bff0450e98869c92aabfd5b1b8ad9ec27440e33c86b933248b63043a5')


def cbs_crypt(data):
    s, out, j = bytearray(CBS_STATE), bytearray(data), 0
    for n in range(len(out)):
        i = (n + 1) & 0xFF
        j = (j + s[i]) & 0xFF
        s[i], s[j] = s[j], s[i]
        out[n] ^= s[(s[i] + s[j]) & 0xFF]
    return bytes(out)


def read_cbs(data):
    if data[:4] != b'CFU\0' or len(data) < 92:
        raise ValueError('not a CodeBreaker .cbs')
    hlen, size = struct.unpack_from('<II', data, 8)
    try:
        body = zlib.decompressobj().decompress(cbs_crypt(data[hlen:]), size)
    except zlib.error as e:
        raise ValueError(f'damaged .cbs ({e})')
    files, off = {}, 0
    while off + 64 <= len(body):
        n = struct.unpack_from('<I', body, off + 16)[0]
        name = body[off + 32:off + 64].split(b'\0')[0].decode('latin1')
        files[name] = body[off + 64:off + 64 + n]
        off += 64 + n
    return files


class Ps2Card:
    """A whole PS2 memory card image (.ps2 / .mcd / .bin, PCSX2 or a raw dump),
    with or without the 16-byte ECC spare area after each 512-byte page."""

    MAGIC = b'Sony PS2 Memory Card Format '

    def __init__(self, data):
        if not data.startswith(self.MAGIC):
            raise ValueError('not a PS2 memory card image')
        (self.page, ppc, _ppb, _, clusters, self.alloc_off, _aend, self.root,
         ) = struct.unpack_from('<HHHHIIII', data, 40)
        self.ifc = [c for c in struct.unpack_from('<32I', data, 80) if c]
        self.data = data
        self.raw_page = self.page + (16 if len(data) >= clusters * ppc * (self.page + 16) else 0)
        self.ppc = ppc
        self.csize = self.page * ppc
        self.fat_per_cluster = self.csize // 4

    def cluster(self, n):
        out = b''
        for p in range(self.ppc):
            o = (n * self.ppc + p) * self.raw_page
            out += self.data[o:o + self.page]
        return out

    def fat(self, n):
        per = self.fat_per_cluster
        ind = struct.unpack_from('<I', self.cluster(self.ifc[n // (per * per)]), (n // per) % per * 4)[0]
        return struct.unpack_from('<I', self.cluster(ind), n % per * 4)[0]

    def chain(self, first, size):
        out, c = b'', first
        while len(out) < size:
            out += self.cluster(self.alloc_off + c)
            e = self.fat(c)
            if e == 0xFFFFFFFF or not e & 0x80000000:
                break
            c = e & 0x7FFFFFFF
        return out[:size]

    def listdir(self, first, count):
        raw = self.chain(first, count * 512)
        ents = []
        for i in range(count):
            mode, length = struct.unpack_from('<H2xI', raw, i * 512)
            clus = struct.unpack_from('<I', raw, i * 512 + 0x10)[0]
            name = raw[i * 512 + 0x40:i * 512 + 0x60].split(b'\0')[0].decode('latin1')
            if mode & 0x8000 and name not in ('.', '..'):
                ents.append((name, mode, length, clus))
        return ents

    def folders(self):
        root = self.cluster(self.alloc_off + self.root)
        count = struct.unpack_from('<I', root, 4)[0]
        return {n: (l, c) for n, m, l, c in self.listdir(self.root, count) if m & 0x20}

    def read_folder(self, name):
        length, clus = self.folders()[name]
        return {n: self.chain(c, l) for n, m, l, c in self.listdir(clus, length) if m & 0x10}


def read_ps2(path):
    """name -> bytes for the files of the PS2 save folder."""
    if os.path.isdir(path):
        for sub in PS2_FOLDERS:
            if os.path.isdir(os.path.join(path, sub)):
                path = os.path.join(path, sub)
                break
        return {n: open(os.path.join(path, n), 'rb').read()
                for n in sorted(os.listdir(path)) if os.path.isfile(os.path.join(path, n))}
    data = open(path, 'rb').read()
    ext = os.path.splitext(path)[1].lower()
    if data[:12] == b'Ps2PowerSave' or ext == '.max':
        return read_max(data)
    if data[:4] == b'CFU\0' or ext == '.cbs':
        return read_cbs(data)
    if ext == '.psu':
        return read_psu(data)
    if data.startswith(Ps2Card.MAGIC):
        card = Ps2Card(data)
        have = card.folders()
        for sub in PS2_FOLDERS:
            if sub in have:
                return card.read_folder(sub)
        tw = [n for n in have if 'BASLUS-2100' in n or 'BASLUS-20757' in n]
        raise ValueError(f'no {PS2_FOLDERS[0]} save on this card' + (f' (found {", ".join(tw)})' if tw else '')
                         + f'; folders: {", ".join(sorted(have))}')
    return {os.path.basename(path): data}


# --- the profile record -------------------------------------------------------------

def plausible_record(buf, off):
    if off < 0 or off + PS2_HEAD > len(buf) or buf[off] != 1:
        return False
    name = buf[off + 1:off + 12].split(b'\0')[0]
    return 0 < len(name) <= 10 and all(0x20 <= c < 0x7F for c in name)


def find_record(buf):
    """Offsets where a PS2 profile record plausibly starts, best first. The
    PS2 file keeps the title's settings first; the profile follows a run of
    0x33 fill bytes (0x8D10 in a retail save)."""
    hits, fill = [], b'\x33' * 16
    at = buf.find(fill)
    while at >= 0:
        end = at
        while end < len(buf) and buf[end] == 0x33:
            end += 1
        if plausible_record(buf, end) and end not in hits:
            hits.append(end)
        at = buf.find(fill, end)
    return hits


def field(rec, off, kind):
    if kind == 'u8':
        return rec[off]
    if kind == 'u32':
        return struct.unpack_from('<I', rec, off)[0]
    if kind == 'u64':
        return '0x%016X' % struct.unpack_from('<Q', rec, off)[0]
    return repr(rec[off:off + 11].split(b'\0')[0].decode('latin1'))


def fields(rec):
    """The decoded fields of an Xbox record, for --json and the window."""
    out = {}
    for name, off, _, kind in FIELDS:
        v = field(rec, off, kind)
        out[name.replace(' ', '_')] = v.strip("'") if kind == 'name' else v
    return out


def dump_fields(rec, ps2=False, indent='    '):
    for name, xoff, poff, kind in FIELDS:
        off = poff if ps2 else xoff
        if off is not None:
            print(f'{indent}{off:#07x}  {name:<13} {field(rec, off, kind)}')


def ps2_to_xbox(ps2):
    """The Xbox profile record for a PS2 profile record (see SEGMENTS)."""
    if len(ps2) < PS2_RECORD_SIZE:
        raise ValueError(f'PS2 record is {len(ps2):#x} bytes, expected {PS2_RECORD_SIZE:#x}')
    rec = bytearray(RECORD_SIZE)
    for xs, xe, ps, kind in SEGMENTS:
        if kind == 'copy':
            rec[xs:xe] = ps2[ps:ps + xe - xs]
        else:   # u8>u32
            for i in range((xe - xs) // 4):
                struct.pack_into('<I', rec, xs + i * 4, ps2[ps + i])
    rec[SWING_XBOX] = ps2[SWING_PS2]
    rec[SWING_XBOX + 4:SWING_XBOX + 8] = ps2[SWING_PS2 + 4:SWING_PS2 + 8]
    for k in range(SWING_ENTRIES):
        xe = SWING_XBOX + SWING_XBOX_FIRST + k * SWING_XBOX_ENTRY
        pe = SWING_PS2 + SWING_PS2_FIRST + k * SWING_PS2_ENTRY
        for xo, po, n in SWING_PARTS:
            rec[xe + xo:xe + xo + n] = ps2[pe + po:pe + po + n]
    name = ps2[1:12].split(b'\0')[0][:10]
    for b in ROUND_BLOCKS:
        rec[b + ROUND_NAME:b + ROUND_NAME + len(name) + 1] = name + b'\0'
    return bytes(rec)


def dump_unlocks(rec, indent='    '):
    parts = []
    for label, off, stride, count in UNLOCKS:
        owned = sum(1 for i in range(count) if rec[off + i * stride])
        parts.append(f'{label} {owned}/{count}')
    print(f'{indent}unlocked   ' + ', '.join(parts))


def _crc_table():
    t = []
    for i in range(256):
        a = i
        for _ in range(8):
            a = (a ^ 0x09823B6E if a & 1 else a) >> 1
        t.append(a)
    return t


CRC_TABLE = _crc_table()


def title_crc(data):
    c = 0xFFFFFFFF
    for b in data:
        c = (c >> 8) ^ CRC_TABLE[(b ^ c) & 0xFF]
    return c ^ 0xFFFFFFFF


def sign(body):
    return hmac.new(SIG_KEY, body, hashlib.sha1).digest()


def xbox_file(rec):
    body = HEADER + rec + VERSION
    body += struct.pack('<I', title_crc(body))
    return body + sign(body)


# --- Xbox save folders ----------------------------------------------------------------

def meta_name(folder):
    """The save's name from its SaveMeta.xbx ("User 1", "Replay 2"), or None."""
    try:
        raw = open(os.path.join(folder, 'SaveMeta.xbx'), 'rb').read()
    except OSError:
        return None
    for line in raw.decode('utf-16', 'replace').splitlines():
        if line.startswith('Name='):
            return line[5:]
    return None


def save_meta(name):
    return b'\xff\xfe' + f'Name={name}\r\n'.encode('utf-16-le')


def find_save_dir(title_dir, name):
    if not os.path.isdir(title_dir):
        return None
    for d in sorted(os.listdir(title_dir)):
        if meta_name(os.path.join(title_dir, d)) == name:
            return os.path.join(title_dir, d)
    return None


def inspect(path):
    data = None
    if os.path.isfile(path):
        data = open(path, 'rb').read()
    if data is not None and len(data) == XBOX_FILE_SIZE and data[:8] == HEADER:
        ok = sign(data[:-20]) == data[-20:]
        crc_ok = title_crc(data[:-24]) == struct.unpack_from('<I', data, len(data) - 24)[0]
        print(f'Xbox profile, {len(data)} bytes, checksum {"valid" if crc_ok else "INVALID"}, '
              f'signature {"valid" if ok else "INVALID for this runtime"}')
        print(f'  format bytes {data[-28:-24].hex(" ")}')
        dump_fields(data[8:8 + RECORD_SIZE])
        dump_unlocks(data[8:8 + RECORD_SIZE])
        return 0
    if data is None:
        found = find_xbox_saves(path)
        for folder, name, files in found:
            print(f'Xbox save "{name}" in {folder}')
            for n, b in files.items():
                print(f'  {n:<20} {len(b):7d} bytes, checksum valid, signature '
                      f'{"valid" if sign(b[:-20]) == b[-20:] else "from another console (re-signed on import)"}')
                if len(b) == XBOX_FILE_SIZE and b[:8] == HEADER:
                    dump_fields(b[8:8 + RECORD_SIZE], False, '      ')
        if found:
            return 0
    files = read_ps2(path)
    print(f'PS2 save: {len(files)} file(s)')
    for n, b in files.items():
        hits = find_record(b)
        print(f'  {n:<20} {len(b):7d} bytes' + (f'  profile at {", ".join(hex(h) for h in hits)}' if hits else ''))
        if hits:
            dump_fields(b[hits[0]:], True, '      ')
            if len(b) - hits[0] >= PS2_RECORD_SIZE:
                rec = ps2_to_xbox(b[hits[0]:])
                print('      as Xbox:')
                dump_fields(rec, False, '      ')
                dump_unlocks(rec, '      ')
                busy = [i for i in range(5) if any(b[hits[0] + 0x718 + i * 0xFE0 + 0x40:
                                                     hits[0] + 0x718 + (i + 1) * 0xFE0])]
                if busy:
                    print(f'      suspended rounds in game mode block(s) {busy} are not carried over')
    return 0


# --- importing ------------------------------------------------------------------------

def is_title_file(data):
    """Every file this title saves ends in its own checksum and a signature."""
    return len(data) > 24 and struct.unpack_from('<I', data, len(data) - 24)[0] == title_crc(data[:-24])


def find_xbox_saves(root):
    """[(folder, name, {file: bytes})] of this title's saves under root. The
    files' checksum says they are the title's, whatever the folders are called."""
    out = []
    for d, subs, names in os.walk(root):
        subs.sort()
        name = meta_name(d)
        if name is None:
            continue
        files = {}
        for n in sorted(names):
            if not n.lower().endswith('.xbx'):
                data = open(os.path.join(d, n), 'rb').read()
                if is_title_file(data):
                    files[n] = data
        if files:
            out.append((d, name, files))
    return out


def resign(data):
    return data[:-20] + sign(data[:-20])


def free_slot(title_dir):
    for n in range(1, MAX_SLOT + 1):
        if not find_save_dir(title_dir, f'User {n}'):
            return n
    raise SaveError('full', 'every profile slot is taken')


def same_profile(title_dir, data):
    """The slot that already holds exactly this profile, or None."""
    for n in range(1, MAX_SLOT + 1):
        d = find_save_dir(title_dir, f'User {n}')
        path = os.path.join(d, f'User {n}') if d else ''
        if os.path.isfile(path) and open(path, 'rb').read() == data:
            return n
    return None


def set_aside(saves, folder):
    """Move a save folder that is being replaced to <saves>/import_backup/."""
    base = os.path.join(saves, 'import_backup', os.path.basename(folder))
    dst, n = base, 1
    while os.path.exists(dst):
        n += 1
        dst = f'{base}.{n}'
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.move(folder, dst)
    return dst


def write_save(saves, name, files, extra, force):
    """Write one save folder; files' names follow the save's. -> result entry."""
    title_dir = os.path.join(saves, 'UDATA', TITLE_ID)
    old, backup = find_save_dir(title_dir, name), None
    if old:
        if all(os.path.isfile(os.path.join(old, n)) and open(os.path.join(old, n), 'rb').read() == b
               for n, b in files.items()):
            return {'name': name, 'folder': old, 'unchanged': True}
        if not force:
            raise SaveError('exists', f'{name} already exists in {title_dir}; '
                                      'use --force to replace it (it is backed up first) or --slot for another profile')
        backup = set_aside(saves, old)
    folder = old or os.path.join(title_dir, secrets.token_hex(6).upper())
    os.makedirs(folder)
    for n, b in {'SaveMeta.xbx': save_meta(name), **extra, **files}.items():
        with open(os.path.join(folder, n), 'wb') as f:
            f.write(b)
    r = {'name': name, 'folder': folder}
    if backup:
        r['backup'] = backup
    return r


def import_profile(data, saves, slot, force):
    title_dir = os.path.join(saves, 'UDATA', TITLE_ID)
    if slot is None:
        slot = same_profile(title_dir, data) or free_slot(title_dir)
    name = f'User {slot}'
    return write_save(saves, name, {name: data}, {}, force)


def import_xbox(found, saves, slot, force):
    title_dir = os.path.join(saves, 'UDATA', TITLE_ID)
    profiles = [x for x in found if x[1].startswith('User ')]
    if slot is not None and len(profiles) != 1:
        raise SaveError('slot', f'--slot needs a save with one profile; this has {len(profiles)}')
    plan = []
    for folder, name, files in found:
        if slot is not None and name.startswith('User '):
            files = {f'User {slot}' if n == name else n: b for n, b in files.items()}
            name = f'User {slot}'
        extra = {}
        for n in ('SaveImage.xbx',):
            p = os.path.join(folder, n)
            if os.path.isfile(p):
                extra[n] = open(p, 'rb').read()
        plan.append((name, {n: resign(b) for n, b in files.items()}, extra))
    if not force:   # all of them or none
        taken = []
        for name, files, _ in plan:
            d = find_save_dir(title_dir, name)
            if d and any(not os.path.isfile(os.path.join(d, n)) or open(os.path.join(d, n), 'rb').read() != b
                         for n, b in files.items()):
                taken.append(name)
        if taken:
            raise SaveError('exists', f'already in {title_dir}: {", ".join(taken)}; '
                                      'use --force to replace (the old ones are backed up first)')
    return [write_save(saves, name, files, extra, force) for name, files, extra in plan]


def run_import(path, saves, slot=None, force=False, user=None, record_offset=None):
    """Import any supported save. -> the result --json prints; raises SaveError."""
    if not os.path.exists(path):
        raise SaveError('missing', f'{path} does not exist')
    if slot is not None and not 1 <= slot <= MAX_SLOT:
        raise SaveError('slot', f'slot must be 1 to {MAX_SLOT}')
    try:
        if os.path.isfile(path) and zipfile.is_zipfile(path):
            return import_zip(path, saves, slot, force, user, record_offset)
        if os.path.isdir(path):
            found = find_xbox_saves(path)
            if found:
                done = import_xbox(found, saves, slot, force)
                recs = [b for _, _, files in found for b in files.values()
                        if len(b) == XBOX_FILE_SIZE and b[:8] == HEADER]
                return {'ok': True, 'kind': 'xbox', 'source': path, 'imported': done,
                        'profile': fields(recs[0][8:8 + RECORD_SIZE]) if recs else None}
        else:
            data = open(path, 'rb').read()
            if len(data) == XBOX_FILE_SIZE and data[:8] == HEADER:
                if not is_title_file(data):
                    raise SaveError('damaged', f'{path}: the profile\'s checksum is wrong (damaged file)')
                return {'ok': True, 'kind': 'xbox', 'source': path,
                        'imported': [import_profile(resign(data), saves, slot, force)],
                        'profile': fields(data[8:8 + RECORD_SIZE])}
        rec = ps2_record(path, user, record_offset)
        return {'ok': True, 'kind': 'ps2', 'source': path,
                'imported': [import_profile(xbox_file(rec), saves, slot, force)], 'profile': fields(rec)}
    except (OSError, ValueError, struct.error, IndexError) as e:
        raise SaveError('unreadable', f'{path}: {e}')


def import_zip(path, saves, slot, force, user, record_offset):
    """The save inside a .zip: the folder as a whole, else each file in it."""
    with tempfile.TemporaryDirectory() as tmp:
        with zipfile.ZipFile(path) as z:
            if sum(i.file_size for i in z.infolist()) > 256 << 20:
                raise SaveError('unreadable', f'{path}: too large to be a save')
            z.extractall(tmp)   # drops absolute paths and ".." itself
        spots = [tmp] + [os.path.join(d, n) for d, subs, names in os.walk(tmp)
                         for n in sorted(subs) + sorted(names) if not n.lower().endswith('.zip')]
        for spot in spots:
            try:
                r = run_import(spot, saves, slot, force, user, record_offset)
            except SaveError as e:
                if e.code in ('unreadable', 'no-profile', 'missing', 'damaged'):
                    continue
                raise
            r['source'] = path
            return r
    raise SaveError('no-profile', f'{path}: no Tiger Woods PGA TOUR 2005 save in this .zip')


def ps2_record(path, user=None, off=None):
    files = read_ps2(path)
    for n, b in files.items():
        if user and n != user:
            continue
        hits = [off] if off is not None else find_record(b)
        if hits and plausible_record(b, hits[0]):
            return ps2_to_xbox(b[hits[0]:])
    raise SaveError('no-profile', f'{path}: no Tiger Woods PGA TOUR 2005 profile found in it')


def default_saves():
    """Where the game keeps its saves: what a launcher's setup left beside this
    script, else ./saves, else the saves folder next to scripts/."""
    here = os.path.dirname(os.path.abspath(__file__))
    try:
        told = open(os.path.join(here, 'saves_dir.txt'), encoding='utf-8-sig').read().strip()
        if told:
            return told
    except OSError:
        pass
    if os.path.isdir('saves'):
        return os.path.abspath('saves')
    return os.path.join(os.path.dirname(here), 'saves')


def summary(r):
    lines = []
    for i in r['imported']:
        lines.append(f'{i["name"]}: ' + ('already imported, nothing changed' if i.get('unchanged') else i['folder']))
        if i.get('backup'):
            lines.append(f'  the {i["name"]} that was there is now in {i["backup"]}')
    p = r.get('profile')
    if p:
        lines.append(f'Golfer {p["name"]}, ${p["money"]:,} to spend, ${p["earnings"]:,} earned, {p["legend_coins"]} legend coins')
    return '\n'.join(lines)


# --- the window ------------------------------------------------------------------------

def gui(saves, pick_now):
    try:
        import tkinter as tk
        from tkinter import filedialog, messagebox, ttk
        root = tk.Tk()
    except Exception as e:   # no tkinter, or no display
        sys.exit(f'No window can be shown ({e}).\nOn Linux install python3-tk, or give the save on the command line:\n'
                 f'    python {sys.argv[0]} <save> [--saves <folder>]')
    root.title('Import a PS2 or Xbox save - Tiger Woods PGA TOUR 2005')
    root.resizable(False, False)
    src, dst, slot = tk.StringVar(), tk.StringVar(value=saves), tk.StringVar(value='Automatic')
    note = tk.StringVar(value='Close the game first. Pick a save file, or a save folder.')
    f = ttk.Frame(root, padding=14)
    f.grid()

    def pick_file():
        p = filedialog.askopenfilename(parent=root, title='Pick your PS2 or Xbox save', filetypes=[
            ('Saves', '*.psu *.cbs *.max *.ps2 *.mcd *.bin *.zip BASLUS-* User*'), ('All files', '*')])
        if p:
            src.set(p)

    def pick_folder():
        p = filedialog.askdirectory(parent=root, title='Pick the UDATA, 45410054 or BASLUS-21002 folder')
        if p:
            src.set(p)

    def pick_saves():
        p = filedialog.askdirectory(parent=root, title="Pick the game's saves folder", initialdir=dst.get())
        if p:
            dst.set(p)

    def go(force=False):
        if not src.get():
            note.set('Pick a save first.')
            return
        n = None if slot.get() == 'Automatic' else int(slot.get().split()[1])
        try:
            r = run_import(src.get(), dst.get(), n, force)
        except SaveError as e:
            if e.code == 'exists' and not force:
                if messagebox.askyesno('Replace?', f'{e}\n\nReplace it? The old one is kept in import_backup.', parent=root):
                    go(True)
                return
            note.set(str(e))
            messagebox.showerror('Not imported', str(e), parent=root)
            return
        note.set(summary(r))
        messagebox.showinfo('Imported', summary(r) + '\n\nStart the game and choose the profile on User Select.', parent=root)

    rows = (('Save', src, (('File...', pick_file), ('Folder...', pick_folder))),
            ("Game's saves", dst, (('Change...', pick_saves),)))
    for y, (label, var, buttons) in enumerate(rows):
        ttk.Label(f, text=label).grid(row=y, column=0, sticky='w', pady=3)
        ttk.Entry(f, textvariable=var, width=58).grid(row=y, column=1, padx=8)
        for x, (text, cmd) in enumerate(buttons):
            ttk.Button(f, text=text, command=cmd).grid(row=y, column=2 + x, padx=2)
    ttk.Label(f, text='Profile slot').grid(row=2, column=0, sticky='w', pady=3)
    ttk.Combobox(f, textvariable=slot, state='readonly', width=14,
                 values=['Automatic'] + [f'User {n}' for n in range(1, 9)]).grid(row=2, column=1, sticky='w', padx=8)
    ttk.Label(f, textvariable=note, wraplength=560, justify='left').grid(row=3, column=0, columnspan=4, sticky='w', pady=10)
    ttk.Button(f, text='Import', command=go).grid(row=4, column=2, columnspan=2, sticky='e')
    if pick_now:
        root.after(100, pick_file)
    root.mainloop()
    return 0


def main():
    ap = argparse.ArgumentParser(description='Import a PS2 or Original Xbox Tiger Woods PGA TOUR 2005 save. '
                                             'With no arguments, pick the save in a window.')
    ap.add_argument('save', nargs='?', help='.psu / .cbs / .max / memory card image / BASLUS-21002 folder / '
                                            'Xbox UDATA or 45410054 folder / "User N" file / .zip of one')
    ap.add_argument('--gui', action='store_true', help='open the window')
    ap.add_argument('--json', action='store_true', help='print the result as one JSON object')
    ap.add_argument('--inspect', action='store_true', help='list what was found and the decoded fields; write nothing')
    ap.add_argument('--slot', type=int, help='Xbox profile slot, "User N" (default: the first free one)')
    ap.add_argument('--user', help='PS2 file holding the profile (default: the first with a record)')
    ap.add_argument('--record-offset', type=lambda s: int(s, 0), help='record offset in that file')
    ap.add_argument('--saves', help="the game's saves folder (default ./saves, or next to scripts/)")
    ap.add_argument('--force', action='store_true', help='replace an existing save (the old one moves to <saves>/import_backup/)')
    a = ap.parse_args()
    saves = a.saves or default_saves()

    if a.gui or (not a.save and not a.json and not a.inspect):
        return gui(saves, not a.gui)
    try:
        if not a.save:
            raise SaveError('usage', 'no save given')
        if a.inspect:
            out, real = io.StringIO(), sys.stdout
            if a.json:
                sys.stdout = out
            try:
                inspect(a.save)
            except (OSError, ValueError, struct.error, IndexError) as e:
                raise SaveError('unreadable', f'{a.save}: {e}')
            finally:
                sys.stdout = real
            if a.json:
                print(json.dumps({'ok': True, 'kind': 'inspect', 'source': a.save, 'text': out.getvalue()}))
            return 0
        r = run_import(a.save, saves, a.slot, a.force, a.user, a.record_offset)
    except SaveError as e:
        if a.json:
            print(json.dumps({'ok': False, 'code': e.code, 'error': str(e)}))
            return 1
        sys.exit(str(e))
    print(json.dumps(r) if a.json else summary(r))
    return 0


if __name__ == '__main__':
    sys.exit(main())
