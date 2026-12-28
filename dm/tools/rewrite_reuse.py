"""The rewrite step keeps a module whose rewrite would come out the same although its key moved (scripts/pack_android.py rewrite; ported from peanuts-native's
dm/peanuts/reuse/rewrite_reuse.py, e1fb97dd, MIT, without its copies in the app's storage).

A module's key (pack_android.py rewrite_key) covers the rewriter's files, the module, the profile's whole patches.py and every build / fps_decouple row of its game.tsv.
A profile that gains a game version adds a build row (and often cuts for the new main), so the key of every module moves, and Prepare rewrote sdk and subsdk* again
although their build IDs, and so their rewrites, had not changed. Of the profile, patch_nso.py reads only what is keyed by the module's build ID:
  - the patch tables at that build ID (CUTS, OBS, FRAME_STEP, STUBS, CAPABILITIES, NATIVE_UE_MALLOC), merged from every patch file it loads (sdk_patches.py, engine_patches.py, each
    profile's patches.py, DM_GAMES_DIR's): a file whose tables name the build ID, or whose text holds it, counts whole;
  - the selected profile's MATCH_STUBS of the module's name, for any build (a patch file in a folder named as the profile that has rules for it counts whole);
  - for a build no patch file registers (no CUTS): the selected profile's MATCH_CUTS (a patch file in a folder named as the profile that has rules for the module's
    name counts whole), engine_patches.py's MATCH_CUTS of the module's name (the file counts whole; sdk_patches.py is a rewriter file of the key), and the build rows of the module's name (patch_nso.py own and known: the builds they name, and each other build's display version and cut
    count);
  - for main, the fps_decouple rows (sead's frame-rate gate).
These, with the rewriter's files (REWRITER, each mix with an equivalent earlier file as rewrite_keys takes them), the module's bytes and name, the target and this
file (RULES: a record that other rules wrote is not trusted), are the module's part (parts()). When a module is rewritten, or kept with its current key, its part,
its key and the SHA-256 of each of its files in the pack (<module>.*: patched.bin and its tables) go into <pack>/<module>.reuse.tsv (record). A later rewrite whose
key differs keeps the module when the pack's key is the recorded one, its part is the recorded one and every file is the recorded file (keep): it writes the
current key and rewrites nothing. Anything else (no record, another part or file, a module with exefs mods, a build ID that cannot be read) rewrites the module as
before. DM_REWRITE_REUSE=0 turns it off. Python and the phone's packer only: the launcher (RewriteKey) still asks for Prepare, which then takes seconds.
"""
import glob
import hashlib
import importlib.util
import os
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
FORMAT = 'rewrite-part 1'
RULES = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()[:32]
TABLES = ('CUTS', 'OBS', 'FRAME_STEP', 'STUBS', 'CAPABILITIES', 'NATIVE_UE_MALLOC')
RECORD = '.reuse.tsv'   # <module>.reuse.tsv in the pack
_LOADED = {}


def on():
    return os.environ.get('DM_REWRITE_REUSE', '1') != '0'


def build_id(b):
    """A module's build ID as patch_nso.py keys it (the first 16 bytes at 0x40 of an NSO or an NRO, hex), else None"""
    return b[0x40:0x50].hex() if len(b) >= 0x60 and (b[:4] == b'NSO0' or b[0x10:0x14] == b'NRO0') else None


def patch_files(repo=REPO):
    """The patch files patch_nso.py loads (its PATCH_FILES): sdk_patches.py, engine_patches.py, every profile's patches.py, then DM_GAMES_DIR's; one a real path"""
    tools = Path(repo) / 'dm/tools'
    out = [str(tools / 'sdk_patches.py')] + [str(tools / 'engine_patches.py')] * (tools / 'engine_patches.py').is_file() + sorted(glob.glob(os.path.join(str(tools), '../games/*/patches.py')))
    out += [p for d in os.environ.get('DM_GAMES_DIR', '').split(os.pathsep) if d for p in sorted(glob.glob(os.path.join(glob.escape(d), '*', 'patches.py')))]
    seen, uniq = set(), []
    for p in out:
        r = os.path.realpath(p)
        if r not in seen: seen.add(r); uniq.append(Path(p))
    return uniq


