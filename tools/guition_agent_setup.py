"""Configure GUITION Wi-Fi, Agent, and the Probe relay over P4 USB."""

import argparse
import base64
from getpass import GetPassWarning, getpass
import json
import re
import time
from urllib.parse import urlsplit
import warnings

import serial

from guition_usb_config import choose_p4_port, open_serial, wait_for_message


PROVIDERS = (
    ("openai", "OpenAI (Responses API)", "gpt-5.4-mini"),
    ("anthropic", "Anthropic", None),
    ("openai-compatible", "Custom OpenAI-compatible endpoint", None),
    ("anthropic-compatible", "Custom Anthropic-compatible endpoint", None),
)
PROBE = b"GUITION_PC_SETUP_V1\n"
READY = b"GUITION PC SETUP V1 READY"
RESULT = re.compile(rb"GUITION PC SETUP V1 RESULT wifi=(-?\d+) model=(-?\d+)(?: relay=(-?\d+))?")
VERIFIED = re.compile(rb"GUITION PC SETUP V1 VERIFY code=(\d+)")


def valid_field(value, limit):
    return 0 < len(value) <= limit and re.fullmatch(r"[!-~]+", value) is not None


def valid_endpoint(value):
    if not valid_field(value, 383) or not value.startswith(("https://", "http://")) or "\\" in value:
        return False
    try:
        url = urlsplit(value)
        return (
            bool(url.hostname) and url.port != 0 and url.username is None
            and "#" not in value and (not url.path or url.path.startswith("/"))
        )
    except ValueError:
        return False


def choose(prompt, options, default):
    for number, label in enumerate(options, 1):
        print(f"   {number}. {label}")
    choices = {str(number): number for number in range(1, len(options) + 1)}
    while True:
        value = input(f"{prompt} [{default}]: ").strip() or str(default)
        if value in choices:
            return choices[value]
        print("Choose one of the listed numbers.")


def hidden(prompt):
    with warnings.catch_warnings():
        warnings.simplefilter("error", GetPassWarning)
        return getpass(prompt)


def wifi_settings():
    print("Wi-Fi")
    while True:
        ssid = input("SSID: ")
        if 0 < len(ssid.encode("utf-8")) <= 32 and "\0" not in ssid:
            break
        print("Enter a network name of at most 32 UTF-8 bytes.")
    mode = choose("Network type", ("WPA2 personal", "Open network"), 1)
    password = ""
    if mode == 1:
        while True:
            password = hidden("Wi-Fi password (hidden): ")
            if re.fullmatch(r"[ -~]{8,63}|[0-9a-fA-F]{64}", password):
                break
            print("Enter an 8–63 character passphrase or a 64-digit hexadecimal key.")
    return {"ssid": ssid, "password": password}


def model_settings():
    print("Agent model")
    choice = choose("Provider", [label for _, label, _ in PROVIDERS], 1)
    provider, _, default = PROVIDERS[choice - 1]
    hint = f" [{default}]" if default else ""
    while True:
        name = input(f"Model ID{hint}: ").strip() or default
        if name and valid_field(name, 95):
            break
        print("Enter a model ID of at most 95 ASCII characters with no spaces.")

    model = {"provider": provider, "name": name}
    custom = provider.endswith("-compatible")
    if custom:
        api_path = "/v1/chat/completions" if provider == "openai-compatible" else "/v1/messages"
        while True:
            endpoint = input(f"Full request URL (for example https://host{api_path}): ").strip()
            if valid_endpoint(endpoint):
                model["endpoint"] = endpoint
                break
            print("Enter an HTTP or HTTPS URL with a host, without credentials or a fragment.")
        if endpoint.startswith("http://"):
            print("HTTP endpoints are configured without an API key.")
            model["key"] = ""
            return model
    while True:
        key = hidden("API key (hidden, Enter for none): " if custom else "API key (hidden): ").strip()
        if (custom and not key) or valid_field(key, 511):
            model["key"] = key
            return model
        print("Enter an API key of at most 511 ASCII characters with no spaces.")

def relay_settings():
    print("Probe relay")
    while True:
        host = input("Relay's full MagicDNS name (.ts.net): ").strip().casefold()
        if len(host) <= 253 and re.fullmatch(r"[a-z0-9.-]+\.ts\.net", host):
            break
        print("Enter the relay's full .ts.net hostname.")
    while True:
        value = input("Relay TCP port [8443]: ").strip() or "8443"
        if re.fullmatch(r"[0-9]{1,5}", value) and 1 <= int(value) <= 65535:
            port = int(value)
            break
        print("Enter a port between 1 and 65535.")
    while True:
        token = hidden("Relay device token (hidden): ").strip()
        if re.fullmatch(r"[0-9a-f]{64}", token):
            break
        print("Enter the 64-character lowercase hexadecimal device token.")
    mode = choose("Access", ("Read-only SFTP", "Read-only SFTP and Agent tool calls"), 1)
    return {"host": host, "port": port, "token": token, "tools": mode == 2}


