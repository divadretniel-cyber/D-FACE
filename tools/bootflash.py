"""Replace the USB bootloader (flash 0x0000-0x7FFF) through the running application's console
(command 'X'), without the WCH-Link SWD wires. The application receives and CRC-checks the whole
image before it erases anything.

Usage: python tools/bootflash.py [--port auto|COMx] [Boot/obj/AIF_Boot.bin]   (auto = the USB console)
"""
import argparse, os, struct, sys, time, zlib, serial
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import aifport


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ap = argparse.ArgumentParser()
ap.add_argument('--port', default='auto', help='console port; default auto = the USB console (1209:A417/A418)')
ap.add_argument('image', nargs='?', default=os.path.join(ROOT, 'Boot', 'obj', 'AIF_Boot.bin'))
a = ap.parse_args()
a.port = aifport.resolve(a.port)
img = open(a.image, 'rb').read()
crc = zlib.crc32(img) & 0xFFFFFFFF
print(f'{a.image}: {len(img)} bytes, crc32 0x{crc:08X}')
if len(img) > 0x8000:
    sys.exit('image larger than the 32 KB bootloader area')

with serial.Serial(a.port, 115200, timeout=0.1) as s:
    s.reset_input_buffer()
    s.write(b'X')
    off, buf, t0, deadline = 0, b'', time.time(), time.time() + 10
    while True:
        d = s.read(256)
        if d:
            buf += d
            deadline = time.time() + 15
        while b'\n' in buf:
            line, buf = buf.split(b'\n', 1)
            line = line.decode('utf-8', 'replace').strip()
            if line == 'BLFLASH READY':
                s.write(b'BLFW' + struct.pack('<II', len(img), crc))
            elif line == '#K':
                n = min(4096, len(img) - off)
                s.write(img[off:off + n])
                off += n
                print(f'\r  {off * 100 // len(img):3d}%  {off}/{len(img)}', end='', flush=True)
            elif line.startswith('BLFLASH') or line.startswith('crc'):
                if off:
                    print()
                    off = 0
                print(line)
                if line.startswith('BLFLASH OK'):
                    print(f'done in {time.time() - t0:.1f} s'); sys.exit(0)
                if line.startswith('BLFLASH FAIL'):
                    sys.exit(1)
        if time.time() > deadline:
            print('\ntimeout waiting for the board'); sys.exit(2)
