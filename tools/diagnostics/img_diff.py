import struct, zlib, sys

def read_png(path):
    data = open(path, 'rb').read()
    pos = 8
    idat = b''
    w = h = ct = None
    while pos < len(data):
        ln = struct.unpack('>I', data[pos:pos+4])[0]
        typ = data[pos+4:pos+8]
        chunk = data[pos+8:pos+8+ln]
        if typ == b'IHDR':
            w, h, _bd, ct = struct.unpack('>IIBB', chunk[:10])
        elif typ == b'IDAT':
            idat += chunk
        pos += 12 + ln
    raw = zlib.decompress(idat)
    nch = {0:1, 2:3, 3:1, 4:2, 6:4}[ct]
    stride = w * nch
    out = bytearray(w*h*nch)
    prev = bytearray(stride)
    p = 0
    for y in range(h):
        f = raw[p]; p += 1
        line = bytearray(raw[p:p+stride]); p += stride
        if f == 1:
            for i in range(nch, stride): line[i] = (line[i]+line[i-nch]) & 255
        elif f == 2:
            for i in range(stride): line[i] = (line[i]+prev[i]) & 255
        elif f == 3:
            for i in range(stride):
                a = line[i-nch] if i >= nch else 0
                line[i] = (line[i]+((a+prev[i]) >> 1)) & 255
        elif f == 4:
            for i in range(stride):
                a = line[i-nch] if i >= nch else 0
                b = prev[i]
                c = prev[i-nch] if i >= nch else 0
                pp = a+b-c
                pa, pb, pc = abs(pp-a), abs(pp-b), abs(pp-c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i]+pr) & 255
        out[y*stride:(y+1)*stride] = line
        prev = line
    return w, h, nch, bytes(out)

def diff(a, b, thr=25):
    w, h, nch, pa = read_png(a)
    w2, h2, _, pb = read_png(b)
    assert (w, h) == (w2, h2)
    cnt = 0
    tot = 0
    minx, miny, maxx, maxy = w, h, -1, -1
    x0, y0, x1, y1 = None, None, None, None
    # coarse grid of where the diffs cluster
    buckets = {}
    for y in range(h):
        ra = y*w*nch
        for x in range(w):
            i = ra + x*nch
            d = abs(pa[i]-pb[i]) + abs(pa[i+1]-pb[i+1]) + abs(pa[i+2]-pb[i+2])
            tot += d
            if d > thr:
                cnt += 1
                if x < minx: minx = x
                if x > maxx: maxx = x
                if y < miny: miny = y
                if y > maxy: maxy = y
                buckets[(x//160, y//120)] = buckets.get((x//160, y//120), 0) + 1
    n = w*h
    print(f'{a.split("/")[-1]} vs {b.split("/")[-1]}: differing_px(>{thr} sumRGB)={cnt} ({cnt*100.0/n:.3f}%)  mean_abs_sum={tot/n:.1f}  bbox=({minx},{miny})-({maxx},{maxy})')
    top = sorted(buckets.items(), key=lambda kv: -kv[1])[:6]
    print('   top diff cells (x0,y0 in screencap px, 160x120 cells):',
          ', '.join(f'({k[0]*160},{k[1]*120})={v}' for k, v in top))

if __name__ == '__main__':
    for i in range(1, len(sys.argv), 2):
        diff(sys.argv[i], sys.argv[i+1])
