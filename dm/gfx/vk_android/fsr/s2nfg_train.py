#!/usr/bin/env python3
"""Trains S2NFG's network (vka_s2nfg.c, DM_S2NFG=1: frame generation on the NPU) from the real frames DM_S2NFG_DUMP writes, and writes its weights (NFGW) for
DM_S2NFG_WEIGHTS / <NPU dir>/s2nfg-<title ID>.nfgw.

The idea (ANVIL, arXiv 2603.26835; the GPU's prior here is the game's depth and camera): a game run with every frame shown gives triples of real frames; dropping
every second one gives the generated frame's truth. Extrapolation (DM_S2NFG_MODE=0): P = f-2, N = f, the generated frame half a step past N at the frames' rate = f+1;
interpolation (1): P = f-2, N = f, the generated frame = f-1. The generated camera is the truth frame's own (--camera truth): what is left between the aligned
frames and the truth is then what the network is for, what moves by itself and what the move uncovers. The phone's is made from P's and N's (vka_s2nfg.c, linear in
the view-projection; --camera phone): where the player's camera speeds up or slows down, the truth's whole texture is then elsewhere, which no network can know, and
the loss pays for blurring it.

The model, as the phone runs it:
  GPU (fsr/s2nfg.comp PASS 0, reimplemented here in torch at the work size): N and P pre-aligned to the generated camera by their depth (a 3-step backward warp),
       packed as 8 channels in 1/255 steps: N aligned RGB, the HUD mask, P aligned RGB, the guard's distrust of the alignment (s2nfg.comp guard_k)
  NPU (android/s2nsr/s2nsr_helper.c fg_net, k_fg_shape): a small U-Net of convolutions (ReLU), two stride-2 steps down, bilinear up-adds, 4 channels out, quantized as
       uint8 (q - 128) / 255: a residual RGB and a blend delta
  GPU (PASS 1): t = clamp(prior + 2 delta, -1, 1) (prior 0 extrapolation, 0.5 interpolation): mix(N aligned, P aligned, t) at t >= 0, mix(N aligned, N in place,
       -t) below, plus the residual; an aligned sample whose source lies under the HUD replaced by the other frame's (or N in place), and N in place where the HUD
       is (and where the guard does not trust the alignment when DM_S2NFG_GUARD is on, the default; training is without it, so the network learns what the guard does)
The HUD mask is kept from frame to frame as on the phone: it is run over every dumped frame in order, each pass with that frame and the one before it (the phone's
pairs), from zero after a gap; a sample takes the mask its N had, and the first 8 frames after a gap give none (the mask is still building).
The loss, on PASS 1's output at the work size against the truth frame: L1, four times as heavy where the guard distrusts the alignment (a ghost is a small part of
the picture), plus L1 on the horizontal and vertical differences (a doubled or a blurred edge). Held out: whole stretches of frames (one in 8 of 40), the 3 frames on
each side left out of the training. The held-out table: L1 over the picture, over the guard's area (k over one half, outside the HUD) and outside it, the
differences' L1, and the sharpness (the picture's differences over the truth's: under 1 is blur).

A dump taken at 30 fps with every frame shown gives pairs two frames apart: the motion the network sees is twice the phone's at a 30 fps game (the truth needs a
real frame between).

The dump (vka_s2nfg.c, DM_S2NFG_DUMP=<count>: one file a real frame, nfg-<serial>.bin, little-endian): "NFGD", uint32 version 2 (1: the depth not widened, widen does it here), uint32 w, h (the work size),
int32 zero_one, yup, swz, uint32 serial (the game frame), double vp[4][4] (row-major, the scene camera's view-projection), w*h*4 bytes the finished frame at the
work size (RGBA8, its bytes as they are, B and R swapped when swz), w*h float the scene depth (device depth).

The weights file (little-endian): "NFGW", uint32 version 1, uint32 layers; per layer: uint32 op, k, stride, cin, cout, relu, src, add; float the output's scale (the
INT8 step); for op 0 (a k x k convolution, same padding, on tensor src: 0 the input, l + 1 layer l's output) float weights[k][k][cin][cout] (HWIO), float bias[cout];
op 1 (up-add): tensor src resized bilinearly (half-pixel centres) to tensor add's size, plus it. The last layer: a convolution to 4 channels at the input's size.

Usage: s2nfg_train.py <dump folder>[,<dump folder>...] <out.nfgw> [--mode 0|1] [--epochs N] [--hud-move 2] [--hud-diff 0.02] [--full-width 1920] [--guard] [--near 6] [--camera truth|phone]
       [--lr 5e-4] [--batch 4] [--seed 1]
       [--preview <folder>]
Runs on a PC with CUDA or a Mac with Apple silicon (MPS), else on the CPU. The frames are kept on the GPU (about 1.6 MB each at 640x360) and each sample is made when it is used. The dumps and the weights come from a game's output: keep them on the game's drive, never in this repository.
"""
import argparse, glob, os, struct, sys
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

