# GUITION JC4880P443C_I_W firmware

Firmware for the GUITION JC4880P443C_I_W touchscreen board. The ESP32-P4
runs the display, touch interface, and applications. The ESP32-C6 runs
Wi-Fi, a Tailscale-compatible client, and TCP sockets. The two chips
exchange application data over ESP-Hosted SDIO.

## Features

- **Agent.** Use the touchscreen to chat with a model, resume saved sessions,
  edit workspace files, run Lua scripts, and read the two JP1 probe inputs.
  [Agent setup and tool registration](firmware/components/zclaw_agent/README.md)
  [Agent UI specification](docs/agent-ui-spec.md)
  [Board I/O catalog and Lua GPIO API](docs/guition-board-io.md)
- **Camera viewer.** Play MJPEG streams over HTTP or HTTPS from the LAN or
  tailnet. The P4 uses its hardware JPEG decoder and displays the video on
  the 800 × 480 touchscreen. Tap to show bandwidth and FPS, then drag the
  overlay to reposition it.
- **Network offload.** P4 applications use the same socket transport for
  LAN and tailnet connections. The C6 terminates WireGuard, batches up to
  four authenticated packets into lwIP, and uses its LP core to precompute
  X25519 handshake public keys. The C6 main core handles the handshake if no
  precomputed key is ready.
- **On-device settings.** Configure 2.4 GHz Wi-Fi and enroll in a tailnet
  from the touchscreen. Settings also provides brightness, camera overlay,
  and power controls.
- **Timed standby.** Lock the screen manually or after a configurable
  period of inactivity on the home screen. With an active P4 USB connection,
  only the backlight turns off. Otherwise the P4 starts in Light-sleep
  and moves to Deep-sleep after a second configurable delay. The P4's LP
  core checks for touch in Deep-sleep while the C6 keeps Wi-Fi and the
  tailnet session active.
- **Zero Wire RSS reader.** Read Cloudflare Radar advisories in a
  two-window interface drawn with mu. The reader supports headline
  rotation, article selection, and full-text scrolling. Scrolling redraws
  the affected area of the display.

## PC setup for Wi-Fi and Agent

Connect the P4 USB serial port and run the setup wizard from the repository root.

```powershell
uv run --with pyserial tools/guition_agent_setup.py
```

Choose Wi-Fi, Agent, or both. When prompted, open **Settings → PC Setup**
on the GUITION and select **Enable USB setup**. The C6 saves a Wi-Fi profile
after connecting. The P4 saves the model configuration in flash and uses it
after a restart. Agent also uses internal flash for its workspace when no
microSD workspace is present. This requires the current P4 partition table.

## First-time camera setup

Connect the P4's USB serial port to your PC and install the Python
`pyserial` package. Run the camera setup wizard from the repository root.

```powershell
python tools/guition_usb_config.py
```

Select the P4 port, open **Camera** on the device, and enter the HTTP or
HTTPS MJPEG URL when prompted. The input is hidden in the terminal. The
P4 stores the URL in its flash and uses it when Camera opens again.
The USB setup prompt is available while the P4 has no saved URL.

## Hardware benchmark

One live-camera run over a direct tailnet connection averaged 6.97 Mbps.
The median interval between displayed frames was 49.6 ms. The longest
intervals around four observed WireGuard rekeys were 132.3, 115.8, 99.2,
and 82.7 ms.

## Current P4/C6 build

The hardware firmware is organized under `firmware/socket-offload`.

| Layer | Responsibility |
| --- | --- |
| `app` | P4 camera viewer and C6 tailnet startup |
| `services` | Socket sessions, TCP/TLS transport, and tailnet map handling |
| `platform/guition` | ESP-Hosted SDIO, USB console, and panel drivers |
| `platform/esp32c6` | LP-core X25519 worker and its host interface |
| `protocol` | Shared P4/C6 wire layout |
| `experiments` | Optional LP copy and per-packet Poly1305 experiments |

`firmware/common` contains the reusable MJPEG parser. The socket service goes through the platform SDIO interface for sends and receives so that it can work with offload frames without handling DMA headers.

The checked-in build hooks under `work/offload-bench` use the existing Windows ESP-IDF workspace layout. Both commands run from the repository root with Python and PowerShell 7. The SDK checkouts, component cache, and tools are local dependencies.

| Local checkout | Tested upstream revision |
| --- | --- |
| `work/idf554` | Espressif ESP-IDF `735507283d5b2f9fb363a1901172dbd9e847945d` |
| `work/hosted-2.13.1` | Espressif ESP-Hosted-MCU `0e8d0e3f0c2723deaf15441200cb4d8c53fea230` |
| `work/microlink` | CamM2325 MicroLink `ebfd26ac770422f84492756efc298a11363d0f30` |

