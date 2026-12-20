#!/usr/bin/env python3
# Copyright (c) 2026 Sulaiman Alshammari. MIT.
"""Checks a 16-bit PCM WAV recorded by QEMU's wav audiodev for a square wave.

Usage: check_audio_wav.py FILE HZ
Passes when the file holds at least 0.4 s of non-silent audio whose
zero-crossing rate matches HZ within 5 percent.
"""
import struct
import sys


def pcm_frames(path):
    data = open(path, "rb").read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise SystemExit(f"{path}: not a RIFF WAVE file")
    pos, fmt, body = 12, None, None
    while pos + 8 <= len(data):
        tag, size = data[pos:pos + 4], struct.unpack_from("<I", data, pos + 4)[0]
        chunk = data[pos + 8:pos + 8 + size]
        if tag == b"fmt ":
            fmt = struct.unpack_from("<HHIIHH", chunk)
        elif tag == b"data":
            # QEMU fills in the size when it closes the file; read to the end
            # of the file so a recording cut short still counts.
            body = data[pos + 8:]
            break
        pos += 8 + size + (size & 1)
    if fmt is None or body is None:
        raise SystemExit(f"{path}: missing fmt or data chunk")
    audio_format, channels, rate, _, align, bits = fmt
    if audio_format != 1 or bits != 16 or channels < 1:
        raise SystemExit(f"{path}: need 16-bit PCM, got format {audio_format} {bits} bits")
    count = len(body) // align
    left = struct.unpack_from(f"<{count * channels}h", body)[::channels]
    return rate, left


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    path, want_hz = sys.argv[1], float(sys.argv[2])
    rate, left = pcm_frames(path)
    peak = max((abs(v) for v in left), default=0)
    if peak == 0:
        raise SystemExit(f"{path}: {len(left)} frames, all silent")
    loud = [i for i, v in enumerate(left) if abs(v) > peak // 2]
    first, last = loud[0], loud[-1]
    seconds = (last - first + 1) / rate
    crossings = sum(1 for i in range(first + 1, last + 1)
                    if (left[i - 1] < 0) != (left[i] < 0))
    hz = crossings / 2 / seconds if seconds > 0 else 0.0
    print(f"AUDIO_WAV rate={rate} frames={len(left)} peak={peak} "
          f"tone_seconds={seconds:.3f} measured_hz={hz:.1f}")
    if seconds < 0.4 or abs(hz - want_hz) > want_hz * 0.05:
        raise SystemExit(f"{path}: expected about {want_hz:g} Hz for 0.5 s")
    print("AUDIO_WAV_CHECK=PASS")


if __name__ == "__main__":
    main()
