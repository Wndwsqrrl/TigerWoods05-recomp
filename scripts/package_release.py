#!/usr/bin/env python3
"""Build the release archives.

    python scripts/package_release.py [--only win|linux|android] [--build] [--out dist]

    dist/TigerWoods05-Win64.zip             from build/win/Release/tw2005.exe
    dist/TigerWoods05-Linux-x86_64.tar.gz   from build-linux/tw2005
    dist/TigerWoods05-Android-arm64.apk     the app gradle built (assembleRelease)
    dist/SHA256SUMS.txt                     of those that are there

The first two hold one folder, TigerWoods05/, with the program, the scripts players
run, the licences, recomplauncher.json and a tw2005.env of the defaults. SDL3
is linked into the program, so there is no library to add.

Only the files named below go in, and the finished archive is opened again and
checked: nothing from game_data/, saves/, mods/ or assets/, no disc image, no
game executable, no picture. --build compiles first (the Linux program through
WSL when run on Windows).
"""

import argparse
import hashlib
import io
import os
import re
import subprocess
import sys
import tarfile
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOP = 'TigerWoods05'
SHARED = 'D:/recomp-work/mlb2k5 recomp xbox'   # CMakeLists.txt's TW05_MLB_ROOT default

# Text files: archive path -> repository path.
FILES = {
    'README.md': 'README.md',
    'LICENSE': 'LICENSE',
    'recomplauncher.json': 'recomplauncher.json',
    'scripts/import_ps2_save.py': 'scripts/import_ps2_save.py',
    'scripts/extract_ps2_prompts.py': 'scripts/extract_ps2_prompts.py',
    'licenses/xboxrecomp-LICENSE.txt': 'third_party/xboxrecomp/LICENSE',
    'licenses/xboxrecomp-NOTICE.txt': 'third_party/xboxrecomp/NOTICE',
    'licenses/LGPL-2.1.txt': 'third_party/xboxrecomp/LICENSES/LGPL-2.1.txt',
}
TARGETS = {
    'win': {
        'archive': 'TigerWoods05-Win64.zip',
        'program': ('tw2005.exe', 'build/win/Release/tw2005.exe', b'MZ'),
        'wrapper': 'scripts/import_save.cmd',
        'build': [['cmake', '--build', 'build/win', '--config', 'Release', '--target', 'tw2005', '--', '/m', '/v:m', '/nologo']],
    },
    'linux': {
        'archive': 'TigerWoods05-Linux-x86_64.tar.gz',
        'program': ('tw2005', 'build-linux/tw2005', b'\x7fELF'),
        'wrapper': 'scripts/import_save.sh',
        'build': [['cmake', '--build', 'build-linux', '--target', 'tw2005']],
    },
}

# What PC SETTINGS > PRESET > DEFAULTS gives (src/runtime/settings.cpp).
ENV = '''\
# Tiger Woods PGA TOUR 2005 settings: KEY=VALUE, # comments.
# Options & Extras > PC SETTINGS in the game changes these too.

# Resolution: native (480p), 720p, 1080p, 1440p or 4k
RECOMP_RES_SCALE=1080p
# Window: 0 windowed, 1 borderless, exclusive
RECOMP_FULLSCREEN=0
# 1: 16:9, 0: 4:3
RECOMP_WIDESCREEN=1
# In 4:3, fill the window (1) or show the original's black border (0)
RECOMP_FULL_FRAME=1
# Anisotropic filter: 1 (off), 2, 4, 8 or 16
RECOMP_AF=16
# 2D upscaler: 4 or 0 (off)
RECOMP_UI_UPSCALE=4
# 60 FPS pacing, and the screen's own V-Sync
RECOMP_FLIP_PACING=1
RECOMP_VSYNC=0
# Button prompts: auto (player 1's controller), xbox or ps
RECOMP_BUTTON_PROMPTS=auto
# Spin and boost buttons: auto (as the prompts), ps2 or xbox
TW05_SPIN_LAYOUT=auto
# Stick deadzone, 0 to 0.5
TW05_STICK_DEADZONE=0.08
# The button that does another's job, of A B X Y LB RB LT RT BACK START LS RS:
# TW05_PAD_A=X. Keys, up to four: RECOMP_KEY_A=Space,Mouse1 (README.md)
# Files in mods/
TW05_MODS=1
TW05_SKIP_INTRO=0
# FPS in the title bar
TW05_FPS=1
'''

FORBIDDEN = re.compile(r'(^|/)(game_data|saves|mods|assets|shadercache|texdump|recomp_gen)(/|$)'
                       r'|\.(iso|xiso|7z|xbe|xbx|png|jpg|psu|max|cbs|ps2|mcd|viv|big|img|log|pdb|map)$', re.I)


def fail(text):
    sys.exit(f'package_release: {text}')


def read(path):
    try:
        with open(path, 'rb') as f:
            return f.read()
    except OSError as e:
        fail(e)


def shared_root():
    """Where the SDL sources (and licences) are: as the build was configured."""
    for cache in ('build/win/CMakeCache.txt', 'build-linux/CMakeCache.txt'):
        path = os.path.join(ROOT, cache)
        if os.path.exists(path):
            m = re.search(r'^TW05_MLB_ROOT:\w+=(.+)$', read(path).decode('utf-8', 'replace'), re.M)
            if m and os.path.isdir(m.group(1).strip()):
                return m.group(1).strip()
    return SHARED


