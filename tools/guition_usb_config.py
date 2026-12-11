"""Set up a P4 camera URL interactively or send configuration over USB."""

import argparse
from getpass import getpass
import re
import time
from urllib.parse import urlsplit

import serial
from serial.tools import list_ports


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


def open_serial(port):
    connection = serial.Serial(baudrate=115200, timeout=0.5, write_timeout=3)
    connection.dtr = False
    connection.rts = False
    connection.port = port
    connection.open()
    return connection


def choose_p4_port():
    ports = sorted(list_ports.comports(), key=lambda port: (
        (port.vid, port.pid) != (0x303A, 0x1001), port.device
    ))
    if not ports:
        raise SystemExit("No serial ports found. Connect the P4 USB port and try again.")

    print("1. Select the USB serial port connected to the P4.")
    for index, port in enumerate(ports, 1):
        hint = " (Espressif USB Serial/JTAG)" if (port.vid, port.pid) == (0x303A, 0x1001) else ""
        print(f"   {index}. {port.device} - {port.description}{hint}")

    while True:
        selected = input("Port number, or Q to quit: ").strip()
        if selected.lower() == "q":
            return None
        if selected.isascii() and selected.isdecimal() and len(selected) <= len(str(len(ports))):
            index = int(selected)
            if 1 <= index <= len(ports):
                return ports[index - 1].device
        print("Choose one of the listed port numbers.")


def wait_for_message(connection, marker, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if marker in connection.readline():
            return True
    return False


def wait_for_setup(connection):
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        connection.write(b"GUITION_USB_PROBE\n")
        connection.flush()
        if wait_for_message(connection, b"GUITION USB RX OK", 2):
            return True
    return False


def valid_mjpeg_url(value):
    if not re.fullmatch(r"https?://[!-~]+", value) or len(value) > 383:
        return False
    try:
        url = urlsplit(value)
        port = url.port
    except ValueError:
        return False
    return bool(url.hostname) and port != 0


def camera_wizard(port):
    print("GUITION camera setup")
    port = port or choose_p4_port()
    if port is None:
        return
    print(f"2. Open Camera on the GUITION. It should be waiting for a stream URL on {port}.")
    try:
        with open_serial(port) as connection:
            if not wait_for_setup(connection):
                raise SystemExit(
                    "The P4 did not enter URL setup. Check the port and open Camera again. "
                    "A P4 with a saved URL does not open USB setup."
                )
            print("3. Enter the HTTP or HTTPS address of the MJPEG stream.")
            while True:
                value = getpass("MJPEG URL (input hidden, Enter to cancel): ").strip()
                if not value:
                    return
                if valid_mjpeg_url(value):
                    break
                print("Enter an HTTP or HTTPS URL with a host and at most 383 ASCII characters.")

            # The firmware's setup window can expire while the user types.
            if not wait_for_setup(connection):
                raise SystemExit("The P4 setup window closed. Reopen Camera and try again.")
            connection.write((value + "\n").encode("ascii"))
            connection.flush()
            if not wait_for_message(connection, b"GUITION USB INPUT RECEIVED", 5):
                raise SystemExit("The P4 did not confirm receiving the URL. Check its screen.")
            print("P4 confirmed receiving the URL.")
            if wait_for_message(connection, b"First frame displayed", 15):
                print("The first camera frame is on screen.")
            else:
                print("Check the GUITION screen to confirm playback.")
    except serial.SerialException as error:
        raise SystemExit(f"Could not communicate with the P4 on {port}: {error}") from error


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="USB serial port (select interactively when omitted)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--auth", action="store_true", help="Prompt for a one-time Tailscale auth key")
    mode.add_argument("--url", help="HTTP or HTTPS MJPEG URL")
    args = parser.parse_args()
    if not args.auth and args.url is None:
        try:
            camera_wizard(args.port)
        except (KeyboardInterrupt, EOFError):
            print("\nSetup cancelled.")
        return
    if args.port is None:
        parser.error("--auth and --url require --port")
    with open_serial(args.port) as connection:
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
