"""Send keys to the board console and print what comes back.
Usage: python tools/term.py [--port auto | COMx] [--secs 3] [keys ...]
--port auto (default) = the app's USB console (1209:A417, or A418 in network-audio mode).
Each key argument is sent as-is, with a 0.3 s gap ('\r' allowed)."""
import argparse, time, serial
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import aifport

ap = argparse.ArgumentParser()
ap.add_argument('--port', default='auto', help='console port; default auto = the USB console (1209:A417/A418)')
ap.add_argument('--baud', type=int, default=115200)
ap.add_argument('--secs', type=float, default=3.0)
ap.add_argument('keys', nargs='*')
a = ap.parse_args()
a.port = aifport.resolve(a.port)
with serial.Serial(a.port, a.baud, timeout=0.05) as s:
    def pump(t):
        end = time.time() + t
        while time.time() < end:
            d = s.read(4096)
            if d:
                print(d.decode('utf-8', 'replace'), end='', flush=True)
    pump(0.3)
    for k in a.keys:
        s.write(k.encode().decode('unicode_escape').encode('latin1'))
        pump(0.3)
    pump(a.secs)
