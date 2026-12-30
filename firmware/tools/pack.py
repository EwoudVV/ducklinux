#!/usr/bin/env python3
"""makes build/linux.img, downloads the kernel if it isn't there"""
import hashlib, io, os, struct, subprocess, sys, urllib.request, zipfile, zlib
here = os.path.dirname(os.path.abspath(__file__))
kernel = here + '/../build/linux-kernel'
out = here + '/../build/linux.img'
URL = 'https://github.com/cnlohr/mini-rv32ima-images/raw/master/images/linux-6.8-rc1-rv32nommu-cnl-1.zip'
SHA = '72590e2d1d3c49c7a238144a69f37f09bcbf5ec815434e248639c8355a8278b7'
os.makedirs(here + '/../build', exist_ok=True)
if not os.path.exists(kernel):
    print('downloading linux')
    data = zipfile.ZipFile(io.BytesIO(urllib.request.urlopen(URL).read())).read('Image')
    if hashlib.sha256(data).hexdigest() != SHA: raise SystemExit('wrong checksum on the kernel')
    open(kernel, 'wb').write(data)
# login needs too much RAM, so this starts a shell
CMD = b'earlycon=uart8250,mmio,0x10000000,1000000 console=ttyS0 rdinit=/bin/sh'
RAM = 8 << 20

def set_prop(d, name, value):
    size, ost, ostr, orsv, ver, last, cpu, lstr, lst = struct.unpack('>4x9I', d[:40])
    p = ost
    while True:
        tag, = struct.unpack('>I', d[p:p + 4])
        if tag == 1: p = (d.index(b'\0', p + 4) + 4) & ~3
        elif tag == 3:
            n, no = struct.unpack('>II', d[p + 4:p + 12]); end = p + 12 + (n + 3 & ~3)
            if d[ostr + no:d.index(b'\0', ostr + no)] == name:
                new = struct.pack('>III', 3, len(value), no) + value + bytes(-len(value) % 4); grow = len(new) - (end - p)
                assert ostr > ost and orsv < ost
                d = d[:p] + new + d[end:]
                return d[:4] + struct.pack('>9I', size + grow, ost, ostr + grow, orsv, ver, last, cpu, lstr, lst + grow) + d[40:]
            p = end
        elif tag in (2, 4): p += 4
        else: raise SystemExit('property not found: ' + name.decode())

dtb = open(here + '/base.dtb', 'rb').read(); dtb = dtb[:struct.unpack('>I', dtb[4:8])[0]]
dtb = set_prop(dtb, b'bootargs', CMD + b'\0')
i = dtb.index(bytes.fromhex('0000000080000000' '0000000003ffc000')); dtb = dtb[:i + 12] + struct.pack('>I', RAM) + dtb[i + 16:]
dtb += bytes(-len(dtb) % 32)
img = open(kernel, 'rb').read()
packed = subprocess.run(['xz', '--format=raw', '--lzma1=preset=9e,dict=4MiB,lc=0,lp=0,pb=2', '-k', '-c', kernel], capture_output=True, check=True).stdout
packed += bytes(-len(packed) % 32)
assert len(img) < 0x2c0000
head = struct.pack('<6I8x', 0x31584c44, len(packed), len(img), len(dtb), zlib.crc32(packed + dtb), zlib.crc32(img))
data = head + packed + dtb
assert len(data) <= 1 << 20, 'too big for a 1 MB flash'
open(out, 'wb').write(data)
print(f'made linux.img, {len(data) * 100 / (1 << 20):.0f}% of the flash')
