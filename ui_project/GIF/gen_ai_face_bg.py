#!/usr/bin/env python3
"""把 ai_face_gifs/*.gif 压成 7912AB 主页背景用的 AIBG v2 紧凑动画文件。

格式（全部小端）：
  header 42 字节：
    0  magic[4]="AIBG"
    4  u8 version=2
    5  u8 bits          // 4 或 5 位/像素（调色板索引位打包）
    6  u8 colors        // 调色板颜色数（<= 1<<bits）
    7  u8 flags         // 保留 0
    8  u16 width, 10 u16 height
    12 u16 frames
    14 u16 thumb_w, 16 u16 thumb_h
    18 u32 total_size
    22 u32 thumb_off
    26 u32 thumb_size
    30 u32 raw_size     // 解压后 frame0 + 增量流总大小
    34 u32 comp_off
    38 u32 comp_size
  42  palette: colors * 3 字节 RGB888
  42 + colors*3  delays: frames * u16 ms
  thumb_off  thumb: ceil(thumb_w*thumb_h*bits/8) 字节，帧0缩略图（同样位打包）
  comp_off   zlib 压缩的 raw payload：
       raw[0 : frame0_size]             帧 0 整帧，w*h 个索引位打包（LSB first）
       raw[frame0_size : raw_size]      帧 1..frames-1 增量流，逐帧拼接：
          每帧命令流直到 0x00：
            0x01..0x7F：literal，像素数 = cmd，后跟 ceil(n*bits/8) 字节打包索引
            0x80..0xFF：skip，跳过像素数 = cmd & 0x7F
          像素按行主序线性推进（= 上一帧帧缓冲光标）。

图片预处理：
  - 默认 --aa edge：只对边缘像素做 0.8px 高斯抗锯齿（内部纯色保持不动），
    把源 GIF 的硬度边/锯齿柔化；随后若全图唯一 RGB 颜色数 <=255 仍走无损
    精确调色板，否则用 255 色全局调色板（MEDIANCUT，dither=NONE，bits=8）；
  - --aa none：按源图直转；唯一色数 <=255 用无损调色板，>255 退回 32 色有损
    调色板（暗部+高饱和 accent 分开 k-means）+ 时间稳定性量化（阈值 thr）；
  - 可选 --inpaint：旧素材 5px 处圆角白描边用扩散填充去掉（新素材不需要）；
  - 可选 --blur/--median 去抖（会与 --aa edge 叠加）；
  - zlib 压缩整段 frame0+增量流（设备端用 zliblite 一次性 inflate）。
"""
import argparse
import os
import struct
import sys
import zlib

import numpy as np
from PIL import Image, ImageFilter

W, H = 296, 240
THUMB_W, THUMB_H = 84, 68

# 源 GIF 在距边 5px 处画了一圈圆角白色描边（会露出“白边/没铺满”），
# 用一个固定几何遮罩把它补掉（用周围背景色扩散填充），保持 296x240 不缩放。
_BORDER_MASK = None


def border_mask():
    global _BORDER_MASK
    if _BORDER_MASK is not None:
        return _BORDER_MASK
    yy, xx = np.mgrid[0:H, 0:W]
    r = 18.0
    x0, x1, y0, y1 = 5, W - 1 - 5, 5, H - 1 - 5
    cx, cy = (x0 + x1) / 2.0, (y0 + y1) / 2.0
    hx, hy = (x1 - x0) / 2.0, (y1 - y0) / 2.0
    qx = np.abs(xx - cx) - (hx - r)
    qy = np.abs(yy - cy) - (hy - r)
    d = np.sqrt(np.maximum(qx, 0) ** 2 + np.maximum(qy, 0) ** 2) + \
        np.minimum(np.maximum(qx, qy), 0) - r
    _BORDER_MASK = np.abs(d) <= 2.0
    return _BORDER_MASK


def inpaint_border(a, mask, passes=4):
    """从遮罩边缘向内逐层扩散填充，直到整个描边被周围背景替换。"""
    arr = a.astype(np.float32).copy()
    h, w, _ = arr.shape
    unknown = mask.copy()
    for _ in range(passes):
        known = (~unknown).astype(np.float32)
        num = np.zeros_like(arr)
        den = np.zeros((h, w), dtype=np.float32)
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                if dx == 0 and dy == 0:
                    continue
                ys0, ys1 = max(0, dy), min(h, h + dy)
                xs0, xs1 = max(0, dx), min(w, w + dx)
                sh = np.zeros_like(arr)
                shk = np.zeros((h, w), dtype=np.float32)
                sh[ys0:ys1, xs0:xs1] = arr[ys0 - dy:ys1 - dy, xs0 - dx:xs1 - dx]
                shk[ys0:ys1, xs0:xs1] = known[ys0 - dy:ys1 - dy, xs0 - dx:xs1 - dx]
                num += sh * shk[..., None]
                den += shk
        upd = (den > 0) & unknown
        arr[upd] = num[upd] / den[upd][:, None]
        unknown[upd] = False
        if not unknown.any():
            break
    return np.clip(np.rint(arr), 0, 255).astype(np.uint8)


