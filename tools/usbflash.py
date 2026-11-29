"""Flash the Audio Interface over USB-C through the USB bootloader (Boot/).

The bootloader shows up as a USB virtual COM port (VID 1209, PID A419 - B007 on boards with a bootloader from before 2026-11-29 -,
"AudioIF Bootloader").
Enter it from the GUI (Settings -> Update -> press), from the console ('B'), by holding the
encoder button at power-up, or automatically when no valid application is present.

Usage:
  python tools/usbflash.py all               V3F + V5F + RP images from the build folders
  python tools/usbflash.py v3f [file.bin]    V3F application (default V3F/obj/CH32H417QEU_V3F.bin)
  python tools/usbflash.py v5f [file.bin]    V5F application (default V5F/obj/CH32H417QEU_V5F.bin)
  python tools/usbflash.py rp  [file.bin]    RP2354 firmware (default RP2350/build/RP2350.bin)
  python tools/usbflash.py bundle AIF-x.y.z.aifw   a release bundle (tools/make_release.py), all images
  python tools/usbflash.py info
Bundle install order: the V3F app is invalidated first (its first page erased), then RP, V5F and
V3F are written - an interruption anywhere leaves the board in the bootloader ("No valid app").
Options: --console COMx   console port to send 'B' on (default: found automatically, 1209:A417/A418)
         --no-reset       stay in the bootloader afterwards
"""
import argparse, os, struct, sys, time, zlib
import serial
import serial.tools.list_ports
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import aifw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULTS = {
    'v3f': os.path.join(ROOT, 'V3F', 'obj', 'CH32H417QEU_V3F.bin'),
    'v5f': os.path.join(ROOT, 'V5F', 'obj', 'CH32H417QEU_V5F.bin'),
    'rp':  os.path.join(ROOT, 'RP2350', 'build', 'RP2350.bin'),
}
VID = 0x1209
PIDS_BOOT = (0xA419, 0xB007)                    # A419 = current bootloader, B007 = bootloaders before 2026-11-29
STATUS = {0: 'ok', 1: 'unknown command', 2: 'bad address/length', 3: 'flash error', 4: 'verify error', 5: 'RP error'}
CHUNK = 4096


class BootError(Exception):
    pass


def find_port():
    for p in serial.tools.list_ports.comports():
        if p.vid == VID and p.pid in PIDS_BOOT:
            return p.device
    return None


class Boot:
    def __init__(self, port):
        for attempt in range(120):                  # Windows lists the port before usbser is ready (up to ~30 s)
            try:
                self.s = serial.Serial(port, 115200, timeout=1)
                break
            except serial.SerialException:
                if attempt == 119:
                    raise
                time.sleep(0.25)
        self.s.reset_input_buffer()

    def cmd(self, cmd, payload=b'', timeout=10.0):
        self.s.reset_input_buffer()                 # drop stale/duplicated replies of earlier commands
        self.s.write(b'UP' + bytes([cmd, 0]) + struct.pack('<I', len(payload)) + payload)
        self.s.timeout = timeout
        for _ in range(4):                          # skip replies that belong to another command
            hdr = self.s.read(8)
            if len(hdr) != 8 or hdr[:2] != b'up':
                raise BootError(f'cmd 0x{cmd:02X}: bad/no reply {hdr!r}')
            n = struct.unpack('<I', hdr[4:8])[0]
            data = self.s.read(n) if n else b''
            if hdr[2] == cmd:
                break
            self.skipped = getattr(self, 'skipped', 0) + 1
        else:
            raise BootError(f'cmd 0x{cmd:02X}: no matching reply')
        if hdr[3] != 0:
            raise BootError(f'cmd 0x{cmd:02X}: {STATUS.get(hdr[3], hdr[3])}')
        return data

    def hello(self):
        d = self.cmd(0x01)
        if d[:8] != b'AIFBOOT1':
            raise BootError(f'unexpected HELLO reply {d!r}')
        page, a3, s3, a5, s5 = struct.unpack('<5I', d[8:28])
        return {'page': page, 'v3f': (a3, s3), 'v5f': (a5, s5)}

    def flash_app(self, name, img, addr, size, page):
        if len(img) > size:
            raise BootError(f'{name}: image {len(img)} bytes > area {size}')
        img = img + b'\xff' * (-len(img) % 256)
        erase = (len(img) + page - 1) // page * page
        t0 = time.time()
        print(f'{name}: {len(img)} bytes -> 0x{addr:05X}, erase {erase // 1024} KB')
        self.cmd(0x02, struct.pack('<II', addr, erase), timeout=30)
        offs = list(range(0, len(img), CHUNK))
        for i, o in enumerate(offs[1:] + offs[:1]):   # first chunk last: the app only becomes valid at the end
            self.cmd(0x03, struct.pack('<I', addr + o) + img[o:o + CHUNK])
            print(f'\r  written {(i + 1) * 100 // len(offs):3d}%', end='', flush=True)
        crc = struct.unpack('<I', self.cmd(0x04, struct.pack('<II', addr, len(img)), timeout=30))[0]
        want = zlib.crc32(img) & 0xFFFFFFFF
        print(f'\r  crc 0x{crc:08X} (want 0x{want:08X}) {"OK" if crc == want else "MISMATCH"} in {time.time() - t0:.1f} s')
        if crc != want:
            raise BootError(f'{name}: CRC mismatch')

    def flash_rp(self, img):
        img = img + b'\xff' * (-len(img) % 256)
        t0 = time.time()
        print(f'RP2354: {len(img)} bytes over SWD')
        self.cmd(0x10, struct.pack('<I', len(img)), timeout=60)
        try:
            for o in range(0, len(img), CHUNK):
                self.cmd(0x11, struct.pack('<I', o) + img[o:o + CHUNK], timeout=20)
                print(f'\r  written {min(o + CHUNK, len(img)) * 100 // len(img):3d}%', end='', flush=True)
            crc = struct.unpack('<I', self.cmd(0x12, struct.pack('<I', len(img)), timeout=30))[0]
            want = zlib.crc32(img) & 0xFFFFFFFF
            print(f'\r  crc 0x{crc:08X} (want 0x{want:08X}) {"OK" if crc == want else "MISMATCH"} in {time.time() - t0:.1f} s')
            if crc != want:
                raise BootError('RP2354: CRC mismatch')
        finally:
            self.cmd(0x13, timeout=10)

    def reset(self):
        try:
            self.cmd(0x05, timeout=3)
        except (BootError, serial.SerialException):
            pass                                # the device may drop off USB before the reply arrives
        self.s.close()


