#!/usr/bin/env python3
"""Replay one frame on Direct3D 11 and Direct3D 12 (WARP) and compare the pictures.

The synthetic frame must match, plain and with the CRT look on. Recorded frames, when --corpus names a directory of .mfr1 files,
are reported and do not fail the run: the first pass is the cold picture (shader-miss policy) and
the second is after pipelines have had time to compile.
"""

import argparse
import subprocess
import sys
import tempfile
from pathlib import Path


def read_ppm(path):
    data = Path(path).read_bytes()
    if not data.startswith(b"P6\n"):
        raise RuntimeError(f"{path} is not a binary PPM")
    header_end = data.index(b"\n", 3)
    width, height = (int(part) for part in data[3:header_end].split())
    depth_end = data.index(b"\n", header_end + 1)
    if data[header_end + 1:depth_end] != b"255":
        raise RuntimeError(f"{path} is not an 8-bit PPM")
    pixels = data[depth_end + 1:]
    if len(pixels) != width * height * 3:
        raise RuntimeError(f"{path} has {len(pixels)} pixels bytes, expected {width * height * 3}")
    return width, height, pixels


def compare(left_path, right_path):
    left_w, left_h, left = read_ppm(left_path)
    right_w, right_h, right = read_ppm(right_path)
    if (left_w, left_h) != (right_w, right_h):
        return {"width": left_w, "height": left_h, "other": (right_w, right_h), "differ": None, "total": None}
    differ = 0
    min_x, min_y, max_x, max_y = left_w, left_h, -1, -1
    samples = []
    cols, rows = 8, 6
    blocks = [0] * (cols * rows)
    for index in range(0, len(left), 3):
        if left[index:index + 3] == right[index:index + 3]:
            continue
        differ += 1
        pixel = index // 3
        x, y = pixel % left_w, pixel // left_w
        min_x, min_y = min(min_x, x), min(min_y, y)
        max_x, max_y = max(max_x, x), max(max_y, y)
        bx = min(cols - 1, x * cols // left_w)
        by = min(rows - 1, y * rows // left_h)
        blocks[by * cols + bx] += 1
        if len(samples) < 6:
            samples.append((x, y, tuple(left[index:index + 3]), tuple(right[index:index + 3])))
    total = left_w * left_h
    return {
        "width": left_w, "height": left_h, "differ": differ, "total": total,
        "box": None if differ == 0 else (min_x, min_y, max_x, max_y),
        "samples": samples, "blocks": blocks, "cols": cols, "rows": rows,
    }


# A session with no desktop (SSH) fails while opening the device. Those messages are a skip.
# Anything else is the program's own failure.
NO_DEVICE = ("no adapter", "factory failed", "hidden window creation", "d3d11 did not start",
             "device creation failed")


class NoGraphics(RuntimeError):
    """The replay programs could not open a graphics device."""


def replay_failure(exe, proc):
    detail = f"{Path(exe).name} failed ({proc.returncode})\n{proc.stdout}\n{proc.stderr}"
    text = f"{proc.stdout}\n{proc.stderr}".casefold()
    if any(phrase in text for phrase in NO_DEVICE):
        raise NoGraphics(detail)
    raise RuntimeError(detail)


def render(exe, frame, ppm, cache, frames, crt=0):
    cache.mkdir(parents=True, exist_ok=True)
    proc = subprocess.run(
        [str(exe), "--render", str(frame), str(ppm), "--frames", str(frames), "--cache", str(cache),
         "--crt", str(crt)],
        capture_output=True, text=True, errors="replace")
    if proc.returncode != 0:
        replay_failure(exe, proc)
    line = next((item for item in proc.stdout.splitlines() if item.startswith("captured ")), proc.stdout.strip())
    return line


def report(name, diff):
    if diff["differ"] is None:
        print(f"{name}: size {diff['width']}x{diff['height']} vs {diff['other'][0]}x{diff['other'][1]}")
        return
    percent = 100.0 * diff["differ"] / diff["total"] if diff["total"] else 0
    box = "identical" if diff["differ"] == 0 else "box %d,%d-%d,%d" % diff["box"]
    print(f"{name}: {diff['width']}x{diff['height']} differ {diff['differ']} of {diff['total']} ({percent:.3f}%) {box}")
    if diff["differ"]:
        for x, y, left, right in diff["samples"]:
            print(f"  pixel {x},{y} d3d12 {left} d3d11 {right}")
        cols, rows = diff["cols"], diff["rows"]
        print("  difference by screen block, left to right, top to bottom:")
        for row in range(rows):
            counts = diff["blocks"][row * cols:(row + 1) * cols]
            print("   " + " ".join(f"{count:5d}" for count in counts))


def check_crt(picture):
    """The synthetic frame's solid red block: every scanline and stripe alike, and its light kept."""
    width, _, pixels = read_ppm(picture)
    red = [[pixels[(y * width + x) * 3] for x in range(60, 300)] for y in range(40, 440)]
    pattern = [row[:3] for row in red[:2]]
    if any(red[y][x] != pattern[y % 2][x % 3] for y in range(len(red)) for x in range(len(red[0]))):
        raise RuntimeError(f"{picture}: the scanlines or stripes are uneven")
    if pattern[0] == pattern[1] or len(set(pattern[0])) == 1:
        raise RuntimeError(f"{picture}: no scanlines or no stripes: {pattern}")
    light = sum((value / 255) ** 2.2 for row in pattern for value in row) / 6
    if not 0.75 < light <= 1:   # a full-strength color loses the most: its stripe cannot go brighter
        raise RuntimeError(f"{picture}: the look keeps {light:.2f} of the picture's light")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--record", required=True)
    parser.add_argument("--d3d11", required=True)
    parser.add_argument("--d3d12", required=True)
    parser.add_argument("--corpus", help="directory of recorded .mfr1 frames; differences are reported")
    parser.add_argument("--warm-frames", type=int, default=16)
    args = parser.parse_args()
    work = Path(tempfile.mkdtemp(prefix="frame-replay-"))
    synthetic = work / "synthetic.mfr1"
    wrote = subprocess.run([args.record, "--write", str(synthetic)], capture_output=True, text=True, errors="replace")
    if wrote.returncode != 0:
        print(wrote.stdout + wrote.stderr, file=sys.stderr)
        return 1
    d3d12 = render(args.d3d12, synthetic, work / "synthetic-d3d12.ppm", work / "cache12", args.warm_frames)
    d3d11 = render(args.d3d11, synthetic, work / "synthetic-d3d11.ppm", work / "cache11", args.warm_frames)
    print("synthetic", d3d12)
    print("synthetic", d3d11)
    diff = compare(work / "synthetic-d3d12.ppm", work / "synthetic-d3d11.ppm")
    report("synthetic", diff)
    failed = diff["differ"] != 0
    for look in (1, 2):
        pictures = [work / f"crt{look}-{name}.ppm" for name in ("d3d12", "d3d11")]
        for exe, picture, cache in zip((args.d3d12, args.d3d11), pictures, ("cache12", "cache11")):
            print("crt", render(exe, synthetic, picture, work / cache, args.warm_frames, look))
            check_crt(picture)
        left, right = (read_ppm(picture)[2] for picture in pictures)
        worst = max(abs(a - b) for a, b in zip(left, right))
        print(f"crt look {look}: the renderers differ by at most {worst} of 255")
        failed |= worst > 2
    if args.corpus:
        corpus = Path(args.corpus)
        frames = sorted(corpus.glob("*.mfr1"))
        if not frames:
            print(f"corpus: no .mfr1 files in {corpus}")
        for frame in frames:
            for label, count in (("cold", 1), ("warm", args.warm_frames)):
                left = work / f"{frame.stem}-{label}-d3d12.ppm"
                right = work / f"{frame.stem}-{label}-d3d11.ppm"
                print(frame.name, label, render(args.d3d12, frame, left, work / f"cache12-{frame.stem}", count))
                print(frame.name, label, render(args.d3d11, frame, right, work / f"cache11-{frame.stem}", count))
                report(f"{frame.name} {label}", compare(left, right))
    print(f"pictures in {work}")
    return 1 if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except NoGraphics as error:
        print(f"skipped: no graphics device\n{error}", file=sys.stderr)
        sys.exit(77)
    except Exception as error:
        print(f"frame replay: {error}", file=sys.stderr)
        sys.exit(1)