# The network, as android/s2nsr/s2nsr_helper.c k_fg_shape builds its stand-in (op, k, stride, cin, cout, relu, src, add)
SHAPE = [(0, 3, 1, 8, 16, 1, 0, 0), (0, 3, 2, 16, 32, 1, 1, 0), (0, 3, 1, 32, 32, 1, 2, 0), (0, 3, 2, 32, 64, 1, 3, 0), (0, 3, 1, 64, 64, 1, 4, 0),
         (0, 3, 1, 64, 64, 1, 5, 0), (0, 1, 1, 64, 32, 1, 6, 0), (1, 0, 0, 32, 32, 1, 7, 3), (0, 3, 1, 32, 32, 1, 8, 0), (0, 1, 1, 32, 16, 1, 9, 0),
         (1, 0, 0, 16, 16, 1, 10, 1), (0, 3, 1, 16, 16, 1, 11, 0), (0, 3, 1, 16, 4, 0, 12, 0)]

# ---------- the dump ----------
def load_frame(path):
    with open(path, 'rb') as f: d = f.read()
    if d[:4] != b'NFGD' or struct.unpack_from('<I', d, 4)[0] not in (1, 2): raise ValueError(f"{path}: not an S2NFG frame (NFGD 1 or 2)")
    w, h, zo, yup, swz, serial = struct.unpack_from('<IIiiiI', d, 8)
    o = 32; vp = np.array(struct.unpack_from('<16d', d, o)).reshape(4, 4); o += 128
    c = np.frombuffer(d, np.uint8, w * h * 4, o).reshape(h, w, 4)[..., :3].astype(np.float32) / 255; o += w * h * 4
    if swz: c = c[..., ::-1].copy()
    z = np.frombuffer(d, np.float32, w * h, o).reshape(h, w).copy()
    return dict(ver=struct.unpack_from('<I', d, 4)[0], w=w, h=h, zo=zo, yup=yup, serial=serial, vp=vp, c=c, z=z)

def reproj(vp, g, zo):   # vka_tsr_cam.h vka_tsr_reproj: from vp's clip space to g's, the depth mode folded in
    r = g @ np.linalg.inv(vp)
    if not zo: r[:, 3] -= r[:, 2]; r[:, 2] *= 2
    return r

def near_fill(z, vp, zo, planes=6.0):   # vka_s2nfg.c near_cut and s2nfg_cap.comp (a dump made with it is left as it is: nothing is nearer)
    a, w = vp[2], vp[3]; ww = float(w[:3] @ w[:3])
    if ww < 1e-12 or planes <= 1: return z
    al = float(a[:3] @ w[:3]) / ww; be = float(a[3] - al * w[3]); rev = be > 0; wn = be / ((1.0 if rev else 0.0 if zo else -1.0) - al)
    if not (0 < wn < 1e30): return z
    c, f = (al + be / (planes * wn)), (al + be / (100 * planes * wn)); c, f = (c, f) if zo else (0.5 * c + 0.5, 0.5 * f + 0.5)
    bad = z > c if rev else z < c
    if not bad.any(): return z
    h, w_ = z.shape; ok = (~bad).float(); num = torch.zeros_like(z); den = torch.zeros_like(z); R = 3.0
    ys, xs = torch.meshgrid(torch.arange(h, device=z.device), torch.arange(w_, device=z.device), indexing='ij')
    for _ in range(8):
        for i in range(12):
            t = 2 * np.pi * (i + 0.5) / 12; x, y = xs + int(round(np.cos(t) * R)), ys + int(round(np.sin(t) * R))
            inn = ((x >= 0) & (x < w_) & (y >= 0) & (y < h)).float(); x, y = x.clamp(0, w_ - 1), y.clamp(0, h - 1)
            g = ok[y, x] * inn / R ** 2; num += g * z[y, x]; den += g
        R *= 1.9
    return torch.where(bad, torch.where(den > 0, num / den.clamp(min=1e-12), torch.full_like(z, f)), z)

