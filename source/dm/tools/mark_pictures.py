#!/usr/bin/env python3
# P3R-Android 1.1.3.41: makes PNG files of a Mark's pass pictures (vka_nanscan.c vka_th_pass: `mark picture #n` lines in a log). Usage:
#   mark_pictures.py <log> <out dir> [--scale 6]
# Writes one PNG per picture (RGB beside alpha, each channel as logged: sqrt(|value| / the channel's largest)), a sheet per pictured frame with every picture in pass order
# and its label, and passes.txt (the frame's `mark pass` lines and each picture's header). Needs Pillow
import base64, os, re, sys
from PIL import Image, ImageDraw

HDR = re.compile(r"mark picture #(\d+): pass #(\d+) frame (\d+), (\w+) (\d+) of the (\w+): serial (\d+) format (0x[0-9a-f]+|0) VkFormat (\d+) (\d+)x(\d+).*?\((\d+) draws, vertex ([0-9a-f]+) fragment ([0-9a-f]+) ([0-9a-f]+)\); min (.*?), max (.*?), mean (.*?);")
ROW = re.compile(r"mark picture #(\d+) rows (\d+): (\S+)")
TW, TH = 48, 27

def main():
    if len(sys.argv) < 3:
        print(__doc__ or "usage: mark_pictures.py <log> <out dir>"); return 2
    log, out = sys.argv[1], sys.argv[2]
    scale = int(sys.argv[sys.argv.index("--scale") + 1]) if "--scale" in sys.argv else 6
    os.makedirs(out, exist_ok=True)
    hdr, rows, passes, order = {}, {}, [], []
    run = 0; last = -1
    for line in open(log, encoding="utf-8", errors="replace"):
        if "mark pictures: frame" in line: run += 1
        m = HDR.search(line)
        if m:
            k = (run, int(m.group(1)))
            if k not in hdr: order.append(k)
            hdr[k] = m; continue
        m = ROW.search(line)
        if m: rows.setdefault((run, int(m.group(1))), {})[int(m.group(2))] = m.group(3); continue
        if "mark pass #" in line: passes.append(line.strip())
    with open(os.path.join(out, "passes.txt"), "w") as f:
        f.write("\n".join(passes) + "\n\n")
        for k in order: f.write("mark %d %s\n" % (k[0], hdr[k].group(0)))
    sheets = {}
    for k in order:
        m = hdr[k]; r = rows.get(k, {})
        raw = b"".join(base64.b64decode(r[y]) for y in sorted(r))
        if len(raw) < TW * TH * 4: print("picture", k, "incomplete:", len(raw)); continue
        rgb = Image.new("RGB", (TW, TH)); al = Image.new("L", (TW, TH))
        for i in range(TW * TH):
            x, y = i % TW, i // TW
            rgb.putpixel((x, y), tuple(raw[4 * i:4 * i + 3])); al.putpixel((x, y), raw[4 * i + 3])
        both = Image.new("RGB", (TW * 2 + 2, TH), (255, 0, 255)); both.paste(rgb, (0, 0)); both.paste(al.convert("RGB"), (TW + 2, 0))
        both = both.resize((both.width * scale, both.height * scale), Image.NEAREST)
        name = "m%d_%03d_pass%03d_%s%s_s%s_vk%s_%sx%s.png" % (k[0], k[1], int(m.group(2)), m.group(4), m.group(5), m.group(7), m.group(9), m.group(10), m.group(11))
        both.save(os.path.join(out, name))
        label = "#%s p%s %s%s s%s vk%s %sx%s d%s fs %s" % (m.group(1), m.group(2), m.group(4)[0], m.group(5), m.group(7), m.group(9), m.group(10), m.group(11), m.group(12), m.group(14)[:8])
        sheets.setdefault((k[0], m.group(3)), []).append((both, label))
    for (mk, fr), pics in sheets.items():
        cw, ch = pics[0][0].width, pics[0][0].height + 14; cols = 4
        sh = Image.new("RGB", (cols * (cw + 4), ((len(pics) + cols - 1) // cols) * (ch + 4)), (40, 40, 40)); d = ImageDraw.Draw(sh)
        for i, (im, lab) in enumerate(pics):
            x, y = (i % cols) * (cw + 4), (i // cols) * (ch + 4)
            sh.paste(im, (x, y + 14)); d.text((x + 2, y + 1), lab, fill=(255, 255, 0))
        sh.save(os.path.join(out, "sheet_mark%d_frame%s.png" % (mk, fr)))
    print("%d pictures, %d pass lines -> %s" % (len(order), len(passes), out))
    return 0

if __name__ == "__main__":
    sys.exit(main())
