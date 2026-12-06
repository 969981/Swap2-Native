#!/usr/bin/env python3
"""Trains the NPU path's network (vka_npu.c, DM_VK_NDSR=npu) to give what agl's NDSR network gives, from the training pairs DM_VK_NDSR_DUMP writes (vka_ndsr.c
"Training pairs"), and writes its weights for DM_VK_NDSR_NPU_WEIGHTS.

The model, as the phone runs it, everything in the sqrt domain agl's light upscaler works in (its input holds sqrt(colour), its output the colour):
  NPU: x (the input, RGBA in 1/255 steps) -> a stack of 3x3 convolutions (ReLU between) at the input's size -> 16 channels: for each of 4 colour channels c, the
       residual of a 2x2 sub-pixel grid (channel c*4 + i*2 + j is sub-pixel row i, column j: PyTorch's pixel_shuffle), quantized as uint8 (q - 128) / 255
  GPU (fsr/ndsr_npu.comp PASS 2): bicubic of x to the output size (PyTorch's: A = -0.75, half-pixel centres, edges clamped) plus the residual on the 2x grid,
       bilinearly sampled at the output pixel; squared into the output
The loss: L1 against sqrt(agl's output). After training, each layer's activations are measured over the pairs for their INT8 scale (a ReLU's output: 0 .. its
99.99th percentile), and the residual's range is clamped to what its uint8 holds (-128/255 .. 127/255) during training already.

The weights file (little-endian): "NDSW", uint32 version 1, uint32 layers; per layer: uint32 k, cin, cout, relu; float the output's scale (the INT8 step; the
last layer's is 1/255, offset -128); float weights[k][k][cin][cout] (QNN's HWIO); float bias[cout].

Usage: ndsr_npu_train.py <pairs folder>[,<pairs folder>...] <out.ndsw> [--epochs N] [--width C] [--depth D] [--preview <folder>]
Runs on the PC (CUDA when there is one). The pairs and the weights come from a game's output: keep them on the game's drive, never in this repository.
"""
import argparse, glob, os, struct, sys
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

# ---------- the pairs ----------
def unpack_b10g11r11(w):
    def f(m, e, mb):
        v = np.where(e == 0, m / (1 << mb) * 2.0 ** -14, (1 + m / (1 << mb)) * np.exp2(e.astype(np.float64) - 15))
        return np.where(e == 31, 65504.0, v)
    r = f(w & 63, (w >> 6) & 31, 6); g = f((w >> 11) & 63, (w >> 17) & 31, 6); b = f((w >> 22) & 31, (w >> 27) & 31, 5)
    return np.stack([r, g, b], -1).astype(np.float32)
def unpack_rgb9e5(w):
    e = ((w >> 27) & 31).astype(np.float64); s = np.exp2(e - 15 - 9)
    return np.stack([(w & 511) * s, ((w >> 9) & 511) * s, ((w >> 18) & 511) * s], -1).astype(np.float32)
def texels(raw, w, h, fmt):
    if fmt in (37, 43):   # R8G8B8A8 UNORM / SRGB (the bytes as they are)
        return np.frombuffer(raw, np.uint8).reshape(h, w, 4)[..., :3].astype(np.float32) / 255
    if fmt == 44 or fmt == 50:   # B8G8R8A8
        return np.frombuffer(raw, np.uint8).reshape(h, w, 4)[..., 2::-1].astype(np.float32) / 255
    if fmt == 97:   # R16G16B16A16_SFLOAT (Star Fox's input)
        return np.frombuffer(raw, np.float16).reshape(h, w, 4)[..., :3].astype(np.float32)
    u = np.frombuffer(raw, np.uint32).reshape(h, w)
    if fmt == 122: return unpack_b10g11r11(u)
    if fmt == 123: return unpack_rgb9e5(u)
    raise ValueError(f"VkFormat {fmt} not decoded")
def bpp(fmt): return 8 if fmt == 97 else 4
def load_pair(path):
    with open(path, 'rb') as f: d = f.read()
    if d[:4] != b'NDSD' or struct.unpack_from('<I', d, 4)[0] != 1: raise ValueError(f"{path}: not a pair (NDSD 1)")
    iw, ih, ifmt, ow, oh, ofmt, enc = struct.unpack_from('<7I', d, 8)
    o = 8 + 28 + 8; ni = iw * ih * bpp(ifmt)
    # A sqrt input in a B10G11R11 image holds RGB9E5 words: agl's blend packs sqrt(colour) as RGB9E5 into the image the upscaler reads (vka_ndsr.c, the
    # scene-depth note: its view in the image's own format reads colour noise)
    x = texels(d[o:o + ni], iw, ih, 123 if ifmt == 122 and enc == 1 else ifmt); y = texels(d[o + ni:o + ni + ow * oh * bpp(ofmt)], ow, oh, ofmt)
    if enc == 0: x = np.sqrt(np.maximum(x, 0))   # (a linear input: the NPU path packs sqrt of it)
    return np.clip(x, 0, 1), np.sqrt(np.maximum(y, 0))   # both in the sqrt domain

# ---------- the model ----------
class Net(nn.Module):
    def __init__(self, width, depth):
        super().__init__()
        chans = [4] + [width] * depth
        self.body = nn.ModuleList(nn.Conv2d(a, b, 3, padding=1) for a, b in zip(chans[:-1], chans[1:]))
        self.last = nn.Conv2d(width, 16, 3, padding=1)
        nn.init.zeros_(self.last.weight); nn.init.zeros_(self.last.bias)
    def forward(self, x4, keep=None):
        h = x4
        for i, c in enumerate(self.body):
            h = F.relu(c(h))
            if keep is not None: keep.append(h)
        return self.last(h)