def tables(path, b, repo=REPO):
    """{table: {build ID: value}} and 'MATCH_CUTS' of one patch file of bytes b, run as patch_nso.py load_patches runs it (once per content)"""
    key = (os.path.realpath(path), hashlib.sha256(b).hexdigest())
    if key not in _LOADED:
        import sys
        if str(Path(repo) / 'dm/tools') not in sys.path: sys.path.insert(0, str(Path(repo) / 'dm/tools'))   # patch files import the rewriter's encoders (nso_asm)
        spec = importlib.util.spec_from_file_location(f'reuse_patches_{len(_LOADED)}', path)
        assert spec is not None and spec.loader is not None
        m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
        _LOADED[key] = {k: getattr(m, k, {}) or {} for k in TABLES + ('MATCH_CUTS', 'MATCH_STUBS')}
    return _LOADED[key]


def profile_rows(gid, key, repo=REPO):
    """game.tsv's rows of key as patch_nso.py reads them (the repository profile named by DM_GAME: dm/games/<gid>/game.tsv, each cell stripped), [] without the file"""
    try:
        with open(Path(repo) / 'dm/games' / gid / 'game.tsv', encoding='utf-8') as f: rows = f.read().splitlines()
    except OSError: return []
    return [c for c in ([x.strip() for x in r.split('\t')] for r in rows) if c[0] == key]


def parts(name, data, gid, variants, repo=REPO):
    """The module's part for each mix of rewriter files in variants ([[(file, bytes), ...], ...], the current first, pack_android.py rewriter_variants) → [hex digest],
    or None when it cannot be told (no build ID, a patch file that does not load: patch_nso.py would stop)"""
    bid = build_id(data)
    if bid is None: return None
    registered, touching, cuts = False, {}, {}
    try:
        for p in patch_files(repo):
            b = p.read_bytes(); t = tables(p, b, repo)
            for k, v in t['CUTS'].items(): cuts.setdefault(k, len(v))
            if bid in t['CUTS']: registered = True
            if any(bid in t[k] for k in TABLES) or bid.encode() in b: touching[os.path.realpath(p)] = (p, b)
    except Exception: return None
    for p in patch_files(repo):
        b = p.read_bytes(); t = tables(p, b, repo)
        if not registered and p.parent.name == gid and t['MATCH_CUTS'].get(name): touching[os.path.realpath(p)] = (p, b)   # the selected profile's MATCH_CUTS (a patch file in a folder of the profile's name)
        if not registered and p.name == 'engine_patches.py' and t['MATCH_CUTS'].get(name): touching[os.path.realpath(p)] = (p, b)   # engine-wide rules
        if p.parent.name == gid and t['MATCH_STUBS'].get(name): touching[os.path.realpath(p)] = (p, b)   # the selected profile's MATCH_STUBS
    tail = hashlib.sha256()
    tail.update(b'target\0android\0module\0' + name.encode() + b'\0' + hashlib.sha256(data).digest())
    for p, b in sorted(touching.values(), key=lambda pb: (pb[0].parent.name, pb[0].name)):   # by folder and file, not by path: the tools' folder moves with an app update
        tail.update(b'patches\0' + f'{p.parent.name}/{p.name}'.encode() + b'\0' + hashlib.sha256(b).digest())
    tail.update(b'registered\0' + (b'1' if registered else b'0') + b'\0')
    if not registered:   # patch_nso.py own and known (<module>.match.tsv): the builds of this module the rows name, and each other one's display version and cut count
        own, known = set(), []
        for c in profile_rows(gid, 'build', repo):
            if len(c) <= 3: continue
            r = dict(x.split('=', 1) for x in c[3:] if '=' in x).get(name)
            if r: own.add(r)
            if r and r != bid and cuts.get(r): known.append(f'{r}\t{c[2]}\t{cuts[r]}')
        tail.update(b'own\0' + ','.join(sorted(own)).encode() + b'\0known\0' + '\n'.join(known).encode() + b'\0')
    if name == 'main': tail.update(b'fps_decouple\0' + repr([c[1:] for c in profile_rows(gid, 'fps_decouple', repo)]).encode() + b'\0')
    tail = tail.digest()
    out = []
    for v in variants:
        h = hashlib.sha256(FORMAT.encode() + b'\0' + RULES.encode() + b'\0')
        for f, b in v: h.update(f.encode() + b'\0' + hashlib.sha256(b).digest())
        h.update(tail); out.append(h.hexdigest())
    return out


