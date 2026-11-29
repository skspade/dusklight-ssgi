#!/usr/bin/env python3
"""cycle.py <dir> <variant>: sort cycle grabs by the marker bar; keep the last frame of each phase."""
import sys, glob, os, shutil
import numpy as np
from PIL import Image
d, v = sys.argv[1], sys.argv[2]
names = {0: "off", 1: "on", 2: "on-B", 3: "mask", 4: "mask-B"}
pick = {}
for f in sorted(glob.glob(os.path.join(d, f"{v}-c*.png"))):
    a = np.asarray(Image.open(f).convert("L")).astype(int)
    w = a.shape[1]
    x0 = w // 2 - 70
    bar = a[1:4, x0 + 2:x0 + 218]
    if bar.max() > 20:
        continue  # no marker bar: outside the cycle
    k = sum(1 for i in range(8) if a[9:15, x0 + 13 + 24 * i:x0 + 19 + 24 * i].min() > 200)
    if k in names:
        pick[k] = f
for k in sorted(pick):
    shutil.copy(pick[k], os.path.join(d, f"{v}-{names[k]}.png"))
    print(k, names[k], os.path.basename(pick[k]))