def open_boot(console):
    port = find_port()
    if not port and not console:                    # the running app's USB console (1209:A417, A418 = network mode)
        for p in serial.tools.list_ports.comports():
            if p.vid == 0x1209 and p.pid in (0xA417, 0xA418):
                console = p.device
    if not port and console:
        print(f'bootloader not found, sending B on {console} ...')
        try:
            with serial.Serial(console, 115200, timeout=0.5, write_timeout=1) as c:
                c.write(b'B')
        except serial.SerialException:
            pass                        # the USB console vanishes as the device restarts into the bootloader
        for _ in range(40):
            time.sleep(0.25)
            port = find_port()
            if port:
                break
        time.sleep(0.5)
    if not port:
        sys.exit('bootloader not found (USB VID 1209 / PID A419 or B007). Enter it from the GUI (Settings -> Update), '
                 'the console (B), or hold the encoder button while powering up.')
    print(f'bootloader on {port}')
    return Boot(port)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('what', choices=['all', 'v3f', 'v5f', 'rp', 'bundle', 'info'])
    ap.add_argument('file', nargs='?')
    ap.add_argument('--console', help='MCU console port to send B on (default: the USB console, found automatically)')
    ap.add_argument('--no-reset', action='store_true')
    a = ap.parse_args()

    bundle = None
    if a.what == 'bundle':
        if not a.file:
            sys.exit('usage: usbflash.py bundle AIF-x.y.z.aifw')
        try:
            bundle = aifw.read(a.file)
        except (OSError, ValueError) as e:
            sys.exit(f'{a.file}: {e}')
        print(f'bundle {bundle[0]["version"]} (built {bundle[0]["built"]}): '
              + ', '.join(f'{e["name"]} {e["size"]} B' for e in bundle[0]['images']))

    b = open_boot(a.console)
    try:
        info = b.hello()
        print(f'  page {info["page"]} B, V3F 0x{info["v3f"][0]:05X}/{info["v3f"][1] // 1024} KB, '
              f'V5F 0x{info["v5f"][0]:05X}/{info["v5f"][1] // 1024} KB')
        if a.what == 'info':
            return
        if bundle:
            hdr, imgs = bundle
            for k in ('v3f', 'v5f'):
                if k in imgs and tuple(hdr['layout'][k]) != tuple(info[k]):
                    raise BootError(f'{k.upper()} was built for 0x{hdr["layout"][k][0]:05X} but the bootloader '
                                    f'has 0x{info[k][0]:05X} - update the bootloader first (tools/bootflash.py)')
            if 'v3f' in imgs:                   # invalidate the app: from here on, any interruption -> bootloader
                print('V3F: invalidating the application (first page)')
                b.cmd(0x02, struct.pack('<II', info['v3f'][0], info['page']), timeout=30)
            for k in aifw.ORDER:
                if k not in imgs:
                    continue
                if k == 'rp':
                    b.flash_rp(imgs[k])
                else:
                    b.flash_app(k.upper(), imgs[k], *info[k], info['page'])
            if not a.no_reset:
                print('restarting')
                b.reset()
            return
        jobs = ['v3f', 'v5f', 'rp'] if a.what == 'all' else [a.what]
        for j in jobs:
            path = a.file if (a.file and a.what != 'all') else DEFAULTS[j]
            img = open(path, 'rb').read()
            if j == 'rp':
                b.flash_rp(img)
            else:
                addr, size = info[j]
                b.flash_app(j.upper(), img, addr, size, info['page'])
        if not a.no_reset:
            print('restarting')
            b.reset()
    except BootError as e:
        sys.exit(f'FAILED: {e}')


if __name__ == '__main__':
    main()