def widen(z, vp):   # s2nfg_cap.comp: each texel the nearest of itself and its 8 neighbours
    al = float(vp[2, :3] @ vp[3, :3]) / float(vp[3, :3] @ vp[3, :3]); s = 1 if vp[2, 3] - al * vp[3, 3] > 0 else -1
    return s * F.max_pool2d(s * z[None, None], 3, 1, 1)[0, 0]

# ---------- PASS 0 in torch (fsr/s2nfg.comp) ----------
def ndc(uv, yup): return torch.stack([2 * uv[..., 0] - 1, (1 - 2 * uv[..., 1]) if yup else (2 * uv[..., 1] - 1)], -1)
def uv_of(n, yup): return torch.stack([0.5 * n[..., 0] + 0.5, (0.5 - 0.5 * n[..., 1]) if yup else (0.5 * n[..., 1] + 0.5)], -1)
def sample(img, uv, mode):   # img [C,H,W], uv [H,W,2] in 0..1 (texel centres at (i + 0.5) / size, edges clamped)
    g = (uv * 2 - 1).unsqueeze(0)
    return F.grid_sample(img.unsqueeze(0), g, mode=mode, padding_mode='border', align_corners=False)[0]
def moved(s, z, r, yup):
    n = ndc(s, yup); p = torch.stack([n[..., 0], n[..., 1], z, torch.ones_like(z)], -1) @ r.T
    ok = p[..., 3] > 1e-6
    m = uv_of(p[..., :2] / p[..., 3:4].clamp(min=1e-6), yup)
    return torch.where(ok.unsqueeze(-1), m, s), ok
def source(g, dep, r, yup, fsz):
    s = g.clone(); okall = torch.ones(g.shape[:2], dtype=torch.bool, device=g.device)
    for _ in range(3):
        m, ok = moved(s, sample(dep[None], s, 'nearest')[0], r, yup)
        okall &= ok
        s = torch.where(okall.unsqueeze(-1), (s - (m - g)).clamp(0, 1), s)
    m, ok = moved(s, sample(dep[None], s, 'nearest')[0], r, yup)
    err = torch.where(ok, ((m - g) * fsz).norm(dim=-1), torch.full_like(m[..., 0], 1e6))
    return s, err
def smoothstep(a, b, x): t = ((x - a) / (b - a)).clamp(0, 1); return t * t * (3 - 2 * t)
def grid(h, w, dev):
    ys, xs = torch.meshgrid(torch.arange(h, device=dev), torch.arange(w, device=dev), indexing='ij')
    return torch.stack([(xs + 0.5) / w, (ys + 0.5) / h], -1).float()
def q8(t): return torch.round(t.clamp(0, 1) * 255) / 255   # (the uint8 packing)
def hud_pass(cN, zN, cP, zP, rnp, hp, yup, fsz, al, zo, hudmove, huddiff):   # PASS 0's HUD mask, kept from frame to frame (hp: its value from the frame before)
    g = grid(cN.shape[1], cN.shape[2], cN.device)
    qm, ok = moved(g, zN, rnp, yup)
    mv = torch.where(ok, ((qm - g) * fsz).norm(dim=-1), torch.zeros_like(zN))
    es = (cN - cP).abs().amax(0); em = (cN - sample(cP, qm, 'bilinear')).abs().amax(0)
    moving = mv > hudmove
    n = ndc(g, yup); p = torch.stack([n[..., 0], n[..., 1], zN, torch.ones_like(zN)], -1) @ rnp.T; ze = p[..., 2] / p[..., 3].clamp(min=1e-6); ze = ze if zo else 0.5 * ze + 0.5
    seen = ((qm >= 0) & (qm <= 1)).all(-1) & ((sample(zP[None], qm, 'nearest')[0] - al).abs() <= HID * (ze - al).abs())   # s2nfg.comp was
    now = moving & seen & (es < huddiff) & (em > es + 4 * huddiff)
    scene = moving & (es > 2 * huddiff) & (em < es)
    return q8(torch.where(now, (hp + 48 / 255).clamp(max=1), torch.where(scene, torch.zeros_like(hp), torch.where(moving, (hp - 6 / 255).clamp(min=0), hp))))
