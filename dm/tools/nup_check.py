#!/usr/bin/env python3
"""Checks a .nup game file against the signatures it carries (android/NUP.md "Checking a game file"): every file of every package is read, decompressed and
compared with the SHA-256 in its record. The phone runs it (Check game file, NupCheckService), so a player without a computer can tell a damaged copy from a
fault of the app; its report is what they send.

The report also gives each package's content fingerprint: the SHA-256 of one line per file, "<exefs|romfs>/<path>\\t<the file's SHA-256>", sorted by path.
It comes from the TOC alone and does not depend on how the .nup was packed (compression, order), so two copies with the same fingerprint hold the same files.
A copy that passes the check but has another fingerprint than a known good one is whole, but not the same game files (a modified or repacked one, or files
of another version). The report ends with each folder's own file count and fingerprint, so that two reports, compared line by line, show where they differ.

Usage: nup_check.py <file>.nup [--fd N] [--report PATH] [--cancel PATH] [--note TEXT] [--threads N]
  --fd      read the file through descriptor N (a .nup picked with the phone's file picker: DM_NUP_FD)
  --report  also write the report to PATH (it always goes to stdout)
  --cancel  stop once PATH exists
  --note    a line for the report (the app's version and the phone)
Progress is printed as `progress <done bytes> <total bytes> verify`. Exit: 0 every file matches, 2 damaged files, 1 the file cannot be opened, 130 stopped."""
import argparse, hashlib, os, sys, threading, time

import nup

OK, FAILED, DAMAGED, STOPPED = 0, 1, 2, 130
CHUNK = 4 << 20
LISTED = 40   # damaged files named in the report; the rest are counted


class Stop(Exception): pass


def package_files(n, p):
    """([(path in the package, node)] of a package's files, sorted by path; the paths of its folders)"""
    out, dirs, stack = [], [], [('', ('pkg', p.index))]
    while stack:
        rel, d = stack.pop()
        for name, k in n.children(d):
            path = f'{rel}/{name}' if rel else name
            if n.is_dir(k): stack.append((path, k)); dirs.append(path)
            else: out.append((path, k))
    out.sort(key=lambda c: os.fsencode(c[0]))
    return out, dirs


def fingerprint(n, files):
    """The content fingerprint of a package's files (the module's docstring)"""
    h = hashlib.sha256()
    for path, k in files: h.update(os.fsencode(path) + b'\t' + n.record(k)[3].hex().encode() + b'\n')
    return h.hexdigest()


def folder_lines(n, files, dirs):
    """A line a folder of a package: how many files are in it (not below it) and the fingerprint of their names and contents"""
    inside = {d: [] for d in dirs}
    for path, k in files:
        folder, _, name = path.rpartition('/')
        inside.setdefault(folder, []).append((name, k))
    return [f'  {fingerprint(n, inside[d])[:16]} {len(inside[d]):6} {d or "."}' for d in sorted(inside, key=os.fsencode)]


def digest(n, k, stop, add):
    """The SHA-256 of file node k's content as it reads now; add(bytes) counts what was read"""
    h = hashlib.sha256()
    with n.open(k) as f:
        while True:
            if stop.is_set(): raise Stop
            b = f.read(CHUNK)
            if not b: return h.digest()
            h.update(b); add(len(b))


def size_text(v):
    return f'{v / 1e9:.2f} GB' if v >= 1e9 else f'{v / 1e6:.1f} MB'


class Report:
    def __init__(self, path):
        self.path, self.lines = path, []

    def __call__(self, line=''):
        self.lines.append(line); print(line, flush=True)

    def save(self):
        if not self.path: return
        with open(self.path, 'w', encoding='utf-8', errors='backslashreplace', newline='\n') as f: f.write('\n'.join(self.lines) + '\n')


