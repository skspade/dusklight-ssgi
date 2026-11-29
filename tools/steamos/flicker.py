#!/usr/bin/env python3
"""flicker.py <dir> <variant>: temporal stability of a recorded mask sequence.
Flicker = a pixel that darkens then lightens (or the reverse) by > 0.1 over three consecutive
frames: smooth motion moves an edge across a pixel once, shimmer toggles it back and forth."""
import sys, glob, os
import numpy as np
from PIL import Image
d, v = sys.argv[1], sys.argv[2]
files = sorted(glob.glob(os.path.join(d, f"{v}-f[0-9]*.png")))
frames = [np.asarray(Image.open(f).convert("L"), dtype=np.float32) / 255 for f in files]
h, w = frames[0].shape
roi = (slice(40, h - 30), slice(0, w))  # skip the FPS overlay row and the bottom toast
osc = np.zeros((h, w), np.float32)
means = []
for i in range(2, len(frames)):
    a, b, c = frames[i - 2][roi], frames[i - 1][roi], frames[i][roi]
    d1, d2 = b - a, c - b
    flip = ((d1 > 0.1) & (d2 < -0.1)) | ((d1 < -0.1) & (d2 > 0.1))
    osc[roi] += flip
    means.append(np.abs(d2).mean())
n = len(frames) - 2
print(f"{v}: {len(frames)} frames, mean |dframe| {np.mean(means):.4f}, max {np.max(means):.4f}, "
      f"flicker events per pixel-frame {osc.sum() / (n * osc[roi].size):.5f}, "
      f"pixels flickering >5% of frames {(osc[roi] / n > 0.05).mean():.4f}")
heat = np.clip(osc / max(n * 0.1, 1), 0, 1)
Image.fromarray((heat * 255).astype(np.uint8)).save(os.path.join(d, f"{v}-flicker-heat.png"))
