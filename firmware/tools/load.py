#!/usr/bin/env python3
"""needs a 3.3 V usb serial adapter
  load.py PORT         writes build/linux.img to the flash and boots it. without a flash chip it goes to the RAM
  load.py PORT term    opens the console. ctrl-] exits, ctrl-\\ reboots the board
  load.py PORT swd     keeps the pads in SWD mode"""
import os, select, struct, sys, termios, time, tty, zlib
here = os.path.dirname(os.path.abspath(__file__))

class Port:
    def __init__(s, name):
        s.fd = os.open(name, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        a = termios.tcgetattr(s.fd)
        a[1] = a[3] = 0; a[0] = termios.IXON
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        a[4] = a[5] = termios.B115200; a[6][termios.VMIN] = a[6][termios.VTIME] = 0
        termios.tcsetattr(s.fd, termios.TCSANOW, a)
    def write(s, b):
        while b:
            select.select([], [s.fd], [])
            try: b = b[os.write(s.fd, b):]
            except BlockingIOError: pass
    def read(s, n, wait):
        out = b''; end = time.time() + wait
        while len(out) < n and time.time() < end:
            if select.select([s.fd], [], [], max(0, end - time.time()))[0]:
                d = os.read(s.fd, n - len(out))
                if not d: raise SystemExit('serial port disconnected')
                out += d
        return out

def knock(p):
    seen = b''; end = time.time() + 120; tell = time.time() + 1.5
    p.write(b'\x1c')     # restarts it if linux is running
    while time.time() < end:
        if tell and time.time() > tell: print('power cycle the board now', flush=True); tell = 0
        p.write(b'L'); seen += p.read(64, .05)
        i = seen.find(b'LOADER ')
        if i >= 0:
            seen += p.read(16, .3); flash = seen[i + 7:i + 13].decode('ascii', 'replace')
            quiet = time.time() + 1
            while time.time() < quiet and p.read(64, .2): pass
            return flash
    raise SystemExit('no answer, check TX, RX and GND')

def frame(cmd, number, data=b''):
    body = cmd + struct.pack('<I', number) + data
    return b'\xa5\x5a' + body + struct.pack('<I', zlib.crc32(body))

def ask(p, cmd, number, data=b'', wait=2, n=1, good=b'K'):
    r = b''
    for tries in range(10):
        p.write(frame(cmd, number, data)); r = p.read(n, wait)
        if cmd == b'V' and len(r) == n or r == good: return r
        if r != b'N': time.sleep(.6)
        p.read(4096, .02)
    raise SystemExit(f'\n{cmd.decode()} {number:#x} failed ({r}), check the ' + ('flash or RAM' if r == b'F' else 'serial') + ' wiring')

def load(p, img):
    flash = knock(p); ram = flash == 'to ram'; print('no flash version, sending linux to the RAM' if ram else 'flash id ' + flash)
    if flash in ('000000', 'ffffff'): raise SystemExit('no answer from the flash, check the wiring')
    if not ram and (flash[4:6] < '14' or flash[4:6] > '1f'): raise SystemExit('the flash has to be at least 1 MB')
    img += b'\xff' * (-len(img) % 256); assert len(img) <= 1 << 20
    if not ram: print('erasing', flush=True); ask(p, b'E', len(img), wait=60)
    t = time.time()
    for a in range(0, len(img), 256):
        ask(p, b'W', a, img[a:a + 256])
        if a % 8192 == 0: print(f'\rwriting {a * 100 // len(img)}%', end='', flush=True)
    print(f'\rwriting 100%, took {time.time() - t:.0f} s')
    if ask(p, b'V', len(img), wait=30, n=8) != b'%08x' % zlib.crc32(img): raise SystemExit('wrong checksum, try again')
    print('checksum ok, booting'); p.write(frame(b'G', 0))

def term(p):
    print('ctrl-] exits, ctrl-\\ reboots the board\r', flush=True)
    old = termios.tcgetattr(0) if os.isatty(0) else None
    try:
        if old: tty.setraw(0)
        while True:
            for f in select.select([0, p.fd], [], [])[0]:
                d = os.read(f, 256)
                if f == 0:
                    if not d or b'\x1d' in d: return
                    p.write(d)
                elif not d: return
                else: os.write(1, d)
    finally:
        if old: termios.tcsetattr(0, termios.TCSADRAIN, old); print()

if __name__ == '__main__':
    if len(sys.argv) < 2: raise SystemExit(__doc__)
    p = Port(sys.argv[1]); what = sys.argv[2] if len(sys.argv) > 2 else 'load'
    if what == 'swd': knock(p); p.write(frame(b'S', 0)); print(p.read(60, 1).decode(errors='replace').strip())
    elif what == 'term': term(p)
    elif what in ('load', 'load-only'):
        load(p, open(here + '/../build/linux.img', 'rb').read())
        if what == 'load': term(p)
    else: raise SystemExit(__doc__)
