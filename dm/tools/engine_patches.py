# The rewriter's engine-wide function patches: fixes of middleware code (Unity, Unreal, ...) that hold for every game shipping that engine code, matched by function
# (dm/tools/nso_match.py) in every game's module of the named kind, whatever the profile and with no build ID. dm/tools/patch_nso.py applies them as it does
# sdk_patches.py's MATCH_CUTS: to a module whose build has no CUTS, with a plain line (no red) where nothing matches, as most games ship other engines. A game's own
# patches.py holds what only that game needs; sdk_patches.py holds Nintendo's SDK. Each rule names the engine versions it was checked on.

from nso_match import MatchError, _relative, _signed


_unity_fmod_double_start = 'Unity 6000.0 FMOD OutputAudioStream::init: drop duplicate OutputPolled::start'


def _is_x0_reg_setup(w):
    """True for `mov x0, xR` or `add/sub x0, xR, #imm` with a non-SP source register."""
    if (w & 0xffe0ffff) == 0xaa0003e0:
        return ((w >> 16) & 31) != 31
    if (w & 0xff80001f) in (0x91000000, 0xd1000000):
        return ((w >> 5) & 31) != 31
    return False


def _locate_unity_fmod_output_stream_double_start(module):
    """Locate Unity 6000.0's FMOD Switch 2 OutputAudioStream::init premature start sequence.

    Unity 6000.0's built-in FMOD Switch 2 backend calls GetOutputStreamState / StartOutputStream /
    OutputPolled::start inside OutputAudioStream::init() even though FMOD::SystemI::init() calls
    OutputAudioStream::startCallback() (which runs the same sequence) right afterward. That spawns
    two 'FMOD mixer thread's on the same OutputPolled object and shared mix buffer; Horizon masks
    the race by pinning both equal-priority threads to core 1, whereas concurrent Darwin pthreads
    race in OutputPolled::mixThread and drop ~50% of 1024-frame blocks in WriteOutputStream.
    Unity 6000.3 (Harvest Moon: Echoes of Teradea 6000.3.7f1) fixed this upstream by removing the
    7-instruction premature start block from OutputAudioStream::init().
    """
    open_sym = '_ZN2nn5audio16OpenOutputStreamEPNS0_16OutputStreamTypeEPvmRKNS0_15AudioDeviceNameERKNS0_12StreamFormatEi'
    state_sym = '_ZN2nn5audio20GetOutputStreamStateEPKNS0_16OutputStreamTypeE'
    start_sym = '_ZN2nn5audio17StartOutputStreamEPNS0_16OutputStreamTypeE'

    imports = set(module._import_slots().values())
    if not {open_sym, state_sym, start_sym}.issubset(imports):
        raise MatchError('not a polling OutputStream binary')

    start_callers = module.callers(start_sym)
    if len(start_callers) < 2:
        raise MatchError(f'expected at least 2 StartOutputStream callers, found {len(start_callers)}')

    ws = module.text
    plt_cache = {}

    def plt_name(target):
        if target not in plt_cache:
            plt_cache[target] = module._plt_import(target)
        return plt_cache[target]

    init_candidates = []
    cb_targets = set()

    for fn_start, start_offs in start_callers.items():
        fn_end = module.functions[fn_start]
        fn_size = fn_end - fn_start
        fn_i0 = fn_start // 4
        fn_n = fn_size // 4

        open_offs = []
        for idx in range(fn_n):
            w = ws[fn_i0 + idx]
            if (w & 0xfc000000) == 0x94000000:
                target = fn_start + idx * 4 + _signed(w & 0x3ffffff, 26) * 4
                if plt_name(target) == open_sym:
                    open_offs.append(idx * 4)

        for start_off in start_offs:
            if start_off < 16:
                continue
            k = start_off // 4
            w_state = ws[fn_i0 + k - 4]
            if (w_state & 0xfc000000) != 0x94000000:
                continue
            state_addr = fn_start + start_off - 16
            if plt_name(state_addr + _signed(w_state & 0x3ffffff, 26) * 4) != state_sym:
                continue
            if ws[fn_i0 + k - 3] != 0x7100041f:  # cmp w0, #1 (Stopped)
                continue
            if ws[fn_i0 + k - 2] != 0x54000061:  # b.ne +0xc
                continue
            if not _is_x0_reg_setup(ws[fn_i0 + k - 1]):
                continue

            if any(o < start_off - 16 for o in open_offs):
                if start_off + 12 >= fn_size:
                    continue
                if not _is_x0_reg_setup(ws[fn_i0 + k + 1]):
                    continue
                w_poll = ws[fn_i0 + k + 2]
                if (w_poll & 0xfc000000) != 0x94000000:
                    continue
                poll_addr = fn_start + start_off + 8
                poll_target = poll_addr + _signed(w_poll & 0x3ffffff, 26) * 4
                if poll_target not in module.functions or plt_name(poll_target) is not None:
                    continue
                if ws[fn_i0 + k + 3] != 0x2a1f03e0:  # mov w0, wzr (FMOD_OK)
                    continue
                # Reject if any branch outside [state_addr, poll_addr] targets the interior of the 7-word cut.
                interior = range(state_addr + 4, poll_addr + 4, 4)
                has_external_entry = False
                for idx in range(fn_n):
                    addr = fn_start + idx * 4
                    if state_addr <= addr <= poll_addr:
                        continue
                    rel = _relative(ws[fn_i0 + idx])
                    if rel is not None and (addr + rel[1]) in interior:
                        has_external_entry = True
                        break
                if has_external_entry:
                    continue
                init_candidates.append((fn_start, start_off - 16, poll_target))
            elif not open_offs:
                for step in range(1, min(13, fn_n - k)):
                    w = ws[fn_i0 + k + step]
                    if (w & 0x7c000000) == 0x14000000:  # b or bl
                        cb_target = fn_start + (k + step) * 4 + _signed(w & 0x3ffffff, 26) * 4
                        if cb_target in module.functions and plt_name(cb_target) is None:
                            cb_targets.add(cb_target)
                        break
                    if _relative(w) is not None or w in (0xd65f03c0, 0xd65f0bff, 0xd65f0fff) or (w & 0xfffffc1f) in (0xd61f0000, 0xd63f0000):
                        break

    matched = [(fn_start, state_off) for fn_start, state_off, poll_target in init_candidates if poll_target in cb_targets]
    if len(matched) != 1:
        raise MatchError(f'expected 1 Unity 6000.0 FMOD OutputAudioStream::init double start, found {len(matched)}')

    fn_start, state_off = matched[0]
    cut_addr = fn_start + state_off
    # Split at +20 (where the internal `b.ne +0xc` lands) so neither cut has an interior branch target.
    orig_stream = bytes(module.image[cut_addr:cut_addr + 20]).hex()
    orig_poll = bytes(module.image[cut_addr + 20:cut_addr + 28]).hex()
    return fn_start, [
        (state_off, orig_stream, '1f2003d5' * 5, _unity_fmod_double_start),
        (state_off + 20, orig_poll, '1f2003d5' * 2, _unity_fmod_double_start),
    ]


