#!/usr/bin/env python3
"""Writes the downloadable profiles (android/PROFILES.md) into a folder: a checkout of the public repository's data-only "profiles" branch.

    python3 scripts/profiles_publish.py <folder> [title ID ...]

For each game (default: every Switch 2 profile the APK builds in, dm/games/04*/game.tsv) it writes
    games/<title ID>/<shader inputs>/game.tsv                  the profile's game.tsv (the launcher's keys: ProfileFetch.apply)
    games/<title ID>/<shader inputs>/vk_delta-<DMSH_VK_CHAIN>.tsv   its shader delta manifest, when it is of this tree's version, game and inputs (hashes only:
                                                               vk_android_delta.py's leak check)
then manifest.tsv over every such file in the folder (the files of earlier versions stay, so older APKs keep theirs). <shader inputs> is the profile's
dmsh_chain.py inputs digest: an APK takes only the files of its own inputs and chain, the rest is for other APKs. Data only: no code, no game data, nothing
derived from a game's files. The folder is not committed or pushed: that is the user's step (git -C <folder> add -A, commit, push the profiles branch).
Exit status 1 when a profile cannot be published (a delta of another version is skipped with a line, not an error).
"""
import hashlib
import os
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'dm/gfx/tools'), str(ROOT / 'dm/games')]
import dmsh_chain   # noqa: E402
import game as games   # noqa: E402
import vk_android_delta as delta   # noqa: E402

SAFE = re.compile(r'games/[0-9A-F]{16}/[0-9a-f]{12}/(game\.tsv|vk_delta-[0-9a-f]{12}\.tsv)')
LEAKS = re.compile(r'/Users/|/home/|[A-Za-z]:\\|/sdcard/|/storage/')
HEAD = ('# Swap2-Native downloadable profiles (scripts/profiles_publish.py, android/PROFILES.md): the files below, with their SHA-256 and size. The app takes\n'
        '# only those of its own games, shader inputs and shader chain; any other file, or one that does not match, is ignored and the APK\'s copy counts.\n')


def vk_chain():
    m = re.search(r'#define\s+DMSH_VK_CHAIN\s+"([0-9a-f]{12})"', (ROOT / 'dm/gfx/nvn/dmsh_chain_vk.h').read_text())
    if not m: sys.exit('[RED] dm/gfx/nvn/dmsh_chain_vk.h has no DMSH_VK_CHAIN')
    return m.group(1)


def manifest(out):
    rows = []
    for p in sorted((out / 'games').rglob('*')):
        rel = p.relative_to(out).as_posix()
        if p.is_file() and SAFE.fullmatch(rel):
            b = p.read_bytes()
            rows.append(f'file\t{rel}\t{hashlib.sha256(b).hexdigest()}\t{len(b)}\n')
    return HEAD + 'format\t1\n' + ''.join(rows)


def publish(out, gid, chain):
    """→ the lines to print; raises SystemExit for a profile that cannot be published"""
    g = games.load(gid)
    inputs = dmsh_chain.inputs(g)
    dst = out / 'games' / gid / inputs
    lines = []
    text = g.table('game.tsv').read_text(encoding='utf-8')
    leak = LEAKS.search(text)
    if leak: sys.exit(f'[RED] {gid}: game.tsv holds a path ({leak.group(0)}...): not published')
    dst.mkdir(parents=True, exist_ok=True)
    (dst / 'game.tsv').write_bytes(text.encode('utf-8'))
    lines.append(f'{gid}: game.tsv (inputs {inputs})')
    vd = g.table(delta.MANIFEST)
    if vd.is_file():
        t = vd.read_text()
        try: m = delta.parse_manifest(t)   # the leak check: keys and hashes only
        except ValueError as e: sys.exit(f'[RED] {gid}: {vd.name}: {e}')
        if (m['version'], m['game'], m['inputs']) == (chain, gid, inputs):
            (dst / f'vk_delta-{chain}.tsv').write_text(t, newline='\n')
            lines.append(f'{gid}: vk_delta-{chain}.tsv ({len(m["hashes"])} shaders, from {", ".join(m["from"]) or "none"})')
        else: lines.append(f'{gid}: {vd.name} skipped: version {m["version"]}, inputs {m["inputs"]}; this tree is {chain}, {inputs}')
    return lines


def main(argv):
    if not argv or argv[0].startswith('-'): sys.exit(__doc__)
    out = Path(argv[0])
    ids = argv[1:] or sorted(d.name for d in (ROOT / 'dm/games').iterdir() if re.fullmatch(r'04[0-9A-F]{14}', d.name) and (d / 'game.tsv').is_file())
    chain = vk_chain()
    out.mkdir(parents=True, exist_ok=True)
    for gid in ids:
        for line in publish(out, gid, chain): print(line)
    tmp = out / 'manifest.tsv.tmp'
    tmp.write_text(manifest(out), newline='\n')
    os.replace(tmp, out / 'manifest.tsv')
    if not (out / 'README.md').exists(): shutil.copyfile(ROOT / 'android/PROFILES.md', out / 'README.md')
    print(f'{out / "manifest.tsv"}: written (chain {chain})')


if __name__ == '__main__':
    main(sys.argv[1:])
