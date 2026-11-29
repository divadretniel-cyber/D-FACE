"""Package a firmware release from the current build outputs.

  python tools/make_release.py              -> release/AIF-<version>/
  python tools/make_release.py --pages docs -> also docs/index.html (updater) + docs/firmware/latest.aifw
                                               for GitHub Pages ("Deploy from branch", folder /docs)

Build first: Boot/build_boot.sh, V3F/build_v3f.sh, V5F/build_v5f.sh, ninja -C RP2350/build.
The version comes from V3F/User/version.h (AIF_VERSION). The script checks that the V3F image
really contains that version string and that no image is older than its sources.

Output folder:
  AIF-<v>.aifw                    all application images (RP2354, V5F, V3F) - for the updater
  AIF-bootloader-<bv>.hex / .bin  first flash of a blank board (USB-UART, WCHISPTool), see INSTALL.md
  updater.html                    the web updater (Chrome / Edge, works from the local disk too)
  settings.html                   the settings page
  INSTALL.md
"""
import argparse, datetime, glob, os, re, shutil, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import aifw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
P = lambda *a: os.path.join(ROOT, *a)

IMAGES = {
    'v3f': (P('V3F', 'obj', 'CH32H417QEU_V3F.bin'), ['V3F/User/*.[chS]', 'Common/**/*.[chS]']),
    'v5f': (P('V5F', 'obj', 'CH32H417QEU_V5F.bin'), ['V5F/User/**/*.[chS]', 'Common/**/*.[chS]']),
    'rp':  (P('RP2350', 'build', 'RP2350.bin'),      ['RP2350/*.[ch]', 'RP2350/*.pio']),
}
BOOT = (P('Boot', 'obj', 'AIF_Boot.hex'), P('Boot', 'obj', 'AIF_Boot.bin'), ['Boot/User/*.[ch]'])


def define(path, name):
    m = re.search(rf'#define\s+{name}\s+(\S+)', open(path, encoding='utf-8').read())
    if not m:
        sys.exit(f'{name} not found in {path}')
    v = m.group(1)
    return v.strip('"') if v.startswith('"') else int(v.rstrip('uU'), 0)


def newest(patterns):
    files = [f for p in patterns for f in glob.glob(P(p), recursive=True)]
    return max(files, key=os.path.getmtime) if files else None


def check_fresh(name, image, patterns, errors):
    if not os.path.exists(image):
        errors.append(f'{name}: {os.path.relpath(image, ROOT)} missing - build it first')
        return
    src = newest(patterns)
    if src and os.path.getmtime(src) > os.path.getmtime(image):
        errors.append(f'{name}: {os.path.relpath(src, ROOT)} is newer than {os.path.relpath(image, ROOT)} - rebuild')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default=P('release'))
    ap.add_argument('--pages', help='also write the GitHub Pages folder (e.g. docs)')
    ap.add_argument('--force', action='store_true', help='package even if images look stale')
    a = ap.parse_args()

    version = define(P('V3F', 'User', 'version.h'), 'AIF_VERSION')
    boot_ver = define(P('Boot', 'User', 'main.c'), 'BOOT_VERSION')
    bf = P('V3F', 'User', 'bootflag.h')
    layout = {'v3f': (define(bf, 'APP_V3F_ADDR'), define(bf, 'APP_V3F_SIZE')),
              'v5f': (define(bf, 'APP_V5F_ADDR'), define(bf, 'APP_V5F_SIZE'))}

    errors = []
    for n, (img, pats) in IMAGES.items():
        check_fresh(n.upper(), img, pats, errors)
    check_fresh('bootloader', BOOT[0], BOOT[2], errors)
    imgs = {n: open(img, 'rb').read() for n, (img, _) in IMAGES.items() if os.path.exists(img)}
    if 'v3f' in imgs and version.encode() + b' (' not in imgs['v3f']:
        errors.append(f'V3F image does not contain version "{version}" - rebuild V3F after editing version.h')
    for k in ('v3f', 'v5f'):
        if k in imgs:
            if len(imgs[k]) > layout[k][1]:
                errors.append(f'{k.upper()}: {len(imgs[k])} bytes do not fit the {layout[k][1] // 1024} KB area')
            if (imgs[k][0] & 0x7F) != 0x6F:
                errors.append(f'{k.upper()}: first instruction is not a JAL - not a WCH startup image?')
    if errors:
        print('\n'.join('  ' + e for e in errors))
        if not a.force:
            sys.exit('release NOT built (use --force to override the freshness checks)')

    out = os.path.join(a.out, f'AIF-{version}')
    os.makedirs(out, exist_ok=True)
    # build time = newest image, not "now": re-packaging unchanged images gives a byte-identical bundle
    newest_img = max(os.path.getmtime(img) for img, _ in IMAGES.values() if os.path.exists(img))
    built = datetime.datetime.fromtimestamp(newest_img).replace(microsecond=0).isoformat()
    bundle = os.path.join(out, f'AIF-{version}.aifw')
    hdr = aifw.write(bundle, version, built, layout, imgs)
    aifw.read(bundle)                                       # round-trip self-check
    shutil.copy(BOOT[0], os.path.join(out, f'AIF-bootloader-{boot_ver}.hex'))
    shutil.copy(BOOT[1], os.path.join(out, f'AIF-bootloader-{boot_ver}.bin'))
    for f in ('updater.html', 'settings.html'):
        shutil.copy(P('tools', f), os.path.join(out, f))
    shutil.copy(P('INSTALL.md'), os.path.join(out, 'INSTALL.md'))

    print(f'release {version} -> {os.path.relpath(out, ROOT)}')
    for e in hdr['images']:
        print(f'  {e["name"]:4s} {e["size"]:7d} B  crc32 {e["crc32"]:08X}')
    print(f'  bootloader {boot_ver}: {os.path.getsize(BOOT[1])} B')

    if a.pages:
        pages = P(a.pages)
        os.makedirs(os.path.join(pages, 'firmware'), exist_ok=True)
        shutil.copy(P('tools', 'updater.html'), os.path.join(pages, 'index.html'))
        shutil.copy(P('tools', 'settings.html'), os.path.join(pages, 'settings.html'))
        shutil.copy(bundle, os.path.join(pages, 'firmware', 'latest.aifw'))
        shutil.copy(bundle, os.path.join(pages, 'firmware', os.path.basename(bundle)))
        print(f'pages -> {os.path.relpath(pages, ROOT)} (index.html loads firmware/latest.aifw)')


if __name__ == '__main__':
    main()
