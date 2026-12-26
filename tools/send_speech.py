"""Has the P4 speak a text over USB, the way StackChan does over the wire. For tests.

    python tools/send_speech.py COM5 "こんにちは。" [--voice mio] [--pitch 4] [--speed 110] [--volume 40]
    python tools/send_speech.py COM5 --listen 60        only prints what the P4 says

Several texts are spoken one after the other. Prints what the P4 says until it is done. Ctrl+C ends the
speech. Needs pyserial.
"""
import argparse
import random
import struct
import sys
import time

import serial

from send_music import COMMAND, frame

SPEECH = 0x44   # p4_drawing.c
VOICES = ["yamato", "mio", "heart", "michael"]


def main():
    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("port")
    args.add_argument("text", nargs="*")
    args.add_argument("--voice", choices=VOICES, default="mio")
    args.add_argument("--pitch", type=int, default=0, help="semitones")
    args.add_argument("--speed", type=int, default=100, help="percent, 25 to 255")
    args.add_argument("--volume", type=int, help="0 to 100; 0.5 dB a step")
    args.add_argument("--times", type=int, default=1, help="say it all this often")
    args.add_argument("--listen", type=float, default=0, help="seconds to go on printing after the speech")
    args = args.parse_args()
    sys.stdout.reconfigure(encoding="utf-8")
    port = serial.Serial(None, 115200, timeout=0.05, write_timeout=5)
    port.port, port.dtr, port.rts = args.port, False, False   # the P4 restarts when they move
    port.open()
    if args.volume is not None:
        port.write(frame(COMMAND, b'{"volume":%d}' % args.volume))
    first = random.randrange(1, 2**31)
    texts = [(first + i, t) for i, t in enumerate(args.text * args.times)]
    waiting, start, sent_at, over_at = texts[:], time.monotonic(), 0, None if texts else time.monotonic()
    rest = b""
    try:
        while over_at is None or time.monotonic() < over_at + args.listen:
            now = time.monotonic()
            if waiting and now - sent_at > 0.5:   # again until the P4 has taken it
                number, text = waiting[0]
                port.write(frame(SPEECH, struct.pack("<IBbBB", number, VOICES.index(args.voice), args.pitch, args.speed, 0) + text.encode()))
                sent_at = now
            rest += port.read(port.in_waiting or 1)
            *lines, rest = rest.split(b"\n")
            for line in lines:
                line = line.decode("utf-8", "replace").strip()
                if not line or line.startswith("svglink"):
                    continue
                print(f"{now - start:7.2f} {line}", flush=True)
                word = line.split()
                if word[0] == "svgspeech" and len(word) == 4:
                    if waiting and int(word[1]) == waiting[0][0]:
                        waiting.pop(0)
                        sent_at = 0
                    if not waiting and texts and int(word[1]) == texts[-1][0] and word[2] == "2" and over_at is None:
                        over_at = now
    except KeyboardInterrupt:
        port.write(frame(SPEECH, struct.pack("<I", 0)))


if __name__ == "__main__":
    main()
