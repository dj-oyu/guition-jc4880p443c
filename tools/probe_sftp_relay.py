"""Relay a read-only GUITION SFTP v3 session through OpenSSH and tailnet TLS."""

import argparse
import asyncio
import contextlib
import hmac
import ipaddress
from pathlib import Path
import re
import socket
import ssl
import struct
import sys
import threading


TOKEN_BYTES = 64
LOCAL_HOST = "127.0.0.1"
DEFAULT_LOCAL_PORT = 18745
MAX_TOOL_FRAME = 65536


def load_token(path):
    token = path.read_bytes().strip()
    if not re.fullmatch(b"[0-9a-f]{64}", token):
        raise ValueError(f"{path}: expected 64 lowercase hexadecimal digits")
    return token


async def authenticated(reader, token):
    received = await asyncio.wait_for(reader.readexactly(TOKEN_BYTES), 5)
    return hmac.compare_digest(received, token)


async def close_stream(writer):
    writer.close()
    with contextlib.suppress(OSError, asyncio.TimeoutError):
        await asyncio.wait_for(writer.wait_closed(), 2)


async def copy_stream(source, destination):
    while data := await source.read(16384):
        destination.write(data)
        await destination.drain()


def connected(reader):
    return not reader.at_eof() and reader.exception() is None


class Relay:
    def __init__(self, device_token, local_token):
        self.device_token = device_token
        self.local_token = local_token
        self.device = None
        self.available = asyncio.Event()
        self.client_active = False

    async def device_connection(self, reader, writer):
        channel = None
        try:
            if not await authenticated(reader, self.device_token):
                return
            if self.device and connected(self.device[0]):
                return
            done = asyncio.Event()
            channel = (reader, writer, done)
            self.available.clear()
            self.device = channel
            writer.write(b"R")
            await writer.drain()
            self.available.set()
            print("GUITION connected", file=sys.stderr, flush=True)
            while not done.is_set() and connected(reader):
                with contextlib.suppress(asyncio.TimeoutError):
                    await asyncio.wait_for(done.wait(), 0.25)
        except (OSError, asyncio.IncompleteReadError, asyncio.TimeoutError):
            pass
        finally:
            if channel and self.device is channel:
                self.device = None
                self.available.clear()
            await close_stream(writer)

    async def subsystem_connection(self, reader, writer):
        done = None
        active = False
        tasks = []
        try:
            if not await authenticated(reader, self.local_token) or self.client_active:
                return
            mode = await asyncio.wait_for(reader.readexactly(1), 5)
            if mode not in (b"S", b"T"):
                return
            self.client_active = active = True
            await asyncio.wait_for(self.available.wait(), 8)
            if not self.device or not connected(self.device[0]):
                return
            source, destination, done = self.device
            destination.write(mode)
            await destination.drain()
            tasks = [asyncio.create_task(copy_stream(reader, destination)),
                     asyncio.create_task(copy_stream(source, writer))]
            completed, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
            for task in completed:
                task.result()
        except (OSError, asyncio.IncompleteReadError, asyncio.TimeoutError):
            pass
        finally:
            for task in tasks:
                task.cancel()
            if tasks:
                await asyncio.gather(*tasks, return_exceptions=True)
            if done:
                if self.device and self.device[2] is done:
                    self.device = None
                    self.available.clear()
                done.set()
            if active:
                self.client_active = False
            await close_stream(writer)


async def serve(args):
    device_token = load_token(args.device_token)
    local_token = load_token(args.local_token)
    if hmac.compare_digest(device_token, local_token):
        raise ValueError("Use different device and local tokens")
    address = ipaddress.ip_address(args.listen)
    if not (address in ipaddress.ip_network("100.64.0.0/10") or address.is_loopback):
        raise ValueError("--listen must be the relay's tailnet IPv4 or a loopback test address")
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version = ssl.TLSVersion.TLSv1_2
    tls.load_cert_chain(args.cert, args.key)
    relay = Relay(device_token, local_token)
    remote = await asyncio.start_server(relay.device_connection, str(address), args.port,
                                        ssl=tls, ssl_handshake_timeout=8)
    local = await asyncio.start_server(relay.subsystem_connection, LOCAL_HOST, args.local_port)
    async with remote, local:
        print(f"Probe relay {address}:{args.port}; local subsystem {LOCAL_HOST}:{args.local_port}",
              file=sys.stderr, flush=True)
        await asyncio.gather(remote.serve_forever(), local.serve_forever())


def subsystem(args):
    with socket.create_connection((LOCAL_HOST, args.local_port), timeout=8) as connection:
        tools = args.mode == "tools-subsystem"
        connection.sendall(load_token(args.local_token) + (b"T" if tools else b"S"))
        connection.settimeout(None)
        if tools:
            forward_tool_calls(connection)
            return

        def send():
            try:
                while data := sys.stdin.buffer.read1(16384):
                    connection.sendall(data)
            except OSError:
                pass
            finally:
                with contextlib.suppress(OSError):
                    connection.shutdown(socket.SHUT_WR)

        threading.Thread(target=send, daemon=True).start()
        while data := connection.recv(16384):
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()


def forward_tool_calls(connection):
    with connection.makefile("rb") as source:
        while True:
            line = sys.stdin.buffer.readline(MAX_TOOL_FRAME + 2)
            if not line:
                return
            message = line.rstrip(b"\r\n")
            if not message:
                continue
            if len(message) > MAX_TOOL_FRAME:
                raise ValueError("tool request exceeds 65536 bytes")
            connection.sendall(struct.pack(">I", len(message)) + message)
            header = source.read(4)
            if len(header) != 4:
                raise OSError("GUITION tool session is unavailable")
            size, = struct.unpack(">I", header)
            if not 0 < size <= MAX_TOOL_FRAME:
                raise ValueError("invalid GUITION tool response length")
            result = source.read(size)
            if len(result) != size:
                raise OSError("GUITION tool response was interrupted")
            sys.stdout.buffer.write(result + b"\n")
            sys.stdout.buffer.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="mode", required=True)
    daemon = commands.add_parser("relay")
    daemon.add_argument("--listen", required=True)
    daemon.add_argument("--port", type=int, default=8443)
    daemon.add_argument("--cert", type=Path, required=True)
    daemon.add_argument("--key", type=Path, required=True)
    daemon.add_argument("--device-token", type=Path, required=True)
    for command in (daemon, commands.add_parser("subsystem"), commands.add_parser("tools-subsystem")):
        command.add_argument("--local-port", type=int, default=DEFAULT_LOCAL_PORT)
        command.add_argument("--local-token", type=Path, required=True)
    args = parser.parse_args()
    try:
        if args.mode == "relay":
            asyncio.run(serve(args))
        else:
            subsystem(args)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
    except KeyboardInterrupt:
        return


if __name__ == "__main__":
    main()
