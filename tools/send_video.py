"""Sends a silent clip to the P4 over USB, the way the sender of the drawings would. For tests.

    python tools/send_video.py COM5 film.mp4 [--size 240x240] [--fps 16] [--times 1] [--rate 100]
    python tools/send_video.py COM5 test                a moving test picture with a clock
    python tools/send_video.py - film.mp4 --save a.clip  only writes what would be sent
    python tools/send_video.py COM5 a.clip              sends that
    python tools/send_video.py COM5 test --live         as a live stream, at the speed it would come from a camera

ffmpeg makes it H.264 constrained baseline, which is what the P4 decodes, and fits it into --size
with black around it. Prints what the P4 says until the clip is over: the frames per second follow
from "N pictures in M ms". --times 0 plays until a touch or Ctrl+C. Needs pyserial and ffmpeg.
"""
import argparse
import pathlib
import struct
import subprocess
import sys

VIDEO, STREAM = 0x42, 0x43   # p4_drawing.c
AHEAD = 12 << 10        # less than the P4 keeps of what comes over USB (RX_SIZE), or it loses some
CLIP_MAX = 4 << 20      # p4_video.c
MARK = b"\0\0\0\1\x09"  # an access unit delimiter begins each picture


def encode(source, size, fps, crf, keys):
    width, height = map(int, size.split("x"))
    if width % 16 or height % 16 or width > 800 or height > 480:
        sys.exit("--size: multiples of 16, at most 800x480")
    if source == "test":
        into = ["-f", "lavfi", "-i", f"testsrc2=size={size}:rate={fps}:duration=5"]
    else:
        into = ["-i", source]
    fit = (f"fps={fps},scale={width}:{height}:force_original_aspect_ratio=decrease:out_color_matrix=bt601:out_range=tv,"
           f"pad={width}:{height}:-1:-1,setsar=1,format=yuv420p")
    stream = subprocess.run(
        ["ffmpeg", "-v", "error", *into, "-an", "-vf", fit, "-c:v", "libx264", "-profile:v", "baseline", "-crf", str(crf),
         "-refs", "1", "-bf", "0", "-g", str(keys), "-sc_threshold", "0", "-x264-params", "aud=1:slices=1", "-f", "h264", "-"],
        check=True, stdout=subprocess.PIPE).stdout
    units = [unit[1:] for unit in stream.split(MARK)[1:]]   # without the byte of the delimiter
    print(f"{len(units)} pictures, {len(stream) / len(units) / 1024:.1f} KB each, the largest {max(map(len, units)) / 1024:.1f} KB")
    return units


def main():
    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("port")
    args.add_argument("source", help='a video, a file from --save, or "test"')
    args.add_argument("--size", default="240x240")
    args.add_argument("--fps", type=int, default=16)
    args.add_argument("--crf", type=int, default=23, help="lower is finer and larger")
    args.add_argument("--times", type=int, default=1, help="0: until a touch")
    args.add_argument("--rate", type=float, default=100, help="KB/s")
    args.add_argument("--listen", type=float, default=1, help="seconds to go on printing after the clip")
    args.add_argument("--live", action="store_true", help="a keyframe every 2 s; ignores --times and --rate")
    args.add_argument("--save", type=pathlib.Path)
    args = args.parse_args()
    if args.live:
        from send_music import send
        units = encode(args.source, args.size, args.fps, args.crf, 2 * args.fps)
        data = b"".join(struct.pack("<BBHI", ord("V"), i % (2 * args.fps) == 0, i & 0xFFFF, len(unit)) + unit
                        for i, unit in enumerate(units))
        return send(args.port, STREAM, "svgstream", data, len(data) / 1024 * args.fps / len(units), args.listen, ahead=AHEAD)
    saved = pathlib.Path(args.source)
    if saved.suffix == ".clip":
        clip = saved.read_bytes()
        clip = clip[:2] + struct.pack("<H", args.times) + clip[4:]
    else:
        units = encode(args.source, args.size, args.fps, args.crf, 100000)
        clip = struct.pack("<HH", args.fps, args.times) + b"".join(struct.pack("<I", len(unit)) + unit for unit in units)
    if len(clip) > CLIP_MAX:
        sys.exit(f"{len(clip)} bytes are too many, the P4 takes {CLIP_MAX}")
    if args.save:
        args.save.write_bytes(clip)
    if args.port != "-":
        from send_music import send
        send(args.port, VIDEO, "svgvideo", clip, args.rate, args.listen, ahead=AHEAD)


if __name__ == "__main__":
    main()
