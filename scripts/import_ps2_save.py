#!/usr/bin/env python3
"""Import a PS2 Tiger Woods PGA TOUR 2005 profile as an Xbox save.

    python scripts/import_ps2_save.py <save> [--slot N] [--saves saves]
    python scripts/import_ps2_save.py <save-or-xbox-file> --inspect

<save> is a PS2 memory card export of the game's save folder (BASLUS-21002):
an EMS .psu, an Action Replay .max, or the raw folder (or one USER file from
it). CodeBreaker .cbs exports are encrypted with CodeBreaker's own key, which
is not included; convert them to .psu first (mymc, PS2 Save Builder).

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

Fields of the record confirmed so far (offsets into the record):

    0x0000  u8      profile in use (1)
    0x0001  char[]  golfer name, up to 10 characters
    0x011C  u32     money
    0x0124  u32     money (second copy; kept equal)
    0x16700 u64     time stamp (title's clock at creation)

The PS2 build serialises the same record. Its USER file layout has not been
checked against a real PS2 save yet: --inspect lists where the record is
found (or why not) before anything is written, and --record-offset picks it
by hand.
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

FIELDS = [   # (name, offset, kind)
    ('in use', 0x0000, 'u8'),
    ('name', 0x0001, 'name'),
    ('money', 0x011C, 'u32'),
    ('money (copy)', 0x0124, 'u32'),
    ('time stamp', 0x16700, 'u64'),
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
    return {os.path.basename(path): data}


# --- the profile record -------------------------------------------------------------

def plausible_record(buf, off):
    if off < 0 or off + RECORD_SIZE > len(buf) or buf[off] != 1:
        return False
    name = buf[off + 1:off + 12].split(b'\0')[0]
    return 0 < len(name) <= 10 and all(0x20 <= c < 0x7F for c in name)


def find_record(buf):
    """Offsets where a profile record plausibly starts, best first."""
    hits = []
    if buf[:8] == HEADER and plausible_record(buf, 8):
        hits.append(8)
    for off in range(0, min(len(buf) - RECORD_SIZE + 1, 0x4000)):
        if off not in hits and plausible_record(buf, off):
            hits.append(off)
    return hits


def field(rec, off, kind):
    if kind == 'u8':
        return rec[off]
    if kind == 'u32':
        return struct.unpack_from('<I', rec, off)[0]
    if kind == 'u64':
        return '0x%016X' % struct.unpack_from('<Q', rec, off)[0]
    return repr(rec[off:off + 11].split(b'\0')[0].decode('latin1'))


def dump_fields(rec, indent='    '):
    for name, off, kind in FIELDS:
        print(f'{indent}{off:#07x}  {name:<13} {field(rec, off, kind)}')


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
        hits = find_record(b) if len(b) >= RECORD_SIZE else []
        print(f'  {n:<20} {len(b):7d} bytes' + (f'  record at {", ".join(hex(h) for h in hits)}' if hits else ''))
        if hits:
            dump_fields(b[hits[0]:hits[0] + RECORD_SIZE], '      ')
    return 0


def main():
    ap = argparse.ArgumentParser(description='Import a PS2 TW2005 profile as an Xbox save (see the module help).')
    ap.add_argument('save', help='.psu / .max / raw BASLUS-21002 folder or USER file (or an Xbox "User N" with --inspect)')
    ap.add_argument('--inspect', action='store_true', help='list what was found and the decoded fields; write nothing')
    ap.add_argument('--slot', type=int, default=1, help='Xbox profile slot, "User N" (default 1)')
    ap.add_argument('--user', help='PS2 file holding the profile (default: the first with a record)')
    ap.add_argument('--record-offset', type=lambda s: int(s, 0), help='record offset in that file')
    ap.add_argument('--saves', default='saves', help='runtime save folder (default ./saves)')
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
        if hits and hits[0] + RECORD_SIZE <= len(b):
            pick, off = n, hits[0]
            break
    if pick is None:
        sys.exit('no profile record found; run with --inspect, then pass --user / --record-offset')
    rec = bytearray(files[pick][off:off + RECORD_SIZE])
    struct.pack_into('<I', rec, 0x124, struct.unpack_from('<I', rec, 0x11C)[0])

    name = f'User {a.slot}'
    title_dir = os.path.join(a.saves, 'UDATA', TITLE_ID)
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