def _sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()


def _files(name, out):
    """The module's own files in the pack (<module>.* as patch_nso.py names them), less its key, its record and anything left part way (.tmp)"""
    skip = {f'{name}.android.key', name + RECORD}
    return sorted(f.name for f in Path(out).iterdir() if f.is_file() and f.name.startswith(name + '.') and f.name not in skip and not f.name.endswith('.tmp'))


def _read(rp):
    """A record → ({field: value}, {file: SHA-256}); ({}, {}) when it cannot be read"""
    try: lines = rp.read_text(encoding='utf-8').splitlines()
    except (OSError, UnicodeDecodeError): return {}, {}
    rec, files = {}, {}
    for line in lines:
        c = line.split('\t')
        if c[0] == 'file' and len(c) == 3: files[c[1]] = c[2]
        elif len(c) == 2: rec[c[0]] = c[1]
    return rec, files


def record(name, data, out, gid, variants, repo=REPO):
    """After a rewrite, or a module kept with its current key: what it was made from and its files, for a later rewrite's keep. Best effort: a record that cannot be
    written leaves none (the next key change rewrites the module)"""
    if not on(): return
    out = Path(out); rp = out / (name + RECORD); kf = out / f'{name}.android.key'
    try:
        if not kf.is_file() or not (out / f'{name}.patched.bin').is_file(): return
        pt = parts(name, data, gid, variants, repo)
        if pt is None: rp.unlink(missing_ok=True); return
        key = kf.read_text(encoding='utf-8').strip()
        rec, files = _read(rp)
        names = _files(name, out)
        if (rec.get('format') == FORMAT and rec.get('key') == key and rec.get('part') == pt[0] and sorted(files) == names
                and all((out / f).stat().st_size == int(rec.get(f'size:{f}', -1)) for f in names)):
            return   # this state is recorded already (keep checks every file's SHA-256)
        sums = {f: _sha(out / f) for f in names}
        text = f'format\t{FORMAT}\nkey\t{key}\npart\t{pt[0]}\n' + ''.join(f'size:{f}\t{(out / f).stat().st_size}\n' for f in names) + ''.join(f'file\t{f}\t{h}\n' for f, h in sums.items())
        tmp = out / (name + RECORD + '.tmp')
        with open(tmp, 'w', encoding='utf-8', newline='\n') as fh: fh.write(text)
        os.replace(tmp, rp)
    except Exception as e:   # a record is an optimization only
        print(f'  {name}: no record of its rewrite ({e}): a later key change rewrites it', flush=True)


def keep(name, data, out, gid, key, variants, repo=REPO):
    """True when the pack's module, whose key file is not the current key, is the rewrite the current inputs make (its record: the pack's key, a part of now, every
    file): the current key is written (by rename) and the record brought up to it. Else False"""
    if not on(): return False
    out = Path(out); rp = out / (name + RECORD); kf = out / f'{name}.android.key'
    try:
        if not rp.is_file() or not kf.is_file() or not (out / f'{name}.patched.bin').is_file(): return False
        rec, files = _read(rp)
        if rec.get('format') != FORMAT or rec.get('key') != kf.read_text(encoding='utf-8').strip(): return False
        pt = parts(name, data, gid, variants, repo)
        if pt is None or rec.get('part') not in pt: return False
        if sorted(files) != _files(name, out) or any(_sha(out / f) != h for f, h in files.items()): return False
    except Exception: return False
    tmp = out / f'{name}.android.key.tmp'
    with open(tmp, 'w', encoding='utf-8', newline='\n') as fh: fh.write(key + '\n')
    os.replace(tmp, kf)
    record(name, data, out, gid, variants, repo)
    print(f'  {name}: kept, its build and its part of the profile are unchanged (the key moved with other builds\' rows or patches)', flush=True)
    return True
