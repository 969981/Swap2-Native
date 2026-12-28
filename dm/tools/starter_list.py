#!/usr/bin/env python3
"""The starter list of a game (the profile's shader_first.tsv): the shaders a quick preparation makes before the first start (docs/reference/shaders.md "Shaders made while the game runs").

    DM_GAME=<title ID> python3 dm/tools/starter_list.py <req listing> [<req listing> ...] [--write]

A listing is what one run asked for: the keys of the layer's req/ folder in the order they were asked, one <key> or <key>.ctl a line (adb shell "cd <pack>/shaders/layer/req; ls -tr *.ctl").
The list grows and is never reordered: the keys it has stay first, then the ones each listing adds, in the order that run asked. Keys the game's shader_map.tsv lacks are left out
and counted: a preparation could not read them from the game's files. Without --write it only prints the counts.

Record the runs where a player goes first (the title, the first scene, the first open field): a scene whose lighting or tone mapping shader is missing is drawn black, and stays so
until the layer has made everything asked before it."""
import argparse
import os
import re
import sys
from pathlib import Path

GAMES = Path(__file__).resolve().parents[1] / 'games'
SHORT = {'vertex': 'vs', 'hull': 'hs', 'domain': 'ds', 'geometry': 'gs', 'pixel': 'ps', 'compute': 'cs', 'task': 'ts', 'mesh': 'ms'}


def rows(path):
    return [l.split('\t') for l in path.read_text().splitlines() if l and l[0] != '#']


def asked(text):
    """The keys of a listing, in its order"""
    return [m.group(1) for l in text.splitlines() if (m := re.fullmatch(r'([0-9a-f]{16})(\.ctl)?', l.strip()))]


def grow(have, listings, stages):
    """([(key, stage)], keys not in the map): the list's rows, then the new keys of each listing. stages: {key: stage} of the game's map"""
    out, seen, lost = list(have), {k for k, _ in have}, set()
    for keys in listings:
        for k in keys:
            if k in seen: continue
            if k not in stages: lost.add(k); continue
            seen.add(k); out.append((k, stages[k]))
    return out, lost


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('listings', nargs='+', type=Path)
    ap.add_argument('--write', action='store_true')
    a = ap.parse_args(argv)
    game = os.environ.get('DM_GAME') or sys.exit('set DM_GAME to the title ID')
    f = GAMES / game / 'shader_first.tsv'
    stages = {c[3]: SHORT.get(c[2], c[2]) for c in rows(GAMES / game / 'shader_map.tsv') if len(c) > 4}
    have = [(c[0], c[1]) for c in rows(f)] if f.is_file() else []
    out, lost = grow(have, [asked(p.read_text()) for p in a.listings], stages)
    print(f'{game}: {len(have)} starters, {len(out) - len(have)} added, {len(lost)} asked-for keys not in shader_map.tsv')
    if a.write:
        f.write_text(f'# starter set: the shaders a first start with no shader library asks for first, in that order ({len(out)} keys; {len(lost)} asked-for keys of the last update are not in shader_map.tsv)\n'
                     '# key\tstage; made by dm/tools/starter_list.py, read by dm/gfx/tools/shader_seed.py\n' + ''.join(f'{k}\t{s}\n' for k, s in out))


if __name__ == '__main__': main()