def check(a, say):
    say('Swap2-Native game file check')
    say(time.strftime('date: %Y-%m-%d %H:%M:%S'))
    if a.note: say(f'app: {a.note}')
    say(f'file: {os.path.basename(a.nup)}')
    try: n = nup.open_nup(a.nup)
    except (nup.Error, OSError) as e:
        say(); say(f'[RED] the file cannot be opened: {e}')
        say('RESULT: DAMAGED OR NOT READABLE - its index does not read. Copy the file again, or get a new copy.')
        return FAILED
    say(f'size: {n.size} bytes ({size_text(n.size)})')
    say('packages:')
    owners, folders, work = [], [], {}   # work: (offset, stored, codec, size) -> a node of that content: equal files share one extent and are read once
    for p in n.packages:
        files, dirs = package_files(n, p)
        compressed = sum(n.record(k)[4] == nup.ZSTD for _, k in files)
        total = sum(n.record(k)[0] for _, k in files)
        say(f'  {p.selector or nup.KINDS[p.kind]}  {p.title_id:016X} v{p.version}: {len(files)} files ({compressed} compressed), {size_text(total)}')
        for sub in ('exefs', 'romfs'):
            part = [f for f in files if f[0].startswith(sub + '/')]
            if not part: continue
            below = sum(d.startswith(sub + '/') for d in dirs)
            say(f'    {sub}: {len(part)} files ({sum(n.record(k)[4] == nup.ZSTD for _, k in part)} compressed), {below} folders, '
                f'{len(part) + below + 1} entries')   # entries: as the run log counts a package's tree ("fs NUP ...: N entries")
        say(f'    content {fingerprint(n, files)}')
        folders += [f'folders of {p.selector or nup.KINDS[p.kind]} (content, files, folder):'] + folder_lines(n, files, dirs)
        for path, k in files:
            size, off, stored, _, codec = n.record(k)
            key = (off, stored, codec, size)
            work.setdefault(key, k)
            owners.append((f'{p.selector or nup.KINDS[p.kind]}/{path}', k, key))
    total = sum(key[3] for key in work)
    say(f'checking {len(owners)} files, {size_text(total)}...')

    stop, lock, done, broke = threading.Event(), threading.Lock(), [0], []
    def add(v):
        with lock: done[0] += v
    got = {}   # key -> the digest read, or the reason it could not be read
    began = time.monotonic()
    todo = iter(sorted(work.items()))   # in the file's order: a storage reads it best from front to back
    def run():
        try:
            while not stop.is_set():
                with lock: item = next(todo, None)
                if item is None: return
                try: got[item[0]] = digest(n, item[1], stop, add)
                except Stop: return
                except Exception as e: got[item[0]] = f'cannot be read: {e}'   # a bad zstd frame, a read error of the storage
        except BaseException as e: broke.append(e); stop.set()
    threads = [threading.Thread(target=run, daemon=True) for _ in range(a.threads or min(4, os.cpu_count() or 1))]
    try:
        for t in threads: t.start()
        while any(t.is_alive() for t in threads):
            next((t for t in threads if t.is_alive()), threads[0]).join(0.5)
            print(f'progress {min(done[0], total)} {total} verify', flush=True)
            if a.cancel and os.path.exists(a.cancel): raise Stop
        if broke: raise broke[0]
        print(f'progress {min(done[0], total)} {total} verify', flush=True)   # the last count: a small file is read before the loop above prints one
    except (Stop, KeyboardInterrupt):
        say(); say('RESULT: STOPPED - the check did not finish.')
        return STOPPED
    finally:
        stop.set()
        for t in threads:
            if t.ident is not None: t.join()

    bad = []
    for path, k, key in owners:
        v = got[key]
        if isinstance(v, str): bad.append((path, v))
        elif v != n.record(k)[3]: bad.append((path, 'content does not match its SHA-256'))
    say(f'checked {len(owners)} files in {time.monotonic() - began:.0f} s')
    say()
    if not bad:
        say('RESULT: OK - every file matches the signature stored in the package.')
    else:
        for path, why in bad[:LISTED]: say(f'[RED] {path}: {why}')
        if len(bad) > LISTED: say(f'[RED] ... and {len(bad) - LISTED} more')
        say(f'RESULT: DAMAGED - {len(bad)} of {len(owners)} files are damaged. Copy the file again, or get a new copy.')
    say()
    for line in folders: say(line)
    return DAMAGED if bad else OK


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('nup'); ap.add_argument('--fd', type=int); ap.add_argument('--report'); ap.add_argument('--cancel'); ap.add_argument('--note')
    ap.add_argument('--threads', type=int)
    a = ap.parse_args(argv)
    before = os.environ.get('DM_NUP_FD')
    if a.fd is not None: os.environ['DM_NUP_FD'] = f'{a.fd}:{os.path.abspath(a.nup)}'
    say = Report(a.report)
    try: code = check(a, say)
    except Exception as e:
        say(f'[RED] the check failed: {type(e).__name__}: {e}'); say('RESULT: NOT CHECKED')
        code = FAILED
    finally:
        if a.fd is not None:
            if before is None: os.environ.pop('DM_NUP_FD', None)
            else: os.environ['DM_NUP_FD'] = before
    say.save()
    return code


if __name__ == '__main__':
    sys.exit(main())
