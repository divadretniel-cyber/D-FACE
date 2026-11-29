"""Send keys to the board console and print what comes back.
Usage: python tools/term.py [--port COM14 | auto] [--secs 3] [keys ...]
--port auto = the app's USB console (1209:A417, or A418 in network-audio mode).
Each key argument is sent as-is, with a 0.3 s gap ('\r' allowed)."""
import argparse, time, serial
ap = argparse.ArgumentParser()
ap.add_argument('--port', default='COM14')
ap.add_argument('--baud', type=int, default=115200)
ap.add_argument('--secs', type=float, default=3.0)
ap.add_argument('keys', nargs='*')
a = ap.parse_args()
if a.port == 'auto':
    import serial.tools.list_ports
    ports = [p.device for p in serial.tools.list_ports.comports() if p.vid == 0x1209 and p.pid in (0xA417, 0xA418)]
    if not ports:
        raise SystemExit('no USB console (1209:A417/A418) found')
    a.port = ports[0]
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