On a fresh workspace, initialize the ESP-IDF submodules and install the tools in `work/idf-tools` as expected by `work/offload-bench/optimize/build-bulk.ps1`. Apply `work/offload-bench/hosted-overlay/esp-hosted.patch` from the root of the ESP-Hosted checkout and copy the overlay's `slave/main` files into that checkout. For P4, place the ESP-Hosted 2.13.1 registry component in `work/offload-bench/p4-bulk/local/espressif__esp_hosted` and copy the patched `host/drivers/transport/sdio/sdio_drv.c` into it. The P4 panel build reads the ST7701 initialization sequence from GUITION's ESP-IDF 5.5.4 `video_lcd_display` sample under `official-assets/1-Demo/idf_examples/ESP-IDF_5.5.4`.

The C6 build uses an untracked `work/offload-bench/optimize/c6-packet.sdkconfig` if present. Otherwise it uses the checked-in example with empty Wi-Fi fields. Keep device-specific settings and credentials in your local setup.

```powershell
python -B work/offload-bench/phases/build-vpn.py --tls --rx-profile --split-wg-udp --fast-crypto --pbuf-queue --ram-profile --lean-control --dynamic-tls --trim-stacks --stream-mode --align-1536 --tcp-window=23040 --tcp-mailbox=32 --c6-sink --aead-profile --rx-buffer-reuse --rv32-chacha --raw-udp-queue --plaintext-pool --poly1305-bench --chacha-io --compact-relay --pool-sizing --direct-sdio-tx --cpu-profile --poly1305-aligned --lwip-chacha-tune --socket-offload --lp-x25519 --wg-rx-batch
python -B work/offload-bench/phases/dma_profile.py p4 --long --stream --fenced --hold4 --limit-cmd53 --sample-phase1 --pie-copy --compact-relay --panel-mjpeg --dma-counts --borrow-rx --rx-pool-backpressure --hardware --socket-offload --socket-rx-profile --socket-uncached-desc --socket-batched-rx-sync
```

The P4 opens on the home screen. Tap **Camera** to open the saved MJPEG stream,
and tap the house icon to return home and close the stream. Tap the video to
show or hide bandwidth and FPS. Drag the overlay to move it.
If the C6 fails to start, the P4 keeps the home screen available. Use **Check**
in Wi-Fi or Tailnet settings to retry the C6 connection.

For a board with an absent or failed C6, build the offline P4 image:

```powershell
python -B work/offload-bench/phases/dma_profile.py p4 --hardware --panel-mjpeg --no-c6
```

`--no-c6` defines `GUITION_NO_C6` and disables ESP-Hosted. Display, touch,
standby with touch or timer wake, PC Setup over P4 USB, Drawing, and local Agent
sessions are available. The launcher omits Camera and Zero Wire, and Settings omits
Camera, Wi-Fi and Tailscale. Model requests require a network connection. The
merged P4 image is `work/offload-bench/optimize/bulk-no-c6-p4.bin`.

**Drawing** shows the SVG drawings that StackChan makes. StackChan compiles the
SVG and moves its parts; the P4 only receives the binary scene and renders it,
so it works without the C6. The scene arrives over a UART on JP1 (2 Mbit/s, 3.3 V):

| JP1 | Direction | StackChan PORT.C | ESP-Mosaico H1 |
| --- | --- | --- | --- |
| 12 (GPIO30) | P4 receives | yellow (G17) | 2 (GPIO46) |
| 14 (GPIO29) | P4 sends | white (G18) | 4 (GPIO47) |
| 16 | ground | black | 20 |

Leave the 5 V and 3.3 V pins unconnected; each board keeps its own supply.
Without the wires, a PC can relay the packets over USB with StackChan's
`firmware/next/svg_bridge.py <StackChan port> --to <P4 port>`. Open **Drawing**
before starting the relay.
StackChan can also ask for the picture on the screen; it gets back a JPEG.
PC Setup and Drawing use the same USB port, so only one can run at a time.

**Settings** controls panel brightness and the camera's default HUD state.
Both preferences are saved on the P4. The Wi-Fi pane accepts a 2.4 GHz network
name and password on the touch keyboard. The C6 tests the new profile before
saving it and restores the previous profile if the change fails. Tailscale
accepts an Auth Key when the C6 requests enrollment. Check shows the current
connection state without exposing credentials.

In **Settings → Power**, **Lock after idle** sets how long the home
screen can sit untouched before locking (default 1 minute). **Deep sleep
after lock** sets how long the P4 stays in Light-sleep before switching to
Deep-sleep (default 2 minutes). The home screen **Lock** button starts
the standby sequence immediately. An active P4 USB connection keeps the P4
awake with the backlight off. Tap the screen to wake it, or disconnect the P4
USB cable to let it enter Light-sleep. The P4 checks the GT911
every 100 ms during standby, using the LP core in Deep-sleep. The C6
continues to run Wi-Fi and Tailscale.

