"""Loop an FFmpeg mpjpeg file as a paced local HTTP stream."""

import argparse
import math
from http.client import parse_headers
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from time import monotonic, sleep


def load_frames(path):
    frames = []
    with open(path, "rb") as source:
        boundary = source.readline().rstrip()
        if not boundary.startswith(b"--"):
            raise ValueError("expected FFmpeg -f mpjpeg output")
        while True:
            headers = parse_headers(source)
            if not headers:
                break
            count = int(headers.get("Content-Length", "0"))
            if not 0 < count <= 8 * 1024 * 1024:
                raise ValueError("invalid JPEG length")
            frame = source.read(count)
            if len(frame) != count or not frame.startswith(b"\xff\xd8"):
                raise ValueError("invalid JPEG frame")
            frames.append(b"--frame\r\nContent-Type: image/jpeg\r\n"
                          + f"Content-Length: {count}\r\n\r\n".encode()
                          + frame + b"\r\n")
            if source.readline().strip() or source.readline().rstrip() != boundary:
                break
    if not frames:
        raise ValueError("no JPEG frames found")
    return frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file")
    parser.add_argument("--port", type=int, default=18083)
    parser.add_argument("--fps", type=float, default=30)
    args = parser.parse_args()
    if not math.isfinite(args.fps) or args.fps <= 0:
        parser.error("--fps must be positive")
    frames = load_frames(args.file)

    class StreamHandler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path != "/stream":
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            start = monotonic()
            sent = 0
            try:
                self.connection.settimeout(5)
                while True:
                    delay = start + sent / args.fps - monotonic()
                    if delay > 0:
                        sleep(delay)
                    self.wfile.write(frames[sent % len(frames)])
                    sent += 1
                    if sent % 60 == 0:
                        print(f"sent {sent} frames in {monotonic() - start:.3f}s", flush=True)
            except (ConnectionError, TimeoutError):
                print(f"sent {sent} frames in {monotonic() - start:.3f}s", flush=True)

    with ThreadingHTTPServer(("127.0.0.1", args.port), StreamHandler) as server:
        print(f"ready: {len(frames)} source frames at {args.fps:g}fps", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()
