"""Measure a Content-Length framed MJPEG stream without saving frames."""

import argparse
import http.client
import json
import math
import time
from urllib.request import urlopen


def percentile(values, fraction):
    if not values:
        return None
    return sorted(values)[math.ceil(len(values) * fraction) - 1]


def jpeg_dimensions(frame):
    offset = 2
    while offset + 4 <= len(frame) and frame[offset] == 0xFF:
        marker = frame[offset + 1]
        if marker == 0xFF:
            offset += 1
            continue
        if marker in (0xDA, 0xD9):
            break
        length = int.from_bytes(frame[offset + 2:offset + 4], "big")
        if length < 2 or offset + 2 + length > len(frame):
            break
        if marker in (0xC0, 0xC1, 0xC2, 0xC3) and length >= 8:
            height = int.from_bytes(frame[offset + 5:offset + 7], "big")
            width = int.from_bytes(frame[offset + 7:offset + 9], "big")
            return [width, height]
        offset += 2 + length
    return None


def measure(url, duration):
    start = time.monotonic()
    deadline = start + duration
    arrivals, sizes = [], []
    dimensions = None
    with urlopen(url, timeout=min(duration, 5)) as stream:
        if stream.headers.get_content_type() != "multipart/x-mixed-replace":
            raise ValueError("expected multipart/x-mixed-replace")
        boundary = stream.headers.get_param("boundary")
        if not boundary:
            raise ValueError("missing multipart boundary")
        delimiter = b"--" + boundary.encode("ascii")
        while time.monotonic() < deadline:
            line = stream.readline(4096)
            if not line or line.rstrip() == delimiter + b"--":
                break
            if not line.strip():
                continue
            if line.rstrip() != delimiter:
                raise ValueError("unexpected multipart boundary")
            headers = http.client.parse_headers(stream)
            length = int(headers.get("Content-Length", "0"))
            if not 0 < length <= 8 * 1024 * 1024:
                raise ValueError("missing or invalid frame Content-Length")
            frame = stream.read(length)
            if len(frame) != length or not frame.startswith(b"\xff\xd8"):
                raise ValueError("incomplete or invalid JPEG")
            if not arrivals:
                dimensions = jpeg_dimensions(frame)
            arrivals.append(time.monotonic())
            sizes.append(length)
    if len(arrivals) < 2:
        raise ValueError("received fewer than two frames")
    elapsed = time.monotonic() - start
    gaps = [1000 * (later - earlier) for earlier, later in zip(arrivals, arrivals[1:])]
    return {
        "seconds": round(elapsed, 3),
        "frames": len(sizes),
        "width_height": dimensions,
        "jpeg_bytes": sum(sizes),
        "jpeg_mbps": round(sum(sizes) * 8 / elapsed / 1_000_000, 3),
        "fps": round((len(arrivals) - 1) / (arrivals[-1] - arrivals[0]), 2),
        "first_frame_ms": round(1000 * (arrivals[0] - start), 1),
        "p95_gap_ms": round(percentile(gaps, 0.95), 1),
        "max_gap_ms": round(max(gaps), 1),
        "p95_frame_bytes": percentile(sizes, 0.95),
        "max_frame_bytes": max(sizes),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("url", help="MJPEG endpoint URL")
    parser.add_argument("--seconds", type=float, default=15)
    parser.add_argument("--runs", type=int, default=3)
    args = parser.parse_args()
    if not math.isfinite(args.seconds) or args.seconds <= 0 or args.runs < 1:
        parser.error("--seconds and --runs must be positive")
    for run in range(1, args.runs + 1):
        try:
            result = measure(args.url, args.seconds)
        except (OSError, ValueError, http.client.HTTPException) as error:
            parser.exit(1, f"run {run} failed: {error}\n")
        print(json.dumps({"run": run, **result}), flush=True)


if __name__ == "__main__":
    main()
