# GUITION Agent

The P4 app uses zclaw's provider request encoder and authorization helper from [tnm/zclaw at e3ad271](https://github.com/tnm/zclaw/tree/e3ad271244c1f2e01f4df6e81c2bab346e95d1b1). The adapter manages the turn loop, pairs each model call with its result, and sends HTTPS over the GUITION's existing C6-backed transport. The upstream MIT notice is in [upstream/LICENSE](upstream/LICENSE). Script execution uses the official Lua 5.4.9 archive, checked against the [Lua release checksum](https://www.lua.org/ftp/).

## Run the touch app

1. Build the [hardware socket-offload P4 image](../../../README.md) and flash the P4 with its matching partition table. The hardware table adds a dedicated 2 MiB `agentfs` partition. A FAT32 or exFAT microSD card with an `agent/` folder takes precedence over internal storage.
2. Connect the P4 USB port and run `uv run --with pyserial tools/guition_agent_setup.py` on the PC. Select Wi-Fi, Agent, or both. On the device open **Settings → PC Setup → Enable USB setup** when prompted. The C6 saves Wi-Fi after it connects, and the P4 saves the model configuration in NVS. Restart the GUITION after saving the model. A custom endpoint takes the full request URL for an OpenAI Chat Completions or Anthropic Messages compatible service. A URL without a path sends the request to `/`. HTTPS uses the P4 certificate bundle and accepts an optional API key. HTTP sends requests without an API key.

For installations already using an `agent.cfg` on the card, the firmware reads it when there is no valid model configuration in P4 flash. Put the provider, model ID, and API key on separate lines. Use provider `openai-compatible` or `anthropic-compatible` and put the complete HTTPS request URL on line four when using a custom endpoint.

The built-in **OpenAI (Responses API)** option sends `POST /v1/responses` with `store: false`. A restricted OpenAI project key needs write permission for Responses and access to the configured model. The app sends the model ID directly and does not list models. The custom OpenAI-compatible option uses the Chat Completions protocol.

```text
openai
gpt-5.4-mini
YOUR_API_KEY
```

Save `agent.cfg` as UTF-8. `anthropic` uses the Anthropic Messages endpoint. Keep `agent.cfg` private. The device reads the key from the card and sends it to the configured HTTPS provider. [GPT-5.4 mini endpoint support](https://developers.openai.com/api/docs/models/gpt-5.4-mini)

3. Open **Agent**, tap the **Message** field, and send a message. The bottom-right key switches between the English keyboard and the Japanese flick keypad. Try asking Agent to create `hello.lua`, print a value, and run it.

The file progress appears in the conversation. Lua execution opens the output pane on the right. Use the upper-right split icon to show or hide past output. The lower-left menu starts and resumes sessions. Session data is stored in internal flash outside the workspace exposed to tools. See the [P4 UI specification](../../../docs/agent-ui-spec.md).

The serial console reports the provider HTTP status, the names and return codes of the file and Lua tools, and the turn's return code under `agent_runtime`.

To check the saved model from the P4, run `uv run --with pyserial tools/guition_agent_setup.py --verify-model` and enable USB setup on the device. The diagnostic sends one short prompt through the saved provider and reports the result in the PC wizard. It leaves the configuration, sessions, and workspace unchanged.

### Japanese conversion

The four-column keyboard sits at the bottom of the screen. Tap **変換** to show candidates on the left, including katakana, and tap a candidate to accept it. **次候補** cycles through candidates and **確定** accepts the selected one. To mark the start of an okurigana ending, flick up on **変換** before entering the ending. The upper-left arrow closes the keyboard and keeps the draft. The lookup and okurigana rules are from StackChan-dazo `9964761` and use the MIT-licensed SKK core at `c59276df6ec15e58a865981e34674e4c3c65cb38`.

The hardware partition table reserves 3 MiB for `skk_dict`. Use StackChan-dazo's `firmware/next/skk_prep/tools/skk_prep.py build SKK-JISYO.ML --strip-annotations -o skk_dict.bin`, then write the result to the P4 `skk_dict` partition with ESP-IDF's `parttool.py`. To use **L**, build `SKK-JISYO.L` with the same options, copy the result as `skk_dict.bin` to the root of the microSD card and reboot. The keyboard selects the larger valid image at startup. It loads card dictionaries up to 8 MiB into PSRAM and can use the internal dictionary when the card is absent or the larger image cannot be loaded. The dictionaries are provisioned separately from the firmware image.

An image built with `--probe-sftp` opens Probe at boot when valid relay settings are available from the PC wizard or a legacy `probe.cfg`. Tap the back arrow in **Probe** to close the relay connection and return to the launcher. Tap **Probe** again to reconnect. Both features share the same C6 socket, so a queued or running Agent turn finishes before Probe connects. See [remote setup](../probe_tools/README.md).

## Register a tool

Register a `zclaw_tool_t` in `register_tools()` in [the P4 Agent runtime](../../socket-offload/app/p4_agent_runtime.c) using `zclaw_register_tool()`. Each registration provides a name, description, JSON input schema, C callback, and an optional context. The callback validates its inputs, returns a cJSON value on success, and uses an errno code for failures.

The same registry supplies tool definitions to the model and the authenticated external `tools/list` and `tools/call` transport. Built-ins list and edit the workspace, run Lua, and discover and sample board I/O. See the [board I/O catalog](../../../docs/guition-board-io.md) for the device paths, connector references, and Lua examples.

When a provider returns several tool calls in a response, the Agent runs them in response order and sends each result with its original call ID. A turn can execute up to eight calls. Stop takes effect between calls, preserving changes from tools that have already finished.

Lua uses a fresh VM for each run, with a heap budget, instruction limit, bounded captured output, and `workspace.read(path)`. The runner accepts source files up to 64 KiB. Credentials and firmware settings reside outside the workspace. The VM exposes Lua data-processing libraries and read access to files and supported GPIO inputs.
