# Probe file tools

The P4 dispatcher serves both zclaw and external clients. The P4 shares one workspace for the current boot and serializes filesystem operations across zclaw, Lua, and SFTP. The SFTP handler releases the workspace before waiting for or replying to the client. zclaw can use the catalog for tool declarations and call `probe_tools_call()` with decoded arguments.

| Tool | Arguments | Result |
| --- | --- | --- |
| `list_files` | `path`, with `""` for the root | `entries` and `truncated` |
| `stat_file` | `path`, with `""` for the root | `type` and `size` in bytes |
| `read_file` | `path`, optional inclusive `start_line` and `end_line` | `text` and `start_line` |
| `write_file` | `path` and UTF-8 `text` | `bytes_written` |
| `edit_file` | `path`, inclusive `start_line` and `end_line`, original `expected` text, and replacement `text` | `bytes_written` for the complete updated file |

An external adapter can pass the method and parameters to `probe_tools_request()`. It supports `tools/list` and `tools/call`. A call takes parameters such as `{"name":"read_file","arguments":{"path":"main.lua","start_line":1,"end_line":25}}`. The adapter correlates the result or error with the incoming request ID. The C interface returns an errno value on failure. `read_file` and `write_file` transfer up to 8192 bytes of text per call. Absolute paths and parent traversal are rejected. The workspace filesystem must exclude symbolic links. The ESP-IDF FAT workspace uses a recoverable backup when replacing a file.

`edit_file` streams the unchanged parts through the temporary file, so it can edit files larger than 8192 bytes. Each of `expected` and `text` has an 8192-byte limit. Copy `expected` from a preceding inclusive-range read, with its original line endings. If those lines changed, the tool returns `EAGAIN` and preserves the file.

## Tailnet and SFTP

The GUITION dials a relay on the tailnet using its existing C6-backed TLS transport. A local OpenSSH subsystem passes SFTP packets through the relay to the P4. The P4 serves the active `agent/` directory directly from the device.

### Prepare the relay

Use a tailnet host with a MagicDNS name, Python 3.8 or newer, and an OpenSSH server. Obtain a certificate for its full `.ts.net` name with `tailscale cert`. Use the resulting certificate chain and private key for the relay.

Generate two independent tokens on the relay. These commands use a POSIX shell.

```sh
umask 077
python3 -c 'import secrets; print(secrets.token_hex(32))' > device.token
python3 -c 'import secrets; print(secrets.token_hex(32))' > local.token
```

Copy `tools/probe_sftp_relay.py` to the relay and run it, replacing the example IP and file paths.

```sh
python3 probe_sftp_relay.py relay --listen 100.64.0.10 --port 8443 \
  --cert relay.example.ts.net.crt --key relay.example.ts.net.key \
  --device-token device.token --local-token local.token
```

Allow the GUITION to reach the relay's device port through your tailnet policy. The OpenSSH subsystem connects to the relay's loopback port 18745 and reads only `local.token`. Give the SSH account running the subsystem read access to that file.

Add this named subsystem to OpenSSH's `sshd_config`, using absolute paths. Validate the config before reloading OpenSSH. On a relay already using Tailscale SSH on port 22, use a separate OpenSSH port and pass it to the client with `sftp -P`.

```text
Subsystem guition-sftp /usr/bin/python3 /opt/guition/probe_sftp_relay.py subsystem --local-token /opt/guition/local.token
```

### Prepare the GUITION

1. Build the normal hardware socket-offload P4 image with the `--probe-sftp` flag on the [README build command](../../../README.md) and flash the resulting P4 image. Use a C6 already enrolled in the same tailnet.
2. Open **Settings → PC Setup → Enable USB setup** and run `uv run --with pyserial tools/guition_agent_setup.py` on the PC. Choose **Probe relay only**, then enter the relay's full MagicDNS name, TCP port, and the contents of `device.token`. The P4 stores these settings in NVS. Restart to apply them.
3. The workspace is the internal `/agentfs/agent` directory, or the `agent/` directory of a FAT32 or exFAT microSD when one is present. Existing installations can keep `probe.cfg` at the card root. With no saved relay settings, the P4 reads the full MagicDNS name, device port, and token from its first three lines.

With valid configuration and a workspace, the P4 opens **Probe** at boot and dedicates its TCP stream to the relay. Wait for **Relay connected. Waiting for SSH.** before connecting from the client. This confirms that the P4 reached and authenticated to the relay. Tap the back arrow to disconnect and return to the launcher. Tap **Probe** again to reconnect. Update the relay script along with the P4 image.

```sh
sftp -s guition-sftp user@relay.example.ts.net
```

Use `ls`, `cd`, and `get` to browse and download. SFTP remains read-only. The implementation supports one connection at a time and idle sessions time out after three minutes.

### Call the agent tools over SSH

Choose **Read-only SFTP and Agent tool calls** in the wizard, or add `tools` as the fourth line of a legacy `probe.cfg`, to opt in to remote tool calls. This exposes the same registered file, Lua and GPIO tools as the touch Agent, including `write_file`. Restrict the named subsystem to SSH users trusted to modify the workspace. The default is read-only SFTP.

```text
Subsystem guition-tools /usr/bin/python3 /opt/guition/probe_sftp_relay.py tools-subsystem --local-token /opt/guition/local.token
```

```sh
ssh -T -s user@relay.example.ts.net guition-tools
```

Send one JSON object per line. Responses echo the request ID and include either `result` or `error`.

```json
{"id":1,"method":"tools/list"}
{"id":2,"method":"tools/call","params":{"name":"read_file","arguments":{"path":"main.lua","start_line":1,"end_line":25}}}
{"id":3,"method":"tools/call","params":{"name":"list_devices","arguments":{"path":"/dev/guition/jp1"}}}
```

To verify the tool connection without changing the workspace, send requests 1 and 3. Check that the first reply advertises `list_devices` and the second lists all 26 JP1 positions. Close the tool session before opening SFTP.

See the [Agent setup](../zclaw_agent/README.md) for the touch interface and how to register additional tools.
