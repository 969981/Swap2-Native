#!/usr/bin/env python3
"""The SPIR-V header of S2NFG's GPU passes (vka_s2nfg.c): ../vka_s2nfg_spv.h from fsr/s2nfg.comp (the alignment and the composition) and fsr/s2nfg_cap.comp (the
depth's capture), compiled with glslc -O --target-env=vulkan1.1 and checked with spirv-val --target-env vulkan1.1. Needs glslc and spirv-val: on PATH, or the NDK's
shader-tools (ANDROID_NDK_HOME, or ~/android-ndk-*). --check: write nothing, exit 1 when the header differs."""
import argparse
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from ndsr_spv import tool  # noqa: E402
from tsr_spv import words  # noqa: E402

OUT = os.path.join(HERE, '..', 'vka_s2nfg_spv.h')


def header(arrays):
    out = ['// SPIR-V of S2NFG\'s GPU passes (vka_s2nfg.c): the alignment and the composition (vka_s2nfg) and the depth\'s capture (vka_s2nfg_cap). Made from',
           '// dm/gfx/vk_android/fsr/s2nfg.comp and s2nfg_cap.comp by dm/gfx/vk_android/fsr/s2nfg_spv.py (the NDK\'s glslc), checked with spirv-val. Do not edit',
           '#pragma once', '#include <stdint.h>']
    for name, w in arrays:
        out.append(f'static const uint32_t {name}[] = {{')
        out += [','.join(f'0x{x:08x}' for x in w[i:i + 4]) + ',' for i in range(0, len(w), 4)]
        out.append('};')
    return '\n'.join(out) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    glslc, val = tool('glslc'), tool('spirv-val')
    if not glslc or not val:
        sys.exit('glslc and spirv-val are needed (PATH, ANDROID_NDK_HOME or ~/android-ndk-*)')
    with tempfile.TemporaryDirectory() as tmp:
        text = header([('vka_s2nfg', words(glslc, val, os.path.join(HERE, 's2nfg.comp'), [], tmp)),
                       ('vka_s2nfg_cap', words(glslc, val, os.path.join(HERE, 's2nfg_cap.comp'), [], tmp))])
    old = open(OUT, encoding='utf-8').read() if os.path.exists(OUT) else ''
    if a.check:
        sys.exit(0 if old == text else 'vka_s2nfg_spv.h is stale: run dm/gfx/vk_android/fsr/s2nfg_spv.py')
    if old != text:
        open(OUT, 'w', encoding='utf-8', newline='\n').write(text)
        print('wrote', os.path.normpath(OUT))


if __name__ == '__main__':
    main()