def send_request(connection, request):
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        connection.write(PROBE)
        connection.flush()
        if wait_for_message(connection, READY, 1.5):
            break
    else:
        raise RuntimeError("P4 did not answer. Open Settings > PC Setup > Enable USB setup and check the port.")

    message = json.dumps(request, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    packet = base64.b64encode(message)
    if len(packet) >= 4096:
        raise RuntimeError("Settings exceed the maximum size supported by the P4.")
    connection.write(packet + b"\n")
    connection.flush()


def send_settings(connection, settings):
    send_request(connection, settings)
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        line = connection.readline()
        if b"GUITION PC SETUP V1 INVALID" in line:
            raise RuntimeError("The P4 rejected the setup request.")
        result = RESULT.search(line)
        if result:
            wifi, model, relay = result.groups()
            if "relay" in settings and relay is None:
                raise RuntimeError("The P4 did not report a relay result. Check that its firmware supports relay setup.")
            return (int(wifi), int(model)) if relay is None else (int(wifi), int(model), int(relay))
    raise RuntimeError("The P4 did not confirm saving. Check its settings screen before retrying.")


def verify_model(port):
    port = port or choose_p4_port()
    if port is None:
        return False
    print("On the GUITION, open Settings > PC Setup > Enable USB setup.")
    print("This sends one short request using the saved model settings.")
    if input(f"Check the saved model on {port}? [y/N]: ").strip().casefold() not in {"y", "yes"}:
        print("Model check cancelled.")
        return False
    with open_serial(port) as connection:
        send_request(connection, {"verify_model": True})
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline:
            line = connection.readline()
            if b"GUITION PC SETUP V1 INVALID" in line:
                raise RuntimeError("The P4 rejected the model check. Check its firmware version.")
            result = VERIFIED.search(line)
            if result:
                code = int(result.group(1))
                if code:
                    raise RuntimeError(f"The saved model check failed (P4 code {code}).")
                print("The P4 reached the saved model and received an API response.")
                return False
    raise RuntimeError("The P4 did not report a model check result.")


def run_wizard(port):
    print("GUITION PC setup")
    port = port or choose_p4_port()
    if port is None:
        return False
    mode = choose("Configure", ("Wi-Fi and Agent", "Wi-Fi only", "Agent only",
                               "Probe relay only", "Wi-Fi, Agent, and Probe relay"), 1)
    settings = {}
    if mode in (1, 2, 5):
        settings["wifi"] = wifi_settings()
    if mode in (1, 3, 5):
        settings["model"] = model_settings()
    if mode in (4, 5):
        settings["relay"] = relay_settings()

    print("On the GUITION, open Settings > PC Setup > Enable USB setup.")
    if input(f"Send the selected settings to {port}? [y/N]: ").strip().casefold() not in {"y", "yes"}:
        print("Setup cancelled.")
        return False
    with open_serial(port) as connection:
        wifi, model, *relay = send_settings(connection, settings)
    if "wifi" in settings:
        print("Wi-Fi connected and saved on the C6." if wifi == 0 else f"Wi-Fi setup failed (code {wifi}).")
    if "model" in settings:
        print("Agent settings saved on the P4. Restart the GUITION." if model == 0
              else f"Agent setup failed (code {model}).")
    if "relay" in settings:
        print("Probe relay saved on the P4. Restart the GUITION." if relay[0] == 0
              else f"Probe relay setup failed (code {relay[0]}).")
    results = {"wifi": wifi, "model": model, **({"relay": relay[0]} if relay else {})}
    return any(results[name] != 0 for name in settings)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="P4 USB serial port, such as COM5")
    parser.add_argument("--verify-model", action="store_true", help="Check the model saved on the P4")
    args = parser.parse_args()
    try:
        if (verify_model if args.verify_model else run_wizard)(args.port):
            parser.exit(1)
    except (EOFError, KeyboardInterrupt):
        print("\nSetup cancelled.")
    except GetPassWarning:
        parser.exit(1, "Run the wizard in an interactive terminal so secrets can be hidden.\n")
    except (RuntimeError, serial.SerialException) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
