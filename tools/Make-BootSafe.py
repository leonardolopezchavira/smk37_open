#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
"""Cut an SMK37 .fwsc package down to the part after the boot area.

The Open package's flash.bin starts at Flash address 0 and carries its own
boot program (uboot.boot) and boot settings in the first 16 KiB. Writing it
whole replaces a third-party bootloader such as m-bootloader. This tool
writes flash.bin from 0x4000 onwards to a separate file, to be written at
Flash address 0x4000 with a raw Flash tool, leaving the boot area alone.

It checks the package and the application area before writing anything:
package header and directory CRCs, the flash.bin CRC, and every application
record (app_area_head, app.bin, cfg_tool.bin) against its contents.

Usage: Make-BootSafe.py PACKAGE.fwsc [OUTPUT.bin]
"""
import sys

AREA = 0x4000
PUBLIC_CODE = 0x980F


def crc16(data):
    c = 0
    for x in data:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def decode(data, key=0xFFFF):
    out = bytearray(data)
    for i in range(len(out)):
        out[i] ^= key & 255
        key = ((key << 1) ^ (0x1021 if key & 0x8000 else 0)) & 0xFFFF
    return bytes(out)


def le(data, at, n):
    return int.from_bytes(data[at:at + n], 'little')


def fail(text):
    sys.exit('error: ' + text)


def unpack(raw):
    """Returns (identity, flash.bin). Open packages use 20 identity slots,
    production Pro V16 uses 36; the header CRC decides."""
    for markers in (20, 36):
        if len(raw) < markers * 48 + 64:
            continue
        image, identity = bytearray(), ''
        for i in range(markers):
            image += raw[i * 48:i * 48 + 47]
            m = raw[i * 48 + 47]
            if m != 125:
                identity += chr((m - i - 1) & 255)
        image += raw[markers * 48:]
        head = decode(image[:64])
        if le(head, 0, 2) != crc16(head[2:]) or le(head, 4, 4) != len(image):
            continue
        if head[16:22] != b'AC791N':
            fail('not an AC791N package')
        count = le(head, 8, 2)
        table = image[64:64 + count * 80]
        if crc16(table) != le(head, 2, 2):
            fail('package directory CRC')
        for i in range(count):
            e = decode(table[i * 80:i * 80 + 80])
            if le(e, 0, 2) != 0:
                continue
            off, size = le(e, 8, 4), le(e, 12, 4)
            flash = bytes(image[off:off + size])
            if len(flash) != size or crc16(flash) != le(e, 4, 2):
                fail('flash.bin CRC')
            return identity, flash
        fail('package has no flash.bin')
    fail('not an SMK37 .fwsc package')


def record(flash, at, key):
    r = decode(flash[at:at + 32], key)
    if le(r, 0, 2) != crc16(r[2:]):
        fail('record header CRC at 0x%x' % at)
    return {'name': r[16:28].split(b'\0')[0].decode('ascii', 'replace'), 'crc': le(r, 2, 2),
            'address': le(r, 4, 4), 'size': le(r, 8, 4)}


def check_application(flash):
    if len(flash) <= AREA + 0x120 or len(flash) % 4096:
        fail('flash.bin too small or not 4 KiB aligned')
    head = record(flash, AREA, PUBLIC_CODE)
    if head['name'] != 'app_area_hea':  # 12-byte name field
        fail('no application area at 0x4000')
    size = head['size']
    if AREA + size + 64 > len(flash):
        fail('application area larger than flash.bin')
    plain = b''.join(decode(flash[AREA + p:AREA + min(p + 32, size + 64)], PUBLIC_CODE ^ (p >> 2))
                     for p in range(0, size + 64, 32))
    if crc16(plain[32:size]) != head['crc']:
        fail('application area CRC')
    files = {}
    for slot in range(1, 8):
        r = record(flash, AREA + 32 * slot, PUBLIC_CODE ^ (8 * slot))
        files[r['name']] = r
    for name in ('app.bin', 'cfg_tool.bin'):
        r = files.get(name)
        if not r or r['address'] + r['size'] > size or crc16(plain[r['address']:r['address'] + r['size']]) != r['crc']:
            fail(name + ' CRC')
    return head, files


def main(argv):
    if len(argv) not in (2, 3):
        sys.exit(__doc__)
    identity, flash = unpack(open(argv[1], 'rb').read())
    boot = record(flash, 32, 0xFFFF)
    if boot['name'] != 'uboot.boot' or boot['address'] + boot['size'] > AREA:
        fail('unexpected boot area')
    head, files = check_application(flash)
    output = argv[2] if len(argv) == 3 else argv[1].rsplit('.', 1)[0] + '_APP_AT_0x4000.bin'
    with open(output, 'wb') as f:
        f.write(flash[AREA:])
    print('package       %s' % identity)
    print('application   %d bytes (app.bin %d, entry 0x%08x)' % (head['size'], files['app.bin']['size'], head['address']))
    print('written       %s' % output)
    print('flash at      0x%05x, %d bytes (0x%05x..0x%05x); boot area 0x00000..0x%05x untouched'
          % (AREA, len(flash) - AREA, AREA, len(flash), AREA))


if __name__ == '__main__':
    main(sys.argv)