RMIN, RMAX = -128 / 255, 127 / 255
def compose(x3, r16, oh, ow):
    """The GPU's compose pass: bicubic(x) + the 2x-grid residual sampled bilinearly, at oh x ow (sqrt domain)"""
    base = F.interpolate(x3, size=(oh, ow), mode='bicubic', align_corners=False)
    r = F.pixel_shuffle(r16.clamp(RMIN, RMAX), 2)[:, :3]   # [N, 4, 2H, 2W]: the residual of R, G, B (A unused)
    return base + F.interpolate(r, size=(oh, ow), mode='bilinear', align_corners=False)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('pairs'); ap.add_argument('out')
    ap.add_argument('--epochs', type=int, default=40); ap.add_argument('--width', type=int, default=24); ap.add_argument('--depth', type=int, default=3)
    ap.add_argument('--lr', type=float, default=2e-3); ap.add_argument('--preview')
    a = ap.parse_args()
    files = sorted(f for d in a.pairs.split(',') for f in glob.glob(os.path.join(d, 'pair-*.bin')))   # (several folders, comma-separated: one network for several games)
    if not files: sys.exit(f"no pair-*.bin in {a.pairs}")
    dev = 'cuda' if torch.cuda.is_available() else 'cpu'
    data = []
    for p in files:
        try: x, y = load_pair(p)
        except ValueError as e: print(e); continue
        data.append((torch.from_numpy(x).permute(2, 0, 1)[None], torch.from_numpy(y).permute(2, 0, 1)[None]))
    sizes = sorted({(tuple(x.shape[2:]), tuple(y.shape[2:])) for x, y in data})
    print(f"{len(data)} pairs; input -> output {', '.join(f'{i} -> {o}' for i, o in sizes)}; on {dev}")
    rng = np.random.default_rng(1); idx = rng.permutation(len(data)); nval = max(1, len(data) // 10)
    val, train = [data[i] for i in idx[:nval]], [data[i] for i in idx[nval:]]
    net = Net(a.width, a.depth).to(dev)
    opt = torch.optim.Adam(net.parameters(), lr=a.lr)
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, a.epochs * len(train))
    def run(x, y, flip):   # a whole frame (the full-image mapping: a crop would change the sampling); flip: mirrored left to right, both
        x, y = x.to(dev), y.to(dev)
        if flip: x, y = x.flip(3), y.flip(3)
        r16 = net(torch.cat([x, torch.ones_like(x[:, :1])], 1))
        return F.l1_loss(compose(x, r16, *y.shape[2:]), y)
    with torch.no_grad():
        base = np.mean([F.l1_loss(F.interpolate(x.to(dev), size=y.shape[2:], mode='bicubic', align_corners=False), y.to(dev)).item() for x, y in val])
    print(f"bicubic alone: validation L1 {base:.5f}")
    for ep in range(a.epochs):
        net.train(); tl = 0
        for i in rng.permutation(len(train)):
            loss = run(*train[i], bool(rng.integers(0, 2))); opt.zero_grad(); loss.backward(); opt.step(); tl += loss.item()
            sched.step()
        net.eval()
        with torch.no_grad(): vl = np.mean([run(x, y, False).item() for x, y in val])
        print(f"epoch {ep + 1}/{a.epochs}: train {tl / len(train):.5f}, validation L1 {vl:.5f} (bicubic {base:.5f})", flush=True)
    # The INT8 scales: each ReLU layer's output, 0 .. its 99.99th percentile over 40 pairs spread over all of them (the first 40 would be one game's, or one stretch)
    acts = [[] for _ in net.body]
    with torch.no_grad():
        for x, y in data[::max(1, len(data) // 40)]:
            keep = []; x = x.to(dev); net(torch.cat([x, torch.ones_like(x[:, :1])], 1), keep)
            for i, h in enumerate(keep): acts[i].append(torch.quantile(h.flatten()[::97].float(), 0.9999).item())
    scales = [max(max(v), 1e-3) / 255 for v in acts]
    with open(a.out, 'wb') as f:
        f.write(b'NDSW'); f.write(struct.pack('<II', 1, len(net.body) + 1))
        for i, c in enumerate(list(net.body) + [net.last]):
            relu = i < len(net.body); w = c.weight.detach().cpu().numpy()   # [cout, cin, k, k]
            f.write(struct.pack('<IIIIf', w.shape[2], w.shape[1], w.shape[0], int(relu), scales[i] if relu else 1 / 255))
            f.write(np.ascontiguousarray(w.transpose(2, 3, 1, 0), dtype='<f4').tobytes()); f.write(c.bias.detach().cpu().numpy().astype('<f4').tobytes())
    print(f"weights: {a.out} ({os.path.getsize(a.out)} bytes); activation scales {', '.join(f'{s:.5f}' for s in scales)}")
    if a.preview:   # the first validation pair: bicubic, the network's, agl's (sqrt domain shown as is)
        from PIL import Image
        os.makedirs(a.preview, exist_ok=True)
        x, y = val[0]; x, y = x.to(dev), y.to(dev)
        with torch.no_grad():
            p = compose(x, net(torch.cat([x, torch.ones_like(x[:, :1])], 1)), *y.shape[2:])
            b = F.interpolate(x, size=y.shape[2:], mode='bicubic', align_corners=False)
        for n, t in (('bicubic', b), ('npu', p), ('agl', y)):
            Image.fromarray((t[0].clamp(0, 1).permute(1, 2, 0).cpu().numpy() * 255 + 0.5).astype(np.uint8)).save(os.path.join(a.preview, n + '.png'))

if __name__ == '__main__':
    main()