def load_frames(path, step, blur, do_inpaint=False):
    im = Image.open(path)
    n = im.n_frames
    durs = []
    for i in range(n):
        im.seek(i)
        durs.append(int(im.info.get("duration", 70)))
    mask = border_mask() if do_inpaint else None
    frames = []
    delays = []
    for i in range(0, n, step):
        im.seek(i)
        a = np.asarray(im.convert("RGB"), dtype=np.uint8)
        if do_inpaint:
            a = inpaint_border(a, mask, 4)
        f = Image.fromarray(a)
        if blur > 0:
            f = f.filter(ImageFilter.GaussianBlur(radius=blur))
        frames.append(np.asarray(f, dtype=np.uint8).copy())
        delays.append(0)
        for j in range(i, min(i + step, n)):
            delays[-1] += durs[j]
    return frames, delays


def kmeans(x, k, iters=15, seed=1):
    rng = np.random.default_rng(seed)
    idx = [int(rng.integers(len(x)))]
    for _ in range(k - 1):
        d = np.min([((x - x[i]) ** 2).sum(1) for i in idx], axis=0)
        prob = d / d.sum() if d.sum() > 0 else None
        idx.append(int(rng.choice(len(x), p=prob)))
    pal = x[idx].astype(np.float32).copy()
    for _ in range(iters):
        lab = np.empty(len(x), dtype=np.int32)
        for s in range(0, len(x), 30000):
            c = x[s : s + 30000]
            d = ((c[:, None, :] - pal[None, :, :]) ** 2).sum(-1)
            lab[s : s + 30000] = d.argmin(1)
        for j in range(k):
            m = lab == j
            if m.any():
                pal[j] = x[m].mean(0)
    return pal


