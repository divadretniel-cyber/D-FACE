"""PCM3168A slot-mapping check without a scope.
Silences one DAC channel at a time (RP variable g_dac_chmask, written over SWD via the MCU console 'W'),
then reads the DAC zero flags (reg 69 = ZERO8..1) through the I2C mailbox. Correct TDM decoding means
exactly bit n-1 is set when only channel n is silent.

Usage: python tools/dacmap.py [--port auto|COMx]
"""
import argparse, os, re, subprocess, time
import serial
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import aifport


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NM = os.path.expanduser('~/.pico-sdk/toolchain/15_2_Rel1/bin/arm-none-eabi-nm')
CR = '\r'

syms = {}
for line in subprocess.run([NM, os.path.join(ROOT, 'RP2350', 'build', 'RP2350.elf')],
                           capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3:
        syms[p[2]] = int(p[0], 16)
MASK, REQ = syms['g_dac_chmask'], syms['g_i2c_req']

ap = argparse.ArgumentParser()
ap.add_argument('--port', default='auto', help='console port; default auto = the USB console (1209:A417/A418)')
a = ap.parse_args()
a.port = aifport.resolve(a.port)

RE_W = re.compile(r'W 0x[0-9A-F]{8} = 0x[0-9A-F]{8} -> rc (-?\d+)')
RE_I = re.compile(r'I2C> ([0-9A-F]{8}) ([0-9A-F]{8}) rc=(-?[0-9]+)')


def cmd(ser, text, until, timeout=4.0):
    ser.write(text.encode())
    buf, t0 = '', time.time()
    while time.time() - t0 < timeout:
        buf += ser.read(4096).decode('latin1')
        m = until.search(buf)
        if m:
            return m
    return None


def set_mask(ser, m):
    r = cmd(ser, 'W%08X%s%08X%s' % (MASK, CR, m, CR), RE_W)
    return r is not None and r.group(1) == '0'


def zero_flags(ser):
    word = 0xC0000000 | (0x44 << 16) | (69 << 8)
    r = cmd(ser, 'I%08X%s%08X%s' % (REQ, CR, word, CR), RE_I)
    if not r or r.group(3) != '0':
        return None
    res = int(r.group(2), 16)
    return res & 0xFF if res & 0x100 and res != 0xEEEE else None


with serial.Serial(a.port, 115200, timeout=0.05) as ser:
    ser.write(CR.encode())
    time.sleep(0.2)
    ser.reset_input_buffer()
    ok = True
    for m, label in [(0xFF, 'all on'), (0x00, 'all silent')] + [(0xFF & ~(1 << n), 'ch%d silent' % (n + 1)) for n in range(8)]:
        if not set_mask(ser, m):
            print('SWD write failed'); ok = False; break
        time.sleep(0.4)                      # zero detect needs 1024 samples (21 ms) + margin
        z = zero_flags(ser)
        want = (~m) & 0xFF
        good = z == want
        ok &= good
        print('%-11s mask %02X -> ZERO flags %s (expect %02X) %s' % (label, m, 'n/a' if z is None else '%02X' % z, want, 'OK' if good else 'MISMATCH'))
    set_mask(ser, 0xFF)
    print('RESULT:', 'slot mapping correct' if ok else 'FAILED')
