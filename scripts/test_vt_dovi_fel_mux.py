#!/usr/bin/env python3
"""Join a base layer, an enhancement layer and RPUs into one profile 7 HEVC
stream (Annex B), as a UHD Blu-ray remux carries it: each access unit is the
base layer's NAL units, then the enhancement layer's, each inside an UNSPEC63
NAL unit (0x7E 0x01 + the layer's NAL unit), then the RPU (UNSPEC62) last.

Both layers must be encoded with an access unit delimiter before each
picture and the same picture structure (test_vt_dovi_fel.sh: x265 --aud,
fixed B-frames, closed GOPs). RPUs go in decode order.

Usage: test_vt_dovi_fel_mux.py bl.hevc el.hevc rpus.bin out.hevc
"""
import struct
import sys


def nals(data):
    """NAL units of an Annex B stream, without start codes."""
    out, i, n = [], 0, len(data)
    starts = []
    while i + 3 <= n:
        if data[i] == 0 and data[i + 1] == 0 and data[i + 2] == 1:
            starts.append(i + 3)
            i += 3
        else:
            i += 1
    for k, s in enumerate(starts):
        e = starts[k + 1] - 3 if k + 1 < len(starts) else n
        while e > s and data[e - 1] == 0:
            e -= 1
        out.append(data[s:e])
    return out


def access_units(data):
    aus = []
    for nal in nals(data):
        if (nal[0] >> 1) & 0x3F == 35 or not aus:  # AUD starts one
            aus.append([])
        aus[-1].append(nal)
    return aus


def main():
    bl, el, rpus_path, out_path = sys.argv[1:5]
    bl_aus = access_units(open(bl, 'rb').read())
    el_aus = access_units(open(el, 'rb').read())
    raw = open(rpus_path, 'rb').read()
    rpus, i = [], 0
    while i + 4 <= len(raw):
        (size,) = struct.unpack('>I', raw[i:i + 4])
        rpus.append(raw[i + 4:i + 4 + size])
        i += 4 + size
    if not (len(bl_aus) == len(el_aus) == len(rpus)):
        sys.exit(f'{len(bl_aus)} base, {len(el_aus)} enhancement pictures, {len(rpus)} RPUs')
    with open(out_path, 'wb') as out:
        for b, e, r in zip(bl_aus, el_aus, rpus):
            for nal in b:
                out.write(b'\0\0\0\1' + nal)
            for nal in e:
                if (nal[0] >> 1) & 0x3F == 35:
                    continue
                out.write(b'\0\0\0\1' + b'\x7e\x01' + nal)
            out.write(b'\0\0\0\1' + r)


if __name__ == '__main__':
    main()
