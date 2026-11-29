"""Flash the RP2354 through the CH32H417's UART console (SWD from PD0/PD1), ~4 s.
Needs the serial console on header H3 (USB-UART adapter, 115200) - the binary upload does not work over the
USB console. Over USB-C use: python tools/usbflash.py rp  (through the bootloader, a few seconds).
Usage: python tools/rpflash.py --port COMx RP2350/build/RP2350.bin"""
import argparse, struct, sys, time, zlib, serial
ap = argparse.ArgumentParser()
ap.add_argument('--port', required=True, help='UART console on H3, e.g. COM5')
ap.add_argument('--baud', type=int, default=115200)
ap.add_argument('image')
a = ap.parse_args()
img = open(a.image, 'rb').read()
crc = zlib.crc32(img) & 0xFFFFFFFF
print(f'{a.image}: {len(img)} bytes, crc32 0x{crc:08X}')
with serial.Serial(a.port, a.baud, timeout=0.1) as s:
    s.reset_input_buffer()
    s.write(b'F')
    off, buf, t0 = 0, b'', time.time()
    deadline = time.time() + 10
    while True:
        d = s.read(256)
        if d:
            buf += d
            deadline = time.time() + 15
        while b'\n' in buf:
            line, buf = buf.split(b'\n', 1)
            line = line.decode('utf-8', 'replace').strip()
            if line == 'RPFLASH READY':
                s.write(b'RPFW' + struct.pack('<II', len(img), crc))
            elif line == '#K':
                n = min(4096, len(img) - off)
                s.write(img[off:off + n]); off += n
                print(f'\r  {off * 100 // len(img):3d}%  {off}/{len(img)}', end='', flush=True)
            else:
                if off: print()
                print(line)
                if line.startswith('RPFLASH OK'):
                    print(f'done in {time.time() - t0:.1f} s'); sys.exit(0)
                if line.startswith('RPFLASH FAIL'):
                    sys.exit(1)
        if time.time() > deadline:
            print('\ntimeout waiting for the board'); sys.exit(2)
