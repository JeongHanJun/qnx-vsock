#!/usr/bin/env python3
"""Turn a captured terminal session (docs/demo-session.txt) into docs/demo.gif.
The text is the real captured output; this only animates the typing."""
import sys
from PIL import Image, ImageDraw, ImageFont

src = sys.argv[1] if len(sys.argv) > 1 else "docs/demo-session.txt"
dst = sys.argv[2] if len(sys.argv) > 2 else "docs/demo.gif"
qemu = ("$ qemu-system-x86_64 -enable-kvm -m 1G -nic none "
        "-device vhost-vsock-pci,guest-cid=3 -kernel ifs.bin ...")
lines = [l.rstrip() for l in open(src, encoding="utf-8")]
import re
lines = [re.sub(r" {4,}", "   ", l)[:96] for l in lines]

W, H, PAD, LH = 980, 420, 16, 19
try:
    font = ImageFont.truetype("consola.ttf", 15)
except OSError:
    font = ImageFont.truetype("DejaVuSansMono.ttf", 15)
BG, FG, CMD, HI, NOTE = (24, 26, 30), (210, 214, 220), (130, 200, 255), (255, 200, 90), (150, 155, 165)


def frame(shown, typing=None, cursor=True):
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    y = PAD
    d.text((PAD, y), "QNX 8.0 VM started with NO network card:", font=font, fill=NOTE); y += LH
    d.text((PAD, y), qemu, font=font, fill=FG)
    x = PAD + d.textlength(qemu[:qemu.index("-nic none")], font=font)
    d.text((x, y), "-nic none", font=font, fill=HI)
    y += LH * 2
    rows = shown + ([typing] if typing is not None else [])
    rows = rows[-((H - y) // LH - 1):]
    for r in rows:
        d.text((PAD, y), r, font=font, fill=CMD if r.startswith("$") else FG)
        y += LH
    if cursor and typing is not None:
        cx = PAD + d.textlength(typing, font=font)
        d.rectangle([cx + 1, y - LH + 3, cx + 8, y - 3], fill=FG)
    return im


frames, durs, shown = [], [], []
frames.append(frame([], "$ ")); durs.append(1500)
for l in lines:
    if l.startswith("$"):
        for i in range(2, len(l) + 1, 2):
            frames.append(frame(shown, l[:i])); durs.append(45)
        frames.append(frame(shown, l)); durs.append(350)
        shown.append(l)
    else:
        shown.append(l)
        frames.append(frame(shown, None, False)); durs.append(500)
frames.append(frame(shown, "$ ")); durs.append(4000)
frames[0].save(dst, save_all=True, append_images=frames[1:], duration=durs, loop=0, optimize=True)
print(dst, len(frames), "frames")
