#!/usr/bin/env python3
"""Import a PS2 Tiger Woods PGA TOUR 2005 profile as an Xbox save.

    python scripts/import_ps2_save.py <save> [--slot N] [--saves saves]
    python scripts/import_ps2_save.py <save-or-xbox-file> --inspect

<save> is a whole PS2 memory card image (.ps2 / .mcd, PCSX2 or a raw dump,
with or without ECC) holding the game's BASLUS-21002 folder, or an export of
that folder: an EMS .psu, an Action Replay .max, or the raw folder (or its
BASLUS-21002 file). CodeBreaker .cbs exports are encrypted with
CodeBreaker's own key, which is not included; convert them to .psu first.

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
profile record (0x8D10 in a retail save). That record follows the Xbox
layout at the start, sits 4 bytes earlier from the money fields on, and
0x48 bytes later again by 0x5D00; the fields in between (appearance,
attributes, attire, trophies, tour progress) are not mapped yet. FIELDS
lists what is carried over. The rest of the Xbox profile comes from an
existing Xbox profile (--template; the first "User N" under --saves by
default), so a profile has to exist in the game first.
"""

import argparse
import hashlib
import hmac
import os
import secrets
import struct
import sys

TITLE_ID = '45410054'
RECORD_SIZE = 0x16728
HEADER = struct.pack('<II', 8, 0x33333333)
VERSION = bytes((0x0B, 0x0A, 0x0A, 0x33))
SIG_KEY = bytes(16)          # this runtime's XboxSignatureKey
XBOX_FILE_SIZE = len(HEADER) + RECORD_SIZE + len(VERSION) + 4 + 20
PS2_FOLDERS = ('BASLUS-21002', 'BU_BASLUS-21002')

# (name, Xbox record offset, PS2 record offset, kind). The PS2 build's
# record is laid out like the Xbox one at the start, 4 bytes shorter from the
# money fields on, and longer again further in; only fields whose PS2 offset
# is known are carried over.
FIELDS = [
    ('in use', 0x0000, 0x0000, 'u8'),
    ('name', 0x0001, 0x0001, 'name'),
    ('earnings', 0x011C, 0x0118, 'u32'),     # career total
    ('money', 0x0124, 0x0120, 'u32'),        # spendable; the HUD's figure
    ('time stamp', 0x16700, None, 'u64'),
]
PS2_HEAD = 0x200             # bytes of the PS2 record the mapped fields need
# The golfer's name is kept again in each of the profile's five golfer
# blocks (0xFC0 apart on Xbox, 0xFE0 on PS2) and once after them; the HUD's
# player label reads these. Written C-string style, as the title does.
NAME_COPIES = [0x073A + i * 0xFC0 for i in range(5)] + [0x59CA]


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
        raise ValueError('.cbs (CodeBreaker) exports are encrypted with a key this tool does not '
                         'carry; convert the save to .psu (mymc, PS2 Save Builder) and import that')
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


def dump_fields(rec, ps2=False, indent='    '):
    for name, xoff, poff, kind in FIELDS:
        off = poff if ps2 else xoff
        if off is not None:
            print(f'{indent}{off:#07x}  {name:<13} {field(rec, off, kind)}')


def find_template(title_dir):
    """An Xbox profile of the title to build on (the fields the PS2 record
    does not map come from it)."""
    if not os.path.isdir(title_dir):
        return None
    for d in sorted(os.listdir(title_dir)):
        sub = os.path.join(title_dir, d)
        for n in sorted(os.listdir(sub)) if os.path.isdir(sub) else []:
            f = os.path.join(sub, n)
            if n.startswith('User ') and os.path.getsize(f) == XBOX_FILE_SIZE:
                with open(f, 'rb') as fh:
                    if fh.read(8) == HEADER:
                        return f
    return None


def ps2_to_xbox(ps2, template):
    """The template's record with the PS2 record's mapped fields."""
    rec = bytearray(template)
    for _name, xoff, poff, kind in FIELDS:
        if poff is None:
            continue
        if kind == 'name':
            name = ps2[poff:poff + 11].split(b'\0')[0][:10]
            rec[xoff:xoff + 11] = name.ljust(11, b'\0')
            for o in NAME_COPIES:
                rec[o:o + len(name) + 1] = name + b'\0'
        else:
            n = {'u8': 1, 'u32': 4, 'u64': 8}[kind]
            rec[xoff:xoff + n] = ps2[poff:poff + n]
    return bytes(rec)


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