HID, HOLE = 1.15, 4.0   # s2nfg.comp's
def behind(g, cN, zN, zP, s0, e0, s1, e1, c1, hd, near, c, r0, yup, fsz, al):   # s2nfg.comp behind: (the colours with the holes filled, where)
    H, W = zN.shape; at = lambda t, u: sample(t[None] if t.dim() == 2 else t, u, 'nearest'); m0 = s0.permute(2, 0, 1)
    zs = at(zN, s0)[0]; zn = torch.where(near(zs) > near(zN), zs, zN); o = near(zn) / HID; hole = (e0 >= HOLE) & ((s0 > 0) & (s0 < 1)).all(-1) & (hd(g) == 0); done = ~hole; out = c; R = 3.0
    if not hole.any(): return c, hole
    far = lambda u, e: (e < HOLE) & (near(at(zN, u)[0]) < o) & (hd(u) == 0)
    wsz = torch.tensor([W, H], device=zN.device).float(); u = (moved(g, al + (zn - al) * 1e-3, r0, yup)[0] - moved(g, zn, r0, yup)[0]) * wsz; L = u.norm(dim=-1, keepdim=True); u = u / L.clamp(min=1e-3)
    for j in range(1, 9):
        s, e = source((g + u * (L * j / 6 + 1) / wsz).clamp(0, 1), zN, r0, yup, fsz); new = ~done & far(s, e); out = torch.where(new, sample(cN, s, 'bilinear'), out); done = done | new
    along = done.clone()
    for _ in range(6):
        tot, n = torch.zeros_like(c), torch.zeros_like(zN)
        for i in range(8):
            d = torch.tensor([np.cos(np.pi * i / 4) * R / W, np.sin(np.pi * i / 4) * R / H], device=zN.device).float()
            a, b = (g + d).clamp(0, 1), (g + 2 * d).clamp(0, 1); r, m = at(m0, a).permute(1, 2, 0), at(m0, b).permute(1, 2, 0)   # (source() at the nearest texel, the shader's at the point)
            ok = far(r, at(e0, a)[0]); r = torch.where(far(m, at(e0, b)[0])[..., None], m, r); tot += sample(cN, r, 'bilinear') * ok; n += ok
        new = ~done & (n > 0); out = torch.where(new, tot / n.clamp(min=1), out); done = done | new; R *= 1.6
    fill = hole & done; fp = fill & ~along & (e1 < HOLE) & (near(at(zP, s1)[0]) < o) & (hd(s1) == 0)
    return torch.where(fp, c1, out), fill