On the GUITION board, C6 GPIO2 drives P4 GPIO6, and the GT911 interrupt
reaches P4 GPIO21. The P4 `--standby-bench` option is for hardware validation:
it checks the C6 wake signal, then three display/SDIO cycles, then a single
Deep-sleep cycle with SDIO reattached without resetting the C6. The normal
build uses the configured standby durations.

**Zero Wire** displays the Cloudflare Radar RSS in a two-window desktop,
with the current article on the left and a scrollable list on the right.
It rotates every 30 seconds, pauses for 90 seconds after a selection, and
refreshes the feed every 10 minutes. The reader opens full text from the RSS
feed. Tap an article row to select it, or use Refresh to reload.

For a diagnostic build, add `--live-socket-profile` on C6 and `--frame-timing`
on P4. The commands above leave periodic diagnostic logging off.

The app images are `work/offload-bench/bulk-c6-build/network_adapter.bin` and `work/offload-bench/bulk-p4-build/offload_sink.bin`. The build scripts also generate merged images for the bench.

For an inbound Tailnet diagnostic, add `--tailnet-accept-probe` to the C6 command. The diagnostic listens on TCP 22 on the WireGuard interface using the existing tailnet packet filter. An allowed client can connect and read the fixed line `GUITION C6 TCP probe` before the connection closes. Use a plain TCP client for this test. The diagnostic is intended for temporary firmware validation.

## Earlier P4 tailnet prototype

An ESP-IDF application for the ESP32-P4 rev3.x. The P4 runs [MicroLink](https://github.com/CamM2325/microlink), a third-party Tailscale-compatible client. The ESP32-C6 provides Wi-Fi over ESP-Hosted SDIO in Packet Mode. This is an independent prototype for validating the native client before integrating it into the display and media application.

The initial pairing uses ESP-Hosted 2.7.0 on both sides. GUITION's stock C6 reports 2.3.2, and compatibility with the prototype has not been established. Moving the client or network processing to the C6 is a separate experiment.

## Build

With ESP-IDF v5.5.4 activated:

```text
cd firmware/tailnet-p4
idf.py set-target esp32p4
idf.py menuconfig
idf.py build
```

In **GUITION tailnet**, set the Wi-Fi credentials locally. By default the app connects to Wi-Fi, initializes MicroLink, reports available memory, and stops without requesting tailnet registration. To test enrollment, enable **Connect to the Tailscale control plane** and **Print interactive login URL on the local serial console**. The app synchronizes the clock before TLS. Open the resulting URL to approve the device and check for `Tailnet connected` and the assigned address. Treat the login URL, local configuration, and configured build artifacts as private. MicroLink keeps the node identity in NVS.

For an emulator run, use the ESP-IDF merged flash image and matching ELF with an ESP-Hosted C6 `network_adapter` image and its ELF. Start the C6 SDIO peer first, then the P4 host. The P4 configuration selects GPIO54 for the active-high C6 reset and expects 32 MiB PSRAM. See [Espressif's hosted emulation guide](https://github.com/espressif/esp-emulator/blob/main/docs/guides/HOSTED.md).

## MJPEG reference measurement

On a computer that can reach the camera endpoint, run:

```text
python tools/mjpeg_probe.py "https://camera.example:8080/stream" --seconds 15 --runs 3
```

The probe validates HTTPS normally and reports JPEG payload throughput, frame rate, first-frame time, and frame spacing. It does not write image data to disk. Use the same stream settings for P4 comparisons. Measure P4 receive throughput separately from JPEG decoding and display, and record whether the tailnet traffic used a direct or relayed path.

### Plain HTTP control

Generate a short synthetic clip and loop it at 30 fps over local HTTP:

```text
mkdir work
ffmpeg -f lavfi -i "testsrc2=size=768x432:rate=30" -vf "noise=alls=10:allf=t+u" -t 2 -vcodec mjpeg -qscale 3 -f mpjpeg work/sample.mjpeg
python tools/mjpeg_serve.py work/sample.mjpeg
```

In another terminal, measure `http://127.0.0.1:18083/stream` with `tools/mjpeg_probe.py`. With both the server and ESP-EMU in the same Linux environment, set **Plain HTTP MJPEG benchmark URL** to `http://192.168.4.1:18083/stream` in the P4 configuration. This is the gateway address seen by the P4 through the C6 emulator's `--net user` backend. The P4 reports timing for 360 complete frames by default. Set **MJPEG frames to receive** to shorten a profiling run. The `PROFILE` line reports total time in HTTP read calls alongside total body time. This mode measures reception and multipart parsing; it does not decode or display the JPEGs.

## License

This project's code and documentation are licensed under the [MIT License](LICENSE).
Third-party material retains its original license. This includes the
[MIT-licensed mu renderer](firmware/components/mu_render/LICENSE) and the
[bundled fonts under the SIL Open Font License 1.1](firmware/components/mu_render/assets/OFL.txt).