def save_meta(name):
    return b'\xff\xfe' + f'Name={name}\r\n'.encode('utf-16-le')


def find_save_dir(title_dir, name):
    if not os.path.isdir(title_dir):
        return None
    want = save_meta(name)
    for d in sorted(os.listdir(title_dir)):
        meta = os.path.join(title_dir, d, 'SaveMeta.xbx')
        if os.path.isfile(meta) and open(meta, 'rb').read() == want:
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
        return 0
    files = read_ps2(path)
    print(f'PS2 save: {len(files)} file(s)')
    for n, b in files.items():
        hits = find_record(b)
        print(f'  {n:<20} {len(b):7d} bytes' + (f'  profile at {", ".join(hex(h) for h in hits)}' if hits else ''))
        if hits:
            dump_fields(b[hits[0]:], True, '      ')
    return 0


def main():
    ap = argparse.ArgumentParser(description='Import a PS2 TW2005 profile as an Xbox save (see the module help).')
    ap.add_argument('save', help='.psu / .max / raw BASLUS-21002 folder or USER file (or an Xbox "User N" with --inspect)')
    ap.add_argument('--inspect', action='store_true', help='list what was found and the decoded fields; write nothing')
    ap.add_argument('--slot', type=int, default=1, help='Xbox profile slot, "User N" (default 1)')
    ap.add_argument('--user', help='PS2 file holding the profile (default: the first with a record)')
    ap.add_argument('--record-offset', type=lambda s: int(s, 0), help='record offset in that file')
    ap.add_argument('--saves', default='saves', help='runtime save folder (default ./saves)')
    ap.add_argument('--template', help='Xbox "User N" to build on (default: the first profile under --saves)')
    ap.add_argument('--force', action='store_true', help='replace an existing "User N" (the old file moves to <saves>/import_backup/)')
    a = ap.parse_args()

    try:
        if a.inspect:
            return inspect(a.save)
        files = read_ps2(a.save)
    except (OSError, ValueError) as e:
        sys.exit(f'{a.save}: {e}')

    pick, off = None, a.record_offset
    for n, b in files.items():
        if a.user and n != a.user:
            continue
        hits = [off] if off is not None else find_record(b)
        if hits and plausible_record(b, hits[0]):
            pick, off = n, hits[0]
            break
    if pick is None:
        sys.exit('no profile record found; run with --inspect, then pass --user / --record-offset')
    name = f'User {a.slot}'
    title_dir = os.path.join(a.saves, 'UDATA', TITLE_ID)
    tpl = a.template or find_template(title_dir)
    if not tpl:
        sys.exit('no Xbox profile to build on: create one in the game first (or pass --template)')
    with open(tpl, 'rb') as f:
        tdata = f.read()
    if len(tdata) != XBOX_FILE_SIZE or tdata[:8] != HEADER:
        sys.exit(f'{tpl} is not a TW2005 Xbox profile')
    rec = ps2_to_xbox(files[pick][off:], tdata[8:8 + RECORD_SIZE])
    print(f'building on {tpl}')
    folder = find_save_dir(title_dir, name)
    target = os.path.join(folder, name) if folder else None
    if target and os.path.exists(target):
        if not a.force:
            sys.exit(f'{target} exists; pass --force to replace it (or --slot for another profile)')
        backup = os.path.join(a.saves, 'import_backup', os.path.basename(folder), name)
        os.makedirs(os.path.dirname(backup), exist_ok=True)
        os.replace(target, backup)
        print(f'previous {name} kept as {backup}')
    if not folder:
        folder = os.path.join(title_dir, secrets.token_hex(6).upper())
        os.makedirs(folder)
        with open(os.path.join(folder, 'SaveMeta.xbx'), 'wb') as f:
            f.write(save_meta(name))
        target = os.path.join(folder, name)
    with open(target, 'wb') as f:
        f.write(xbox_file(bytes(rec)))
    print(f'{pick} @ {off:#x} -> {target}')
    dump_fields(rec)
    return 0


if __name__ == '__main__':
    sys.exit(main())
