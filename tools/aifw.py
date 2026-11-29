"""AIFW firmware bundle: one file with all images of a release (V3F, V5F, RP2354).

Layout (little endian):
  0   4  "AIFW"
  4   4  header length H (bytes of JSON)
  8   H  JSON header, UTF-8
  ...    zero padding to a multiple of 4
  ...    image data, at the offsets given in the header

JSON header:
  {"format": 1, "product": "aif-big", "version": "0.9.0", "built": "2026-11-23T12:00:00",
   "layout": {"v3f": [addr, size], "v5f": [addr, size]},   # what the images were linked for
   "images": [{"name": "rp"|"v5f"|"v3f", "offset": o, "size": n, "crc32": c}, ...]}

offset is from the start of the file; crc32 is zlib's CRC-32 of the image bytes. The updaters
(tools/updater.html, tools/usbflash.py bundle) refuse a bundle whose layout differs from what the
bootloader reports in HELLO - a V5F linked for 0x48000 must never be written to an old layout.
"""
import json, struct, zlib

MAGIC = b'AIFW'
FORMAT = 1
PRODUCT = 'aif-big'
ORDER = ('rp', 'v5f', 'v3f')        # install order, see install_plan in usbflash.py / updater.html


def write(path, version, built, layout, images):
    """images: dict name -> bytes (names from ORDER)."""
    names = [n for n in ORDER if n in images]
    hdr = {'format': FORMAT, 'product': PRODUCT, 'version': version, 'built': built,
           'layout': {k: list(v) for k, v in layout.items()}, 'images': []}
    # offsets depend on the header length, which depends on the offsets: iterate until stable
    hlen = 0
    for _ in range(5):
        off = (8 + hlen + 3) & ~3
        hdr['images'] = []
        for n in names:
            d = images[n]
            hdr['images'].append({'name': n, 'offset': off, 'size': len(d), 'crc32': zlib.crc32(d) & 0xFFFFFFFF})
            off = (off + len(d) + 3) & ~3
        js = json.dumps(hdr, separators=(',', ':')).encode()
        if len(js) == hlen:
            break
        hlen = len(js)
    out = bytearray(MAGIC + struct.pack('<I', len(js)) + js)
    for e, n in zip(hdr['images'], names):
        out += b'\0' * (e['offset'] - len(out))
        out += images[n]
    out += b'\0' * (-len(out) % 4)
    with open(path, 'wb') as f:
        f.write(out)
    return hdr


def read(path):
    """-> (header dict, {name: bytes}). Raises ValueError on a damaged or foreign file."""
    data = open(path, 'rb').read()
    if data[:4] != MAGIC:
        raise ValueError('not an AIFW firmware bundle')
    hlen = struct.unpack('<I', data[4:8])[0]
    hdr = json.loads(data[8:8 + hlen].decode())
    if hdr.get('format') != FORMAT or hdr.get('product') != PRODUCT:
        raise ValueError(f'unsupported bundle (format {hdr.get("format")}, product {hdr.get("product")})')
    imgs = {}
    for e in hdr['images']:
        d = data[e['offset']:e['offset'] + e['size']]
        if len(d) != e['size'] or (zlib.crc32(d) & 0xFFFFFFFF) != e['crc32']:
            raise ValueError(f'image {e["name"]}: damaged (CRC mismatch)')
        imgs[e['name']] = d
    return hdr, imgs
