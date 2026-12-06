#!/usr/bin/env python3
"""bgm_transcode.py GAMEDIR — the game's BGM (WMA inside the game's DLLs) → GAMEDIR/oss_bgm/<fnv1a64>.ogg.

Proton can't decode WMA (core/bgmfix.c); the loader plays these instead.  Needs ffmpeg with the wmav2 decoder and
libvorbis (SteamOS ships both).  Idempotent: an existing .ogg is kept."""
import os, struct, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

ASF = bytes.fromhex('3026B2758E66CF11A6D900AA0062CE6C')
FPO = bytes.fromhex('A1DCAB8C47A9CF118EE400C00C205365')


def fnv1a64(b):
    x = 0xcbf29ce484222325
    for c in b:
        x = ((x ^ c) * 0x100000001b3) & 0xffffffffffffffff
    return x


def tracks(path):
    d = open(path, 'rb').read()
    i = d.find(ASF)
    while i != -1:
        j = d.find(FPO, i, i + 8192)
        if j > 0:
            n = struct.unpack_from('<Q', d, j + 40)[0]
            if 0 < n <= len(d) - i:
                yield d[i:i + n]
        i = d.find(ASF, i + 16)


def main():
    game = sys.argv[1]
    out = os.path.join(game, 'oss_bgm'); os.makedirs(out, exist_ok=True)
    jobs = []
    seen = set()
    for dll in sorted(os.listdir(game)):   # sotesw (46), SE sotesp (2), sotesx_d2 (13 arranged), sotesd_en (1)
        if not dll.lower().endswith('.dll') or dll.lower() in ('version.dll', 'realver.dll'):
            continue
        for t in tracks(os.path.join(game, dll)):
            if t not in seen:
                seen.add(t); jobs.append(t)
    def one(t):
        key = '%016x' % fnv1a64(t)
        dst = os.path.join(out, key + '.ogg')
        if os.path.exists(dst):
            return key, 'kept'
        with tempfile.NamedTemporaryFile(suffix='.wma', delete=False) as f:
            f.write(t); src = f.name
        try:
            r = subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', src, '-vn', '-c:a', 'libvorbis', '-q:a', '5',
                                dst + '.part.ogg'], capture_output=True, text=True)
            if r.returncode:
                return key, 'FAILED ' + r.stderr.strip()[:200]
            os.replace(dst + '.part.ogg', dst)
            return key, 'made'
        finally:
            os.unlink(src)
    with ThreadPoolExecutor(os.cpu_count() or 4) as ex:
        res = list(ex.map(one, jobs))
    for k, s in res:
        if s != 'kept':
            print(k, s)
    print(len(res), 'tracks', sum(s == 'made' for _, s in res), 'made', sum(s.startswith('FAILED') for _, s in res), 'failed')


if __name__ == '__main__':
    main()