def build(target):
    for cmd in TARGETS[target]['build']:
        if target == 'linux' and os.name == 'nt':
            cmd = ['wsl', '--cd', ROOT, '--'] + cmd
        elif target == 'win' and os.name != 'nt':
            fail('the Windows program has to be built on Windows')
        print('$', ' '.join(cmd))
        if subprocess.run(cmd, cwd=ROOT).returncode:
            fail(f'the {target} build failed')


def contents(target):
    """[(archive path, bytes, executable)]"""
    t = TARGETS[target]
    name, src, magic = t['program']
    program = read(os.path.join(ROOT, src))
    if not program.startswith(magic):
        fail(f'{src} is not a {target} program')
    newest = max(os.path.getmtime(os.path.join(d, f)) for d, _, fs in os.walk(os.path.join(ROOT, 'src')) for f in fs)
    if os.path.getmtime(os.path.join(ROOT, src)) < newest:
        print(f'warning: {src} is older than the newest file in src/ (use --build)')
    eol = b'\r\n' if target == 'win' else b'\n'

    def text(path, end=eol):
        return read(path).replace(b'\r\n', b'\n').replace(b'\n', end)

    out = [(name, program, True)]
    for arc, rel in FILES.items():
        out.append((arc, text(os.path.join(ROOT, rel)), False))
    out.append((t['wrapper'], text(os.path.join(ROOT, t['wrapper'])), True))
    for lib in ('SDL', 'SDL_net'):
        out.append((f'licenses/{lib}3.txt'.replace('SDL_net3', 'SDL3_net'),
                    text(os.path.join(shared_root(), 'third_party', lib, 'LICENSE.txt')), False))
    out.append(('tw2005.env', ENV.encode().replace(b'\n', eol), False))
    return out


def check(path, want):
    if path.endswith('.zip'):
        with zipfile.ZipFile(path) as z:
            if z.testzip():
                fail(f'{path} is damaged')
            names = z.namelist()
    else:
        with tarfile.open(path) as t:
            names = t.getnames()
    if sorted(names) != sorted(f'{TOP}/{n}' for n, _, _ in want):
        fail(f'{path} does not hold what was put in it')
    bad = [n for n in names if FORBIDDEN.search(n)]
    if bad:
        os.remove(path)
        fail(f'game files must never be packaged: {", ".join(bad)}')


def package(target, out_dir):
    files = contents(target)
    path = os.path.join(out_dir, TARGETS[target]['archive'])
    os.makedirs(out_dir, exist_ok=True)
    now = time.time()
    if path.endswith('.zip'):
        with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for name, data, _ in files:
                z.writestr(zipfile.ZipInfo(f'{TOP}/{name}', time.localtime(now)[:6]), data, zipfile.ZIP_DEFLATED)
    else:
        with tarfile.open(path, 'w:gz') as t:
            for name, data, exe in files:
                i = tarfile.TarInfo(f'{TOP}/{name}')
                i.size, i.mtime, i.mode = len(data), int(now), 0o755 if exe else 0o644
                t.addfile(i, io.BytesIO(data))
    check(path, files)
    print(f'{path}: {os.path.getsize(path) / 1e6:.1f} MB, {len(files)} files')


APK = 'android/app/build/outputs/apk/release/app-release.apk'


def package_apk(out_dir, compile_first):
    if compile_first:
        wrapper = os.path.join(ROOT, 'android', 'gradlew.bat' if os.name == 'nt' else 'gradlew')
        if subprocess.run([wrapper, '-p', 'android', 'assembleRelease'], cwd=ROOT).returncode:
            fail('the android build failed')
    data = read(os.path.join(ROOT, APK))
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        if z.testzip():
            fail(f'{APK} is damaged')
        names = z.namelist()
    if 'lib/arm64-v8a/libmain.so' not in names:
        fail(f'{APK} has no game program')
    bad = [n for n in names if re.search(r'(^|/)(game_data|saves|mods)/|\.(iso|xiso|xbe|xbx|viv|big)$', n, re.I)]
    if bad:
        fail(f'game files must never be packaged: {", ".join(bad)}')
    os.makedirs(out_dir, exist_ok=True)
    # An app signed with another key cannot update this one, so a test-signed
    # APK never gets the release's name.
    name = 'TigerWoods05-Android-arm64.apk'
    if b'Android Debug' in data:
        print('warning: signed with the debug key, not for release (android/app/build.gradle)')
        name = name.replace('.apk', '-testkey.apk')
    path = os.path.join(out_dir, name)
    with open(path, 'wb') as f:
        f.write(data)
    print(f'{path}: {len(data) / 1e6:.1f} MB, {len(names)} files')


def sums(out_dir):
    names = [t['archive'] for t in TARGETS.values()] + ['TigerWoods05-Android-arm64.apk']
    with open(os.path.join(out_dir, 'SHA256SUMS.txt'), 'w', newline='\n') as f:
        for n in names:
            path = os.path.join(out_dir, n)
            if os.path.exists(path):
                f.write(f'{hashlib.sha256(read(path)).hexdigest()}  {n}\n')


def main():
    ap = argparse.ArgumentParser(description='Build the release archives.')
    ap.add_argument('--only', choices=[*sorted(TARGETS), 'android'], help='one system (default: all)')
    ap.add_argument('--build', action='store_true', help='compile first')
    ap.add_argument('--out', default=os.path.join(ROOT, 'dist'))
    a = ap.parse_args()
    for target in [a.only] if a.only else ['win', 'linux', 'android']:
        if target == 'android':
            package_apk(a.out, a.build)
            continue
        if a.build:
            build(target)
        package(target, a.out)
    sums(a.out)


if __name__ == '__main__':
    main()