MATCH_CUTS = {'main': [
    # Unity 6000.0's Switch 2 FMOD backend (OutputAudioStream::init) calls GetOutputStreamState / StartOutputStream / OutputPolled::start before returning, and
    # FMOD::SystemI::init then calls OutputAudioStream::startCallback() which calls OutputPolled::start() a second time on the same OutputPolled object. Both
    # 'FMOD mixer thread's are pinned to Horizon core 1 at priority 30, so Horizon serializes them; on Darwin pthreads they race in OutputPolled::mixThread,
    # sharing one mix buffer and dropping ~50% of 1024-frame blocks in WriteOutputStream (constant 46.875 Hz static with 0 underruns; GitHub issue #4617).
    # NOPping those 7 instructions in OutputAudioStream::init matches Unity 6000.3.7f1's upstream fix (Harvest Moon: Echoes of Teradea).
    # Checked: Dave the Diver Switch 2 v1.0.5.1111 (Unity 6000.0.52f1, main+0x1e1a4ec) and Overcooked 2 Switch 2 1.0.19 (Unity 6000.0.46f1, main+0x234502c);
    # Harvest Moon: Echoes of Teradea 1.1.0 (Unity 6000.3.7f1) has no premature start in init and is cleanly skipped.
    {'name': _unity_fmod_double_start, 'locate': _locate_unity_fmod_output_stream_double_start},

    # Unity 2018's ThreadedStreamBuffer, the ring buffer every Unity worker thread is fed through (UnityGfxDeviceWorker, BatchDeleteObjects, ...), wakes a sleeping side with a Dekker
    # handshake on two words. The reader that finds nothing to read sets its "reader sleeping" flag (+0x118) with a store-release and loads the write position (+0x80) again before
    # sleeping on its semaphore; a writer stores the write position with a store-release and then checks that flag. The mirror pair: a writer short of space sets "writer sleeping"
    # (+0xd8) and loads the read position (+0x40) again, and the reader stores the read position and checks that flag. The second access of each side is a plain ldr, and AArch64
    # lets a plain load complete before an earlier store-release is visible (store → load order needs a load-acquire or a barrier), so both sides can read the old value and neither
    # wakes the other. The Switch's Cortex-A57 did not show it; on Apple cores it happened within seconds in 3 of 5 Mac runs of FINAL FANTASY CRYSTAL CHRONICLES Remastered Edition:
    # the main thread posts a command to UnityGfxDeviceWorker and waits on that command's semaphore while the worker sleeps on its own with the command in the buffer, every other
    # thread then waits on the main thread and the game never presents a frame. Each of those plain loads becomes a load-acquire (ldar), which a store-release before it orders after
    # the store: 14 of 14 runs booted and kept presenting (the game's note). The cause is in the engine's code, which the rewriter changes deliberately.
    # Checked 2026-11-09: FINAL FANTASY CRYSTAL CHRONICLES Remastered Edition 1.0.3 (Unity 2018.4.2f1, the registered cuts until then; rewritten byte-identical) and 1.0.0 (the
    # same eight sites 0x25380 earlier, which no cut covered), and Raging Loop 1.0.0 (Unity 2018.3.10f1): the same four functions, instruction for instruction; the fourth calls a log
    # helper of another body in the other two builds, hence its three fingerprints.
    # Checked 2026-11-20: Untitled Goose Game 1.1.2 (Unity 2018.4.1f1): the first three functions match at main+0x182ed20, +0x182f310 and +0x182f650. The fourth
    # (main+0x182fa50) calls a different log helper and keeps the stlr w25 to +0xd8 and the ldr of +0x40 at +0x168. Unity 2017.4 (Cuphead, AI: THE SOMNIUM FILES) has other code there, not reviewed.
    {'name': 'Unity 2018 ThreadedStreamBuffer: load-acquires after its store-releases', 'functions': [
        # the reader going to sleep (FINAL FANTASY CRYSTAL CHRONICLES 1.0.3 main+0x1e67930)
        {'size': 528, 'fingerprints': ['6b48e9a19281a61d041d534127efd9514bcfd37c971463d342ed1ffe3bde0630'], 'cuts': [
            (0x120, '080140b9', '08fddf88', 'stream reader going to sleep: ldr w8,[x8] → ldar (write position after the store-release of "reader sleeping")')]},
        # the reader (main+0x1e67f20)
        {'size': 824, 'fingerprints': ['ee4b0475ad2c62eb78283eaac6b27c094b08fe8542f906fe02ad25c68944204b'], 'cuts': [
            (0x13c, '080140b9', '08fddf88', 'stream reader: ldr w8,[x8] → ldar ("writer sleeping" after the store-release of the read position)'),
            (0x234, '080140b9', '08fddf88', 'stream reader: ldr w8,[x8] → ldar ("writer sleeping" after the store-release of the read position)'),
            (0x2b8, '080140b9', '08fddf88', 'stream reader: ldr w8,[x8] → ldar ("writer sleeping" after the store-release of the read position)')]},
        # the writer (main+0x1e68260)
        {'size': 828, 'fingerprints': ['e2c1c6cb95191a9a2a7694e03f0f6304a9b54058d92795c5a25b3e56d7da0a2e'], 'cuts': [
            (0x148, '080140b9', '08fddf88', 'stream writer: ldr w8,[x8] → ldar ("reader sleeping" after the store-release of the write position)'),
            (0x238, '080140b9', '08fddf88', 'stream writer: ldr w8,[x8] → ldar ("reader sleeping" after the store-release of the write position)'),
            (0x2bc, '080140b9', '08fddf88', 'stream writer: ldr w8,[x8] → ldar ("reader sleeping" after the store-release of the write position)')]},
        # the writer going to sleep (main+0x1e68660; Raging Loop's and FINAL FANTASY CRYSTAL CHRONICLES 1.0.0's call a log helper of another body)
        {'size': 576, 'fingerprints': ['aa8a3dc16b30ea6c510161b632162019a41a95b81a71ccf909d439a08691b1b6', '57a283d159be07dc3178d4158ddecd7c4ebb34e6631a7965111c38c02724b2f2',
                                     'eb41f41ceeffc7e1428740e81625bc7b8aa12aa6823cf1fd4152e50e752e2d4f',
                                     '1ef244e58a3747e8662a00de83267f6eb3add6bdc8bb0f93639f08eada3e74bb'], 'cuts': [
            (0x168, '290140b9', '29fddf88', 'stream writer going to sleep: ldr w9,[x9] → ldar (read position after the store-release of "writer sleeping")')]},
    ]},
]}
