"""Read/write registers of an I2C device on the RP2354 codec bus (default Si5351 at 0x60).
Path: PC -> MCU console (USB console or H3 UART, command 'I') -> SWD -> RP RAM mailbox (g_i2c_req/g_i2c_res) -> RP I2C0.

Usage: python tools/si.py r <reg> [r <reg> ...] [w <reg> <val> ...]   (all hex)
       python tools/si.py --addr 44 r 01                                 other 7-bit address
"""
import argparse, os, re, subprocess, time
import serial
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import aifport


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NM = os.path.expanduser('~/.pico-sdk/toolchain/15_2_Rel1/bin/arm-none-eabi-nm')
CR = chr(13)

syms = {}
out = subprocess.run([NM, os.path.join(ROOT, 'RP2350', 'build', 'RP2350.elf')], capture_output=True, text=True).stdout
for line in out.splitlines():
    p = line.split()
    if len(p) == 3:
        syms[p[2]] = int(p[0], 16)
REQ = syms['g_i2c_req']

ap = argparse.ArgumentParser()
ap.add_argument('--port', default='auto', help='console port; default auto = the USB console (1209:A417/A418)')
ap.add_argument('--addr', default='60')
ap.add_argument('ops', nargs='+')
a = ap.parse_args()
a.port = aifport.resolve(a.port)
dev = int(a.addr, 16)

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


with serial.Serial(a.port, 115200, timeout=0.05) as ser:
    ser.write(CR.encode())
    time.sleep(0.2)
    ser.reset_input_buffer()
    ops, i = a.ops, 0
    while i < len(ops):
        rd = ops[i] == 'r'
        reg = int(ops[i + 1], 16)
        val = 0 if rd else int(ops[i + 2], 16)
        i += 2 if rd else 3
        word = (0xC0000000 if rd else 0x80000000) | (dev << 16) | (reg << 8) | val
        m = cmd(ser, 'I%08X%s%08X%s' % (REQ, CR, word, CR), RE_I)
        res = int(m.group(2), 16) if m else None
        if res is None or m.group(3) != '0':
            tag = 'no reply' if res is None else 'swd rc ' + m.group(3)
        elif res == 0xEEEE:
            tag = 'NACK'
        elif res & 0x100:
            tag = 'ok'
        else:
            tag = 'timeout'
        if rd:
            print('r %3d (0x%02X) = 0x%02X  [%s]' % (reg, reg, (res or 0) & 0xFF, tag))
        else:
            print('w %3d (0x%02X) <- 0x%02X  [%s]' % (reg, reg, val, tag))
