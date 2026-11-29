"""Set the RP DAC test-tone level (all channels) in dBFS, via SWD (MCU console 'W' -> RP g_dac_amp).
Usage: python tools/daclevel.py -3        (default after boot: -12)
"""
import argparse, os, re, subprocess, time
import serial
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import aifport


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NM = os.path.expanduser('~/.pico-sdk/toolchain/15_2_Rel1/bin/arm-none-eabi-nm')
syms = {}
for line in subprocess.run([NM, os.path.join(ROOT, 'RP2350', 'build', 'RP2350.elf')],
                           capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3:
        syms[p[2]] = int(p[0], 16)

ap = argparse.ArgumentParser()
ap.add_argument('dbfs', type=float)
ap.add_argument('--port', default='auto', help='console port; default auto = the USB console (1209:A417/A418)')
a = ap.parse_args()
a.port = aifport.resolve(a.port)
if a.dbfs > 0:
    raise SystemExit('level must be <= 0 dBFS')
amp = min(0x7FFFFF, int(round(0x7FFFFF * 10 ** (a.dbfs / 20))))

with serial.Serial(a.port, 115200, timeout=0.05) as ser:
    ser.write(b'\r'); time.sleep(0.2); ser.reset_input_buffer()
    ser.write(('W%08X\r%08X\r' % (syms['g_dac_amp'], amp)).encode())
    buf, t0 = '', time.time()
    while time.time() - t0 < 4 and 'readback' not in buf:
        buf += ser.read(4096).decode('latin1')
    m = re.search(r'rc (-?\d+), readback 0x([0-9A-F]{8})', buf)
    ok = m and m.group(1) == '0' and int(m.group(2), 16) == amp
    print('%.1f dBFS -> peak 0x%06X: %s' % (a.dbfs, amp, 'OK' if ok else 'FAILED ' + buf.strip()))
