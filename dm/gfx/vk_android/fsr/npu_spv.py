#!/usr/bin/env python3
"""The SPIR-V header of the GPU passes around the NPU in agl's NDSR slot (vka_npu.c, DM_VK_NDSR=npu): ../vka_ndsr_npu_spv.h from fsr/ndsr_npu.comp, compiled with
glslc -O --target-env=vulkan1.1 and checked with spirv-val --target-env vulkan1.1. Needs glslc and spirv-val: on PATH, or the NDK's shader-tools (ANDROID_NDK_HOME, or
~/android-ndk-*). --check: write nothing, exit 1 when the header differs."""
import argparse
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from ndsr_spv import tool  # noqa: E402
from tsr_spv import words  # noqa: E402

OUT = os.path.join(HERE, '..', 'vka_ndsr_npu_spv.h')


def header(w):
    out = ['// SPIR-V of the GPU passes around the NPU in agl\'s NDSR slot (vka_npu.c, DM_VK_NDSR=npu): the input packed for the NPU and the output made from EASU and the',
           '// NPU\'s residual. Made from dm/gfx/vk_android/fsr/ndsr_npu.comp by dm/gfx/vk_android/fsr/npu_spv.py (the NDK\'s glslc), checked with spirv-val. Do not edit',
           '#pragma once', '#include <stdint.h>', 'static const uint32_t vka_ndsr_npu[] = {']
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
        text = header(words(glslc, val, os.path.join(HERE, 'ndsr_npu.comp'), [], tmp))
    old = open(OUT, encoding='utf-8').read() if os.path.exists(OUT) else ''
    if a.check:
        sys.exit(0 if old == text else 'vka_ndsr_npu_spv.h is stale: run dm/gfx/vk_android/fsr/npu_spv.py')
    if old != text:
        open(OUT, 'w', encoding='utf-8', newline='\n').write(text)
        print('wrote', os.path.normpath(OUT))


if __name__ == '__main__':
    main()
