#!/usr/bin/env python3
"""Apply an IPS, UPS or BPS romhack patch to the user's own ROM (own code,
from the public format descriptions). Checks the source, target and patch
CRC32 values that UPS and BPS store, so a wrong base ROM is refused.

Usage: romhack_patch.py patch.{ips,ups,bps} base.gba out.gba
       (a .zip: the first .ips/.ups/.bps inside it)
"""
import io
import sys
import zipfile
import zlib


def crc(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def varint(p, i):
    """UPS/BPS number: 7 bits per byte, the last byte has bit 7 set."""
    v, shift = 0, 1
    while True:
        x = p[i]
        i += 1
        v += (x & 0x7F) * shift
        if x & 0x80:
            return v, i
        shift <<= 7
        v += shift


def footer(p, src, out, kind):
    s_crc, t_crc, p_crc = (int.from_bytes(p[-12 + 4 * k:len(p) - 8 + 4 * k], 'little') for k in range(3))
    if crc(p[:-4]) != p_crc:
        sys.exit(f'{kind}: the patch file is damaged (crc {crc(p[:-4]):08x}, want {p_crc:08x})')
    if crc(src) != s_crc:
        sys.exit(f'{kind}: wrong base ROM (crc {crc(src):08x}, the patch wants {s_crc:08x})')
    if crc(out) != t_crc:
        sys.exit(f'{kind}: result crc {crc(out):08x}, want {t_crc:08x}')


def ips(p, src):
    out = bytearray(src)
    i = 5
    while p[i:i + 3] != b'EOF':
        off = int.from_bytes(p[i:i + 3], 'big')
        n = int.from_bytes(p[i + 3:i + 5], 'big')
        i += 5
        if n:
            data = p[i:i + n]
            i += n
        else:                                   # run of one value
            n = int.from_bytes(p[i:i + 2], 'big')
            data = p[i + 2:i + 3] * n
            i += 3
        if off + n > len(out):
            out.extend(b'\0' * (off + n - len(out)))
        out[off:off + n] = data
    if len(p) >= i + 6:                         # optional truncation
        del out[int.from_bytes(p[i + 3:i + 6], 'big'):]
    return bytes(out)


def ups(p, src):
    i = 4
    s_size, i = varint(p, i)
    t_size, i = varint(p, i)
    if len(src) != s_size:
        sys.exit(f'UPS: base ROM size {len(src)}, the patch wants {s_size}')
    out = bytearray(src[:t_size].ljust(t_size, b'\0'))
    pos, end = 0, len(p) - 12
    while i < end:
        skip, i = varint(p, i)
        pos += skip
        while True:                             # XOR bytes up to a zero byte
            x = p[i]
            i += 1
            if x == 0:
                pos += 1
                break
            if pos < t_size:
                out[pos] = (src[pos] if pos < len(src) else 0) ^ x
            pos += 1
    out = bytes(out)
    footer(p, src, out, 'UPS')
    return out


def bps(p, src):
    i = 4
    s_size, i = varint(p, i)
    t_size, i = varint(p, i)
    m_size, i = varint(p, i)
    i += m_size                                 # metadata (text)
    if len(src) != s_size:
        sys.exit(f'BPS: base ROM size {len(src)}, the patch wants {s_size}')
    out = bytearray(t_size)
    o = s_rel = t_rel = 0
    end = len(p) - 12
    while i < end:
        d, i = varint(p, i)
        cmd, n = d & 3, (d >> 2) + 1
        if cmd == 0:                            # source read (same offset)
            out[o:o + n] = src[o:o + n]
        elif cmd == 1:                          # target read (bytes in the patch)
            out[o:o + n] = p[i:i + n]
            i += n
        else:
            d, i = varint(p, i)
            delta = -(d >> 1) if d & 1 else d >> 1
            if cmd == 2:                        # source copy
                s_rel += delta
                out[o:o + n] = src[s_rel:s_rel + n]
                s_rel += n
            else:                               # target copy (can overlap: byte by byte)
                t_rel += delta
                for k in range(n):
                    out[o + k] = out[t_rel + k]
                t_rel += n
        o += n
    out = bytes(out)
    footer(p, src, out, 'BPS')
    return out


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    patch_path, base_path, out_path = sys.argv[1:]
    p = open(patch_path, 'rb').read()
    if p[:2] == b'PK':
        z = zipfile.ZipFile(io.BytesIO(p))
        names = [n for n in z.namelist() if n.lower().endswith(('.ips', '.ups', '.bps'))]
        if not names:
            sys.exit('zip: no .ips/.ups/.bps inside')
        print('zip:', names[0])
        p = z.read(names[0])
    src = open(base_path, 'rb').read()
    kinds = {b'PATCH': ips, b'UPS1': ups, b'BPS1': bps}
    fn = next((f for k, f in kinds.items() if p.startswith(k)), None)
    if not fn:
        sys.exit('unknown patch format (want IPS, UPS or BPS)')
    out = fn(p, src)
    open(out_path, 'wb').write(out)
    print(f'{fn.__name__.upper()}: {out_path} {len(out)} bytes crc {crc(out):08x} title {out[0xA0:0xAC]!r} code {out[0xAC:0xB0]!r}')


if __name__ == '__main__':
    main()