def pass01(cN, zN, cP, zP, hud, r0, r1, rnp, yup, fsz, al, zo, prior=0.0, guard=True):
    """PASS 0 (the network's input, 8 channels) and what PASS 1 needs at the work size: the aligned samples after the HUD's fallback and the holes' fill, N in place, and the
    weight of N in place (the HUD, the picture's edge or the guard)"""
    g = grid(cN.shape[1], cN.shape[2], cN.device); near = lambda z: (z - al).abs(); dif = lambda a, b: (a - b).abs().amax(0)
    s0, e0 = source(g, zN, r0, yup, fsz); s1, e1 = source(g, zP, r1, yup, fsz)
    c0 = sample(cN, s0, 'bilinear'); c1 = sample(cP, s1, 'bilinear')
    def stays(x):
        z = sample(zN[None], x, 'nearest')[0]; n = ndc(x, yup); p = torch.stack([n[..., 0], n[..., 1], z, torch.ones_like(z)], -1) @ rnp.T
        ok = p[..., 3] > 1e-6; w = p[..., 3].clamp(min=1e-6); q = uv_of(p[..., :2] / w[..., None], yup); ze = p[..., 2] / w; ze = ze if zo else 0.5 * ze + 0.5
        c = sample(cN, x, 'bilinear'); same = dif(c, sample(cP, x, 'bilinear'))
        hid = ((q < 0) | (q > 1)).any(-1) | (near(sample(zP[None], q, 'nearest')[0]) > HID * near(ze))
        return torch.where(ok, torch.where(hid, torch.zeros_like(same), (dif(c, sample(cP, q, 'bilinear')) - same).clamp(min=0)), 1 - same)
    ks = smoothstep(0.08, 0.2, torch.maximum(stays(s0), stays(g)))
    def guard_k(a, b): return torch.maximum(ks, smoothstep(0.06, 0.18, dif(a, b))) if prior > 0 else ks
    x = torch.cat([q8(c0), hud[None], q8(c1), q8(guard_k(c0, c1)[None])], 0)
    hd = (F.max_pool2d(hud[None, None], 3, 1, 1)[0] >= 0.5).float()   # hud_at: the texel or one of its 8 neighbours at least one half
    at = lambda uv: sample(hd, uv, 'nearest')[0]
    w, h0, h1 = hd[0], at(s0), at(s1)
    h1 = torch.where((h0 > 0) & (near(sample(zP[None], s1, 'nearest')[0]) > HID * near(sample(zN[None], s0, 'nearest')[0])), torch.ones_like(h1), h1)
    cn = cN
    c0f = torch.where(h0 > 0, torch.where(h1 > 0, cn, c1), c0); c1f = torch.where(h1 > 0, c0f, c1)
    k = guard_k(c0f, c1f) if guard else torch.zeros_like(w)
    edge = (e0 >= HOLE) & ((s0 <= 0) | (s0 >= 1)).any(-1)
    if prior == 0: c0f, fill = behind(g, cN, zN, zP, s0, e0, s1, e1, c1f, at, near, c0f, r0, yup, fsz, al); k = torch.where(fill, torch.zeros_like(k), k)
    k = torch.where(edge, torch.ones_like(k), k)
    return x, torch.cat([c0f, c1f, cn, torch.maximum(w, k)[None]], 0)
def z_inf(vp, zo): a, w = vp[2, :3], vp[3, :3]; al = float(a @ w) / float(w @ w); return al if zo else 0.5 * al + 0.5   # the stored depth at infinity

