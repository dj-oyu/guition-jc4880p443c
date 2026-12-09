"""Set the stream URL on P4 or send a one-time Tailscale key to C6."""

import argparse
from getpass import getpass
import re
import time

import serial


AUTH_PROGRESS = {
    b"DNS resolve failed": "C6 could not resolve the Tailscale control server.",
    b"[TIMING] DNS resolve": "C6 resolved the Tailscale control server.",
    b"TCP connect failed": "C6 could not connect to the control server over TCP.",
    b"Control TLS handshake:": "C6 completed the control-server TLS handshake.",
    b"Noise handshake failed": "The Tailscale Noise handshake failed.",
    b"Noise handshake complete": "C6 completed the Tailscale Noise handshake.",
    b"RegisterRequest sent": "C6 sent the Tailscale registration request.",
    b"Registration not authorized by control plane": "The Tailscale control server declined registration.",
    b"No Tailscale enrollment": "C6 did not accept the USB enrollment input.",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="USB serial port for the selected chip")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--auth", action="store_true", help="Prompt for a one-time Tailscale auth key")
    mode.add_argument("--url", help="HTTP or HTTPS MJPEG URL")
    args = parser.parse_args()
    with serial.Serial(baudrate=115200, timeout=0.5, write_timeout=3) as connection:
        connection.dtr = False
        connection.rts = False
        connection.port = args.port
        connection.open()
        if args.auth:
            connection.write(b"GUITION_USB_PROBE\n")
            connection.flush()
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline:
                if b"GUITION USB RX OK" in connection.readline():
                    print("C6 confirmed USB reception.", flush=True)
                    break
            else:
                raise SystemExit("C6 did not confirm USB reception. No auth key was requested.")
        value = getpass("Tailscale one-time auth key (input hidden): ").strip() if args.auth else args.url
        if args.auth and not re.fullmatch(r"tskey-auth-[A-Za-z0-9_-]{1,180}", value):
            parser.error("Enter a Tailscale one-time auth key.")
        if args.url and not re.fullmatch(r"https?://[!-~]{1,375}", value):
            parser.error("Enter an HTTP or HTTPS URL no longer than 383 ASCII characters.")
        connection.write((value + "\n").encode("ascii"))
        connection.flush()
        del value
        print("Configuration sent over USB.", flush=True)
        if args.auth:
            deadline = time.monotonic() + 120
            reported = set()
            while time.monotonic() < deadline:
                line = connection.readline()
                if b"GUITION USB INPUT RECEIVED" in line:
                    print("C6 confirmed receiving the key input.", flush=True)
                for marker, message in AUTH_PROGRESS.items():
                    if marker in line and marker not in reported:
                        print(message, flush=True)
                        reported.add(marker)
                if b"socket_offload: Tailscale connected" in line:
                    print("C6 joined the tailnet.", flush=True)
                    return
                if b"socket_offload: Tailscale registration did not complete" in line:
                    raise SystemExit("The C6 reported that Tailscale registration did not complete.")
            raise SystemExit("No Tailscale registration confirmation was received from the C6.")


if __name__ == "__main__":
    main()
