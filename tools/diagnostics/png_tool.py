#!/usr/bin/env python3
"""Pure-stdlib PNG crop and diff tool (no Pillow required).

Subcommands:
  crop <in.png> <x> <y> <w> <h> <out.png>   # x,y top-left; w,h size in pixels
  diff <a.png> <b.png> [--thr 25]           # pixel diff count, bbox and hot cells
"""
import argparse
import struct
import zlib


def read_png(path):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit(f"Not a PNG file: {path}")
    pos, idat, w, h, bd, ct = 8, b"", None, None, None, None
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + ln]
        if typ == b"IHDR":
            w, h, bd, ct = struct.unpack(">IIBB", chunk[:10])
        elif typ == b"IDAT":
            idat += chunk
        pos += 12 + ln
    if bd != 8 or ct not in (0, 2, 4, 6):
        raise SystemExit(f"Unsupported PNG format (bit depth={bd}, color type={ct}); expected 8-bit gray/RGB/RGBA")

    nch = {0: 1, 2: 3, 4: 2, 6: 4}[ct]
    stride = w * nch
    raw = zlib.decompress(idat)
    out = bytearray(w * h * nch)
    prev = bytearray(stride)
    p = 0
    for y in range(h):
        f = raw[p]
        p += 1
        line = bytearray(raw[p:p + stride])
        p += stride
        if f == 1:
            for i in range(nch, stride):
                line[i] = (line[i] + line[i - nch]) & 255
        elif f == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif f == 3:
            for i in range(stride):
                a = line[i - nch] if i >= nch else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 255
        elif f == 4:
            for i in range(stride):
                a = line[i - nch] if i >= nch else 0
                b = prev[i]
                c = prev[i - nch] if i >= nch else 0
                pp = a + b - c
                pa, pb, pc = abs(pp - a), abs(pp - b), abs(pp - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 255
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return w, h, nch, bytes(out)


def to_rgb(nch, pix):
    if nch in (3, 4):
        return pix
    # Gray or Gray+Alpha -> RGB triples for simple uniform output
    out = bytearray()
    for i in range(0, len(pix), nch):
        g = pix[i]
        out.extend((g, g, g))
    return bytes(out)


def write_png(path, w, h, rgb):
    raw = b"".join(b"\x00" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    hdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", hdr) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def cmd_crop(args):
    w, h, nch, pix = read_png(args.input)
    if args.x < 0 or args.y < 0 or args.w <= 0 or args.h <= 0 or args.x + args.w > w or args.y + args.h > h:
        raise SystemExit(f"Crop rect ({args.x},{args.y} {args.w}x{args.h}) out of bounds for {w}x{h}")
    out = bytearray(args.w * args.h * nch)
    for row in range(args.h):
        src = ((args.y + row) * w + args.x) * nch
        out[row * args.w * nch:(row + 1) * args.w * nch] = pix[src:src + args.w * nch]
    write_png(args.output, args.w, args.h, to_rgb(nch, bytes(out)))
    print(f"Wrote {args.output} ({args.w}x{args.h})")


def cmd_diff(args):
    w, h, nch_a, pa = read_png(args.a)
    w2, h2, nch_b, pb = read_png(args.b)
    if (w, h) != (w2, h2):
        raise SystemExit(f"Size mismatch: {w}x{h} vs {w2}x{h2}")
    # Normalize both to RGB for identical channel indexing
    pa, pb = to_rgb(nch_a, pa), to_rgb(nch_b, pb)
    cnt, tot = 0, 0
    minx, miny, maxx, maxy = w, h, -1, -1
    buckets = {}
    for y in range(h):
        row = y * w * 3
        for x in range(w):
            i = row + x * 3
            d = abs(pa[i] - pb[i]) + abs(pa[i + 1] - pb[i + 1]) + abs(pa[i + 2] - pb[i + 2])
            tot += d
            if d > args.thr:
                cnt += 1
                minx, miny = min(minx, x), min(miny, y)
                maxx, maxy = max(maxx, x), max(maxy, y)
                key = (x // 160, y // 120)
                buckets[key] = buckets.get(key, 0) + 1
    n = w * h
    bbox = f"({minx},{miny})-({maxx},{maxy})" if cnt else "(none)"
    print(f"differing px (sumRGB>{args.thr}): {cnt} ({cnt * 100.0 / n:.3f}%)  mean_abs_sum={tot / n:.1f}  bbox={bbox}")
    top = sorted(buckets.items(), key=lambda kv: -kv[1])[:6]
    print("top cells (x0,y0 in 160x120 grid): " + ", ".join(f"({k[0]*160},{k[1]*120})={v}" for k, v in top))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("crop")
    c.add_argument("input")
    c.add_argument("x", type=int)
    c.add_argument("y", type=int)
    c.add_argument("w", type=int)
    c.add_argument("h", type=int)
    c.add_argument("output")
    c.set_defaults(fn=cmd_crop)
    d = sub.add_parser("diff")
    d.add_argument("a")
    d.add_argument("b")
    d.add_argument("--thr", type=int, default=25)
    d.set_defaults(fn=cmd_diff)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