# ---------- the model ----------
class Net(nn.Module):
    def __init__(self):
        super().__init__()
        self.convs = nn.ModuleList([nn.Conv2d(ci, co, k, s, k // 2) if op == 0 else nn.Identity() for op, k, s, ci, co, *_ in SHAPE])
        with torch.no_grad(): self.convs[-1].weight.zero_(); self.convs[-1].bias.zero_()
    def forward(self, x, keep=None):
        t = [x]
        for l, (op, k, s, ci, co, relu, src, add) in enumerate(SHAPE):
            if op == 0: y = self.convs[l](t[src]); y = F.relu(y) if relu else y
            else: a = t[add]; y = F.interpolate(t[src], size=a.shape[-2:], mode='bilinear', align_corners=False) + a
            t.append(y)
            if keep is not None: keep.append(y)
        return t[-1].clamp(-128 / 255, 127 / 255)   # (the uint8 output, (q - 128) / 255)
def compose(e, r, prior, strength=1.0):   # PASS 1 at the work size: e [B,10,H,W] (pass01's second result), r [B,4,H,W]
    # (each side's weight is t itself, not t clamped at 0: the network's last layer starts at zero, so with prior 0 t starts exactly at a clamp's edge, where torch
    # passes no gradient, and the blend never moved: two trainings on 2026-12-18 learned only the residual)
    t = (prior + 2 * r[:, 3:4]).clamp(-1, 1); c0 = e[:, 0:3]
    c = (torch.where(t >= 0, c0 + (e[:, 3:6] - c0) * t, c0 - (e[:, 6:9] - c0) * t) + strength * r[:, 0:3]).clamp(0, 1)
    return torch.lerp(c, e[:, 6:9], e[:, 9:10])

# ---------- the samples ----------
class Frames:
    """Every dumped frame on the device (colour uint8, depth float32), the HUD mask each one's PASS 0 kept, and the samples (P = f-2, N = f, the truth f+1 or f-1)"""
    def __init__(self, folders, mode, full_w, hudmove, huddiff, guard, dev, camera='truth', near=6.0):
        self.dev, self.guard, self.prior = dev, guard, 0.0 if mode == 0 else 0.5
        self.c, self.z, self.m, self.meta, self.items = [], [], [], [], []
        for fo in folders:
            paths = glob.glob(os.path.join(fo, 'nfg-*.bin'))
            order = []
            for p in paths:
                with open(p, 'rb') as fh: order.append((struct.unpack_from('<I', fh.read(32), 28)[0], p))
            order.sort(); by = {}   # (one frame at a time in the PC's memory)
            hp, run, prev = None, 0, None
            for serial, p in order:
                f = load_frame(p); i = len(self.c)
                c = torch.from_numpy(np.ascontiguousarray(f['c'])).permute(2, 0, 1).to(dev); z = near_fill(torch.from_numpy(f['z']).to(dev), f['vp'], f['zo'], near)
                if f['ver'] < 2: z = widen(z, f['vp'])
                fsz = torch.tensor([full_w, full_w * f['h'] / f['w']], dtype=torch.float32, device=dev)
                if prev is None or serial != prev[0]['serial'] + 1 or prev[0]['zo'] != f['zo'] or (prev[0]['w'], prev[0]['h']) != (f['w'], f['h']):
                    hp, run = torch.zeros(f['h'], f['w'], device=dev), 0
                else:
                    try: rnp = torch.from_numpy(reproj(f['vp'], prev[0]['vp'], f['zo'])).float().to(dev)
                    except np.linalg.LinAlgError: rnp = None
                    if rnp is None: hp, run = torch.zeros(f['h'], f['w'], device=dev), 0
                    else: hp = hud_pass(c, z, prev[1], prev[2], rnp, hp, f['yup'], fsz, z_inf(f['vp'], f['zo']), f['zo'], hudmove, huddiff); run += 1
                self.c.append((c * 255).round().to(torch.uint8)); self.z.append(z)
                self.m.append((hp * 255).round().to(torch.uint8)); self.meta.append(dict(f, c=None, z=None, run=run, fsz=fsz)); by[serial] = i
                prev = (f, c, z)
            for serial, _ in order:
                f = self.meta[by[serial]]
                n, p, t = by[serial], by.get(serial - 2), by.get(serial + 1 if mode == 0 else serial - 1)
                if p is None or t is None or self.meta[n]['run'] < 8 or self.meta[p]['zo'] != f['zo'] or (self.meta[p]['w'], self.meta[p]['h']) != (f['w'], f['h']): continue
                P = self.meta[p]
                if camera == 'truth': gm = self.meta[t]['vp']
                else: gm = f['vp'] + 0.5 * (f['vp'] - P['vp']) if mode == 0 else 0.5 * (f['vp'] + P['vp'])
                try: r = [torch.from_numpy(m).float().to(dev) for m in (reproj(f['vp'], gm, f['zo']), reproj(P['vp'], gm, P['zo']), reproj(f['vp'], P['vp'], f['zo']))]
                except np.linalg.LinAlgError: continue
                self.items.append((n, p, t, r))
    def __len__(self): return len(self.items)
    def get(self, k, guard=None):   # (x [1,8,H,W], e [1,10,H,W], the truth [1,3,H,W]); guard: as DM_S2NFG_GUARD (None: the training's)
        n, p, t, (r0, r1, rnp) = self.items[k]; N = self.meta[n]
        cN, cP = self.c[n].float() / 255, self.c[p].float() / 255
        x, e = pass01(cN, self.z[n], cP, self.z[p], self.m[n].float() / 255, r0, r1, rnp, N['yup'], N['fsz'], z_inf(N['vp'], N['zo']), N['zo'], self.prior, self.guard if guard is None else guard)
        return x[None], e[None], (self.c[t].float() / 255)[None]

def diffs(c): return c[..., :, 1:] - c[..., :, :-1], c[..., 1:, :] - c[..., :-1, :]
def loss(c, y, k):   # k: the guard's input channel [B,1,H,W]
    cx, cy = diffs(c); yx, yy = diffs(y)
    return ((c - y).abs() * (1 + 3 * k)).mean() + (cx - yx).abs().mean() + (cy - yy).abs().mean()
def score(c, x, y):   # [L1, L1 in the guard's area, L1 outside it, the differences' L1, sharpness], each with its weight, to average over samples
    m = ((x[:, 7:8] > 0.5) & (x[:, 3:4] < 0.5)).float(); d = (c - y).abs().mean(1, keepdim=True); cx, cy = diffs(c); yx, yy = diffs(y)
    return torch.stack([d.mean(), (d * m).sum(), m.sum(), (d * (1 - m)).sum(), (1 - m).sum(), (cx - yx).abs().mean() + (cy - yy).abs().mean(),
                        cx.abs().mean() + cy.abs().mean(), yx.abs().mean() + yy.abs().mean()])
def table(v): return torch.stack(v).cpu().double().sum(0)
def line(name, v, n): return f"{name:34s} L1 {v[0] / n:.4f}  guard's area {v[1] / v[2].clamp(min=1):.4f}  outside {v[3] / v[4].clamp(min=1):.4f}  edges {v[5] / n:.4f}  sharpness {v[6] / v[7]:.3f}"
def alive(keep): return [int((y.amax((0, 2, 3)) > 1e-6).sum()) for (op, k, s, ci, co, relu, *_), y in zip(SHAPE, keep) if relu and op == 0]

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dumps'); ap.add_argument('out'); ap.add_argument('--mode', type=int, default=0); ap.add_argument('--epochs', type=int, default=40)
    ap.add_argument('--hud-move', type=float, default=2.0, help='as DM_S2NFG_HUD_MOVE, in full-size pixels'); ap.add_argument('--hud-diff', type=float, default=0.02)
    ap.add_argument('--full-width', type=int, default=1920, help="the game's output width (the distances' pixels)"); ap.add_argument('--preview')
    ap.add_argument('--guard', action='store_true', help='as DM_S2NFG_GUARD=1: the newest real frame where the guard distrusts the alignment')
    ap.add_argument('--near', type=float, default=6.0, help='as DM_S2NFG_NEAR: the depth nearer than this many near planes is taken from around it (0: off)')
    ap.add_argument('--camera', choices=('truth', 'phone'), default='truth', help="the generated frame's camera in training: the truth frame's, or made from P and N")
    ap.add_argument('--lr', type=float, default=5e-4); ap.add_argument('--batch', type=int, default=4, help='frames a step (gradients added up)'); ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args(); torch.manual_seed(a.seed); np.random.seed(a.seed)
    dev = 'cuda' if torch.cuda.is_available() else 'mps' if torch.backends.mps.is_available() else 'cpu'
    if not any(glob.glob(os.path.join(fo, 'nfg-*.bin')) for fo in a.dumps.split(',')): sys.exit(f"no S2NFG frames (nfg-*.bin) in {a.dumps}")
    D = Frames(a.dumps.split(','), a.mode, a.full_width, a.hud_move, a.hud_diff, a.guard, dev, a.camera, a.near)
    if len(D) < 4: sys.exit(f"{len(D)} samples: dump more frames (DM_S2NFG_DUMP) with every frame shown (no frame generation's skipping)")
    H, W = D.c[0].shape[1:]
    print(f"{len(D)} samples from {len(D.c)} frames, {W}x{H}, mode {'extrapolation' if a.mode == 0 else 'interpolation'}, guard {'on' if a.guard else 'off'}, on {dev}")
    prior = 0.0 if a.mode == 0 else 0.5
    net = Net().to(dev); n = len(D)
    held = [(i // 40) % 8 == 0 for i in range(n)]; val = [i for i in range(n) if held[i]]
    tr = [i for i in range(n) if not any(held[max(0, i - 3):i + 4])] or val
    steps = a.epochs * (len(tr) // a.batch or 1); warm = min(200, steps // 10 + 1)
    # (2026-12-18: at 1e-3, one frame a step and no warm-up, every ReLU of the layer before the last died in the first epoch, in two trainings: a constant output
    # that looked like a network with nothing to learn. Hence the warm-up, the batch, the clipping, and the check of every layer after each epoch)
    opt = torch.optim.Adam(net.parameters(), a.lr)
    sched = torch.optim.lr_scheduler.LambdaLR(opt, lambda t: min((t + 1) / warm, 0.5 * (1 + np.cos(np.pi * min(t / steps, 1))) + 0.01))
    zero = torch.zeros(1, 4, H, W, device=dev)
    def held_out(f, guard=None):
        with torch.no_grad(): return table([score(f(x, e), x, y) for x, e, y in (D.get(i, guard) for i in val)])
    print(f"{len(tr)} to train on, {len(val)} held out; camera: {a.camera}")
    print(line("the alignment alone", held_out(lambda x, e: compose(e, zero, prior)), len(val)))
    print(line("the stand-in with its guard", held_out(lambda x, e: compose(e, zero, prior), True), len(val)))
    print(line("the newest real frame repeated", held_out(lambda x, e: e[:, 6:9]), len(val)), flush=True)
    best, keep_w = None, None
    for ep in range(a.epochs):
        net.train(); perm = np.random.permutation(tr); tl = 0; opt.zero_grad()
        for k, i in enumerate(perm):
            x, e, y = D.get(i); l = loss(compose(e, net(x), prior), y, x[:, 7:8]) / a.batch; l.backward(); tl += l.item() * a.batch
            if (k + 1) % a.batch == 0: nn.utils.clip_grad_norm_(net.parameters(), 1.0); opt.step(); opt.zero_grad(); sched.step()
        net.eval(); keep = []
        with torch.no_grad():
            net(D.get(val[len(val) // 2])[0], keep)
            vl = np.mean([loss(compose(e, net(x), prior), y, x[:, 7:8]).item() for x, e, y in (D.get(i) for i in val[::4])])
        al = alive(keep); spread = keep[-1].std((2, 3)).mean().item()
        print(line(f"epoch {ep + 1}: loss {tl / len(perm):.4f} / {vl:.4f}", held_out(lambda x, e: compose(e, net(x), prior)), len(val)), f" alive {min(al)}+ out {spread:.4f}", flush=True)
        if min(al) == 0: sys.exit(f"a layer of the network died (channels alive a layer: {al}): its output is a constant; lower --lr")
        if best is None or vl < best: best, keep_w = vl, {k: v.detach().clone() for k, v in net.state_dict().items()}
    net.load_state_dict(keep_w); print(f"the weights of the best held-out loss, {best:.4f}")
    # The INT8 scales: each layer's output, 0 .. its 99.99th percentile over up to 40 samples spread over all
    pick = np.linspace(0, n - 1, min(n, 40)).astype(int); acts = [[] for _ in SHAPE]
    with torch.no_grad():
        for i in pick:
            keep = []; net(D.get(i)[0], keep)
            for l, y in enumerate(keep): acts[l].append(y.flatten()[::7].cpu().numpy())
    scales = [max(float(np.percentile(np.concatenate(v), 99.99)), 1e-3) / 255 for v in acts]
    with open(a.out, 'wb') as f:
        f.write(b'NFGW'); f.write(struct.pack('<II', 1, len(SHAPE)))
        for l, (op, k, s, ci, co, relu, src, add) in enumerate(SHAPE):
            f.write(struct.pack('<8If', op, k, s, ci, co, relu, src, add, scales[l] if l + 1 < len(SHAPE) else 1 / 255))
            if op == 0:
                c = net.convs[l]
                f.write(c.weight.detach().cpu().permute(2, 3, 1, 0).contiguous().numpy().astype('<f4').tobytes())   # OIHW -> HWIO
                f.write(c.bias.detach().cpu().numpy().astype('<f4').tobytes())
    print(f"wrote {a.out}")
    if a.preview:
        os.makedirs(a.preview, exist_ok=True)
        from PIL import Image
        with torch.no_grad():
            for j, i in enumerate(val[::max(1, len(val) // 8)][:8]):
                x, e, y = D.get(i)
                im = [x[0, 0:3], compose(e, zero, prior)[0], compose(e, net(x), prior)[0], y[0]]
                row = torch.cat(im, 2).permute(1, 2, 0).cpu().numpy()
                Image.fromarray((row * 255).round().clip(0, 255).astype(np.uint8)).save(os.path.join(a.preview, f"s2nfg-{j}.png"))
        print(f"previews (N aligned, the alignment alone, with the network, the truth) in {a.preview}")

if __name__ == '__main__':
    main()