def build_palette(frames, colors):
    sample = np.concatenate(
        [f.reshape(-1, 3) for f in frames[:: max(1, len(frames) // 8)]], axis=0
    )
    rng = np.random.default_rng(7)
    mx = sample.max(1)
    mn = sample.min(1)
    dark = sample[(mx < 90) & ((mx - mn) < 45)]
    acc = sample[(mx >= 100) | ((mx - mn) >= 50)]
    if len(acc) < 100:
        acc = sample[mx >= mx.max() - 20]
    kd = max(4, int(colors * 0.62))
    ka = colors - kd
    dark_s = dark[rng.choice(len(dark), size=min(len(dark), 40000), replace=False)]
    acc_s = acc[rng.choice(len(acc), size=min(len(acc), 20000), replace=False)]
    pal = np.vstack([kmeans(dark_s, kd, seed=2), kmeans(acc_s, ka, seed=3)])
    return np.clip(np.rint(pal), 0, 255).astype(np.int32)


def quantize(frames, pal):
    out = []
    pal_i = pal.astype(np.int32)
    for f in frames:
        x = f.reshape(-1, 3).astype(np.int32)
        idx = np.empty(len(x), dtype=np.uint8)
        for s in range(0, len(x), 10000):
            c = x[s : s + 10000]
            d = ((c[:, None, :] - pal_i[None, :, :]) ** 2).sum(-1)
            idx[s : s + 10000] = d.argmin(1)
        out.append(idx)
    return out


def stabilize(frames, idxs, pal, thr):
    """绝对误差门限的时间稳定量化：旧索引在当前帧颜色上的误差 <= thr 就沿用，
    否则才更新为新索引。比“相对新色误差+thr”更能避免残影/脏块，
    thr 控制最大容许色差（越小越清晰但增量越大）。"""
    if thr < 0:
        return idxs
    pal_i = pal.astype(np.int32)
    st = [idxs[0].copy()]
    keep_pct = []
    for i in range(1, len(idxs)):
        cur = frames[i].reshape(-1, 3).astype(np.int32)
        pi = st[-1]
        ni = idxs[i]
        dp = ((cur - pal_i[pi]) ** 2).sum(1)
        keep = dp <= thr
        st.append(np.where(keep, pi, ni).astype(np.uint8))
    return st


def temporal_median(frames, win):
    if win <= 1:
        return frames
    h = win // 2
    n = len(frames)
    out = []
    for i in range(n):
        stack = np.stack([frames[min(max(i + k, 0), n - 1)] for k in range(-h, h + 1)], axis=0)
        out.append(np.median(stack, axis=0).astype(np.uint8))
    return out


def pack_bits(vals, bits):
    acc = 0
    nbits = 0
    out = bytearray()
    for v in vals:
        acc |= int(v) << nbits
        nbits += bits
        while nbits >= 8:
            out.append(acc & 0xFF)
            acc >>= 8
            nbits -= 8
    if nbits > 0:
        out.append(acc & 0xFF)
    return bytes(out)


def encode_delta(cur, prev, bits, merge_gap):
    N = len(cur)
    diff = cur != prev
    padded = np.empty(N + 2, dtype=np.int8)
    padded[0] = 0
    padded[1 : N + 1] = diff
    padded[N + 1] = 0
    tr = np.flatnonzero(np.diff(padded)).reshape(-1, 2)
    if len(tr) == 0:
        return b"\x00"
    starts = []
    ends = []
    for s, e in tr:
        s = int(s)
        e = int(e)
        if starts and s - ends[-1] <= merge_gap:
            ends[-1] = e
        else:
            starts.append(s)
            ends.append(e)
    out = bytearray()
    prevp = 0
    for s, e in zip(starts, ends):
        skip = s - prevp
        while skip > 0:
            k = min(skip, 127)
            out.append(0x80 | k)
            skip -= k
        ln = e - s
        pos = s
        while ln > 0:
            k = min(ln, 127)
            out.append(k)
            out += pack_bits(cur[pos : pos + k], bits)
            pos += k
            ln -= k
        prevp = e
    out.append(0x00)
    return bytes(out)


def make_thumb(frame0):
    src = frame0.reshape(H, W)
    out = np.empty(THUMB_H * THUMB_W, dtype=np.uint8)
    for dy in range(THUMB_H):
        sy = dy * H // THUMB_H
        for dx in range(THUMB_W):
            sx = dx * W // THUMB_W
            out[dy * THUMB_W + dx] = src[sy, sx]
    return out


def exact_palette(frames):
    """收集所有帧的唯一 RGB 颜色，按 (r,g,b) 排序返回调色板与打包 key。"""
    us = set()
    for f in frames:
        a = f.reshape(-1, 3)
        k = (a[:, 0].astype(np.uint32) << 16) | (a[:, 1].astype(np.uint32) << 8) | a[:, 2].astype(np.uint32)
        us.update(int(x) for x in np.unique(k))
    keys = np.array(sorted(us), dtype=np.uint32)
    pal = np.stack([(keys >> 16) & 255, (keys >> 8) & 255, keys & 255], axis=1).astype(np.uint8)
    return pal, keys


def quantize_exact(frames, keys):
    out = []
    for f in frames:
        a = f.reshape(-1, 3)
        k = (a[:, 0].astype(np.uint32) << 16) | (a[:, 1].astype(np.uint32) << 8) | a[:, 2].astype(np.uint32)
        idx = np.searchsorted(keys, k).astype(np.uint32)
        idx = np.clip(idx, 0, len(keys) - 1)
        assert np.all(keys[idx] == k), "exact palette lookup failed"
        out.append(idx.astype(np.uint8))
    return out


def aa_edge_frame(a, radius=0.8):
    """只平滑边缘像素（4 邻域与自身不同的像素），内部纯色/大块渐变保持原样。
    黑底透明边缘用邻域/背景色混合出抗锯齿过渡，消除阶梯感。"""
    f = np.asarray(
        Image.fromarray(a).filter(ImageFilter.GaussianBlur(radius)),
        dtype=np.uint8,
    )
    pad = np.pad(a, ((1, 1), (1, 1), (0, 0)), mode="edge")
    diff = np.zeros(a.shape[:2], dtype=bool)
    for dy, dx in ((0, 1), (2, 1), (1, 0), (1, 2)):
        diff |= np.any(pad[dy:dy + H, dx:dx + W] != a, axis=2)
    out = a.copy()
    out[diff] = f[diff]
    return out


def quantize_palette_max(frames, max_colors=255):
    """用 Pillow MEDIANCUT 建全局调色板（最多 255 色）并逐帧映射（无抖动）。
    返回 (palette[uint8 (N,3)], indices[list[uint8 flat]], used_colors)。"""
    sample_idx = np.linspace(0, len(frames) - 1, min(16, len(frames))).astype(int)
    sample = np.concatenate([frames[i].reshape(H, W, 3) for i in sample_idx], axis=0)
    pal_img = Image.fromarray(sample).quantize(
        colors=max_colors, method=Image.MEDIANCUT, dither=Image.NONE
    )
    raw_pal = pal_img.getpalette()
    n = max_colors if len(raw_pal) >= max_colors * 3 else len(raw_pal) // 3
    pal = np.array(raw_pal[: n * 3], dtype=np.uint8).reshape(-1, 3)
    st = []
    for f in frames:
        q = Image.fromarray(f).quantize(palette=pal_img, dither=Image.NONE)
        st.append(np.asarray(q, dtype=np.uint8).reshape(-1))
    return pal, st


def build_one(gif_path, out_path, colors=32, bits=5, step=1, thr=150,
              merge_gap=5, blur=0.0, median=1, do_inpaint=False, aa="edge"):
    frames, delays = load_frames(gif_path, step, blur, do_inpaint)
    frames = temporal_median(frames, median)
    if aa == "edge":
        frames = [aa_edge_frame(f) for f in frames]

    pal, keys = exact_palette(frames)
    if len(pal) <= 255:
        # 唯一色数 <=255：无损调色板（8bit 打包），不做有损量化/稳定化
        colors = len(pal)
        bits = 8
        st = quantize_exact(frames, keys)
        mode = "lossless"
    elif aa != "none":
        # 抗锯齿后颜色数增加：用 255 色全局调色板保留边缘过渡（8bit）
        pal, st = quantize_palette_max(frames, 255)
        colors = len(pal)
        bits = 8
        mode = "aa255"
    else:
        pal = build_palette(frames, colors)
        bits = 5
        idxs = quantize(frames, pal)
        st = stabilize(frames, idxs, pal, thr)
        mode = "quant"

    frame0 = pack_bits(st[0], bits)
    deltas = [encode_delta(st[i], st[i - 1], bits, merge_gap) for i in range(1, len(st))]
    raw = frame0 + b"".join(deltas)
    comp = zlib.compress(raw, 9)
    thumb = pack_bits(make_thumb(st[0]), bits)

    palette_bytes = bytes(pal.astype(np.uint8).reshape(-1))
    delays_bytes = b"".join(struct.pack("<H", d) for d in delays)
    hdr_len = 42
    palette_off = hdr_len
    delays_off = palette_off + len(palette_bytes)
    thumb_off = delays_off + len(delays_bytes)
    comp_off = thumb_off + len(thumb)
    total_size = comp_off + len(comp)

    header = struct.pack(
        "<4sBBBBHHHHHIIIIII",
        b"AIBG",
        2,
        bits,
        colors,
        0,
        W,
        H,
        len(delays),
        THUMB_W,
        THUMB_H,
        total_size,
        thumb_off,
        len(thumb),
        len(raw),
        comp_off,
        len(comp),
    )
    assert len(header) == hdr_len, len(header)
    blob = header + palette_bytes + delays_bytes + thumb + comp
    assert len(blob) == total_size
    with open(out_path, "wb") as f:
        f.write(blob)

    errs = [
        np.abs(
            frames[i].astype(np.int32)
            - pal[st[i]].reshape(frames[i].shape).astype(np.int32)
        ).mean()
        for i in range(0, len(frames), max(1, len(frames) // 10))
    ]
    print(
        "%-36s -> %s  %d frames  %d ms  %d KB (raw %d KB)  %s colors=%d MAE %.2f"
        % (
            os.path.basename(gif_path),
            os.path.basename(out_path),
            len(delays),
            sum(delays),
            total_size // 1024,
            len(raw) // 1024,
            mode,
            len(pal),
            float(np.mean(errs)),
        )
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=os.path.join(os.path.dirname(__file__), "ai_face_gifs"))
    ap.add_argument("--out", default="cpu/wl82/tools/ui_res")
    ap.add_argument("--colors", type=int, default=32)
    ap.add_argument("--bits", type=int, default=5)
    ap.add_argument("--step", type=int, default=1)
    ap.add_argument("--thr", type=int, default=150)
    ap.add_argument("--merge-gap", type=int, default=5)
    ap.add_argument("--blur", type=float, default=0.0)
    ap.add_argument("--median", type=int, default=1)
    ap.add_argument("--inpaint", action="store_true")
    ap.add_argument("--aa", choices=("edge", "none"), default="edge",
                    help="边缘抗锯齿：edge=只平滑边缘像素（默认），none=直转")
    args = ap.parse_args()

    jobs = [
        ("ai_face_cat_starlight_blue.gif", "bg_cat.bg"),
        ("ai_face_dog_peach_pink.gif", "bg_dog.bg"),
        ("ai_face_rabbit_mint_lavender.gif", "bg_rab.bg"),
    ]
    os.makedirs(args.out, exist_ok=True)
    total = 0
    for src, dst in jobs:
        sp = os.path.join(args.src, src)
        dp = os.path.join(args.out, dst)
        build_one(sp, dp, args.colors, args.bits, args.step, args.thr,
                  args.merge_gap, args.blur, args.median, args.inpaint, args.aa)
        total += os.path.getsize(dp)
    print("total: %d bytes (%.1f KB)" % (total, total / 1024.0))


if __name__ == "__main__":
    sys.exit(main())
