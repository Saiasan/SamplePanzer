#!/usr/bin/env python3
"""Writes a small synthetic SoundFont 2 file for testing sf2_to_st2.py.

Every sample is a sine computed here (no recorded sound). Sample rate 44100,
periods of a whole number of samples so the loops are seamless.

Preset 0 "Test Sines" (one instrument):
  keys  0..63  vel  1..63  : sine 262.5 Hz (period 168), root 60, amp 0.3
  keys  0..63  vel 64..127 : sine 525 Hz   (period 84),  root 60, amp 0.6
                             (the high layer sounds one octave up: easy to test)
  keys 64..95  all vel     : sine 441 Hz   (period 100), root 69
  keys 96..127 all vel     : stereo pair, L sine 315 Hz (period 140),
                             R sine 630 Hz (period 70), root 84
  each sample lasts 0.25 s and loops over its last 0.05 s (whole periods);
  volume envelope: attack 10 ms, release 200 ms.
Preset 1 "Test Filter": the 441 Hz zone on all keys with a low-pass at 1 kHz,
  Q 6 dB, a modulation envelope on the cutoff (+2400 cents: 4 kHz at the
  peak, decay 0.3 s back to 1 kHz, mod sustain 100 % decrease) and vibrato
  5 Hz, 50 cents (delay 0.1 s).
Preset 2 "Test Plain": the 441 Hz zone on all keys, no filter (reference).

usage: python make_test_sf2.py out.sf2
"""
import math
import struct
import sys

RATE = 44100


def sine(period, amp, seconds=0.25):
    n = int(RATE * seconds) // period * period
    return [int(round(32767 * amp * math.sin(2 * math.pi * i / period))) for i in range(n)]


def chunk(cid, data):
    b = cid + struct.pack("<I", len(data)) + data
    return b + (b"\0" if len(data) & 1 else b"")


def lst(kind, *subs):
    return chunk(b"LIST", kind + b"".join(subs))


def name20(s):
    return s.encode("ascii")[:19].ljust(20, b"\0")


def tc(seconds):
    return int(round(1200 * math.log2(seconds)))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    # samples: (name, data, root, period, sampleType, link)
    defs = [("sine262", sine(168, 0.3), 60, 168, 1, 0),
            ("sine525", sine(84, 0.6), 60, 84, 1, 0),
            ("sine441", sine(100, 0.5), 69, 100, 1, 0),
            ("stL315", sine(140, 0.5), 84, 140, 4, 4),     # left, linked to sample 4
            ("stR630", sine(70, 0.5), 84, 70, 2, 3)]       # right, linked to sample 3
    smpl = b""
    shdr = b""
    for nm, data, root, period, stype, link in defs:
        start = len(smpl) // 2
        smpl += struct.pack("<%dh" % len(data), *data) + b"\0" * 92     # 46 zero samples
        end = start + len(data)
        loop_len = int(RATE * 0.05) // period * period
        shdr += struct.pack("<20sIIIIIBbHH", name20(nm), start, end, end - loop_len, end,
                            RATE, root, 0, link, stype)
    shdr += struct.pack("<20sIIIIIBbHH", name20("EOS"), 0, 0, 0, 0, 0, 0, 0, 0, 0)

    env = [(34, tc(0.01)), (38, tc(0.2))]                 # attack, release (volume)

    def zone(keys, vels, sample, extra=()):
        g = [(43, keys), (44, vels)] + env + list(extra) + [(54, 1), (53, sample)]
        return g
    inst_zones = [
        [zone((0, 63), (1, 63), 0), zone((0, 63), (64, 127), 1),
         zone((64, 95), (0, 127), 2), zone((96, 127), (0, 127), 3), zone((96, 127), (0, 127), 4)],
        [zone((0, 127), (0, 127), 2, [(8, int(round(1200 * math.log2(1000 / 8.176)))), (9, 60),
                                      (11, 2400), (28, tc(0.3)), (29, 1000),
                                      (6, 50), (24, int(round(1200 * math.log2(5 / 8.176)))),
                                      (23, tc(0.1))])],
        [zone((0, 127), (0, 127), 2)],
    ]
    inst = ibag = igen = b""
    nb = ng = 0
    for i, zs in enumerate(inst_zones):
        inst += struct.pack("<20sH", name20("inst%d" % i), nb)
        for z in zs:
            ibag += struct.pack("<HH", ng, 0)
            nb += 1
            for op, v in z:
                if op in (43, 44):
                    igen += struct.pack("<HBB", op, v[0], v[1])
                else:
                    igen += struct.pack("<Hh", op, v)
                ng += 1
    inst += struct.pack("<20sH", name20("EOI"), nb)
    ibag += struct.pack("<HH", ng, 0)
    igen += struct.pack("<HH", 0, 0)
    phdr = pbag = pgen = b""
    for p, nm in enumerate(["Test Sines", "Test Filter", "Test Plain"]):
        phdr += struct.pack("<20sHHHIII", name20(nm), p, 0, p, 0, 0, 0)
        pbag += struct.pack("<HH", p, 0)
        pgen += struct.pack("<Hh", 41, p)
    phdr += struct.pack("<20sHHHIII", name20("EOP"), 0, 0, 3, 0, 0, 0)
    pbag += struct.pack("<HH", 3, 0)
    pgen += struct.pack("<HH", 0, 0)
    mod_term = b"\0" * 10
    info = lst(b"INFO", chunk(b"ifil", struct.pack("<HH", 2, 1)), chunk(b"isng", b"EMU8000\0"),
               chunk(b"INAM", b"sf2_to_st2 test\0"))
    sdta = lst(b"sdta", chunk(b"smpl", smpl))
    pdta = lst(b"pdta", chunk(b"phdr", phdr), chunk(b"pbag", pbag), chunk(b"pmod", mod_term),
               chunk(b"pgen", pgen), chunk(b"inst", inst), chunk(b"ibag", ibag),
               chunk(b"imod", mod_term), chunk(b"igen", igen), chunk(b"shdr", shdr))
    body = b"sfbk" + info + sdta + pdta
    with open(sys.argv[1], "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", len(body)) + body)
    print("wrote %s (%d bytes)" % (sys.argv[1], 8 + len(body)))


if __name__ == "__main__":
    main()
