"""Sends a song to the P4 over USB, the way StackChan does over the wire. For tests.

    python tools/send_music.py COM5 song.ogg [--volume 40] [--rate 64] [--listen 5]

The song is an Ogg Opus file or x-opus-frames (each packet after its length, little-endian
uint16), 48 kHz mono. Prints what the P4 says until the song is over. Ctrl+C ends the song.
Needs pyserial.
"""
import argparse
import pathlib
import random
import re
import struct
import sys
import time
import zlib

import serial

MAGIC, VERSION, COMMAND, MUSIC = 0x53564732, 7, 0x40, 0x41   # ir_spec.h, p4_drawing.c
PART = 1024       # bytes of the song or the clip in a packet
STUCK_S = 0.6     # go back when the P4 gets no further
GIVE_UP_S = 10


def ogg_packets(data):
    packets, rest, at = [], b"", 0
    while at < len(data):
        if data[at:at + 4] != b"OggS":
            sys.exit(f"not an Ogg page at byte {at}")
        count = data[at + 26]
        sizes = data[at + 27:at + 27 + count]
        at += 27 + count
        for size in sizes:
            rest += data[at:at + size]
            at += size
            if size < 255:
                packets.append(rest)
                rest = b""
    return packets[2:]   # after OpusHead and OpusTags


def frame(kind, payload):
    head = struct.pack("<IBBHI", MAGIC, VERSION, kind, 0, len(payload))
    raw = head + struct.pack("<I", zlib.crc32(head + bytes(4) + payload)) + payload
    out = bytearray(1)
    for block in raw.split(b"\0"):   # COBS
        while len(block) >= 254:
            out += b"\xff" + block[:254]
            block = block[254:]
        out += bytes([len(block) + 1]) + block
    return bytes(out) + b"\0"


def send(name, kind, word, data, rate, listen, first=b"", ahead=64 * 1024):
    """Sends data as packets of this kind and prints what the P4 says until it reports state 2 in a line of this word.
    ahead: bytes to send before the P4 reports them."""
    port = serial.Serial(None, 115200, timeout=0.01, write_timeout=5)
    port.port, port.dtr, port.rts = name, False, False   # the P4 restarts when they move
    port.open()
    number = random.randrange(1, 2**32)
    start = time.monotonic()
    sent = have = again = 0
    moved = heard = start
    ended = over_at = None
    text = b""
    port.write(first)
    try:
        while over_at is None or time.monotonic() < over_at + listen:
            now = time.monotonic()
            if over_at is None and sent <= len(data) and sent - have < ahead and now - start >= again / rate / 1024:
                part = data[sent:sent + PART]   # the empty one after the last marks the end
                port.write(frame(kind, struct.pack("<II", number, sent) + part))
                sent += len(part) or 1
                again += len(part)
            text += port.read(port.in_waiting or (0 if sent <= len(data) else 1))
            *lines, text = text.split(b"\n")
            for line in lines:
                line = line.decode("utf-8", "replace").strip()
                report = re.fullmatch(word + r" (\d+) (\d+) (\d+) (\d+)", line)
                if line and not line.startswith("svglink"):
                    print(f"{now - start:7.2f} {line}", flush=True)
                if report and int(report[1]) == number:
                    heard = now
                    if int(report[2]) > have:
                        have, moved = int(report[2]), now
                    if have == len(data) and ended is None:
                        ended = now
                        print(f"{len(data)} bytes arrived in {now - start:.1f} s", flush=True)
                    if int(report[3]) == 2 and over_at is None:
                        over_at = now
            if over_at is None and sent > have and now - moved > STUCK_S:   # at the end: only the mark again
                if have < len(data):
                    print(f"{now - start:7.2f} back from {sent} to {have}", flush=True)
                sent, moved = have, now
            if over_at is None and now - heard > GIVE_UP_S:
                sys.exit("the P4 does not answer")
    except KeyboardInterrupt:
        port.write(frame(kind, struct.pack("<II", 0, 0)))


def main():
    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument("port")
    args.add_argument("song", type=pathlib.Path)
    args.add_argument("--volume", type=int, help="0 to 100; 0.5 dB a step")
    args.add_argument("--rate", type=float, default=64, help="KB/s")
    args.add_argument("--listen", type=float, default=0, help="seconds to go on printing after the song")
    args = args.parse_args()
    song = args.song.read_bytes()
    if song[:4] == b"OggS":
        song = b"".join(struct.pack("<H", len(p)) + p for p in ogg_packets(song))
    volume = b"" if args.volume is None else frame(COMMAND, b'{"volume":%d}' % args.volume)
    send(args.port, MUSIC, "svgmusic", song, args.rate, args.listen, volume)


if __name__ == "__main__":
    main()
