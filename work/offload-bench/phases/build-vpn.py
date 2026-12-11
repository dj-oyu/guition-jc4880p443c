from ipaddress import IPv4Address
import json
from pathlib import Path
from shutil import copyfile, copytree, ignore_patterns
import subprocess
import sys


here = Path(__file__).resolve().parent
bench = here.parent
work = bench.parent
host = work / "hosted-2.13.1/slave"
local_ml = here / "vpn/microlink"
tls = "--tls" in sys.argv[1:]
dma_profile = "--dma-profile" in sys.argv[1:]
vpn_profile = "--rx-profile" in sys.argv[1:]
tokyo = "--tokyo" in sys.argv[1:]
split_wg_udp = "--split-wg-udp" in sys.argv[1:]
fast_crypto = "--fast-crypto" in sys.argv[1:]
zero_copy = "--zero-copy" in sys.argv[1:]
wide_window = "--wide-window" in sys.argv[1:]
pbuf_queue = "--pbuf-queue" in sys.argv[1:]
ram_profile = "--ram-profile" in sys.argv[1:]
lean_control = "--lean-control" in sys.argv[1:]
dynamic_tls = "--dynamic-tls" in sys.argv[1:]
trim_stacks = "--trim-stacks" in sys.argv[1:]
stream_mode = "--stream-mode" in sys.argv[1:]
blocks = 3 if "--align-1536" in sys.argv[1:] else 2 if "--align-1024" in sys.argv[1:] else None
tcp_window_arg = next((arg.partition("=")[2] for arg in sys.argv[1:] if arg.startswith("--tcp-window=")), None)
tcp_window = int(tcp_window_arg) if tcp_window_arg is not None else None
tcp_mailbox_arg = next((arg.partition("=")[2] for arg in sys.argv[1:] if arg.startswith("--tcp-mailbox=")), None)
tcp_mailbox = int(tcp_mailbox_arg) if tcp_mailbox_arg is not None else None
tcp_wnd_update_arg = next((arg.partition("=")[2] for arg in sys.argv[1:] if arg.startswith("--tcp-wnd-update=")), None)
tcp_wnd_update = int(tcp_wnd_update_arg) if tcp_wnd_update_arg is not None else None
if tcp_wnd_update is not None and (tcp_window is None or not 1 <= tcp_wnd_update <= tcp_window):
    raise SystemExit("--tcp-wnd-update must be in the configured TCP receive window")

pad_tail = "--pad-tail" in sys.argv[1:]
c6_sink = "--c6-sink" in sys.argv[1:]
aead_profile = "--aead-profile" in sys.argv[1:]
chacha_profile = "--chacha-profile" in sys.argv[1:]
receive_cache = "--receive-cache" in sys.argv[1:]
rx_buffer_reuse = "--rx-buffer-reuse" in sys.argv[1:]
rv32_chacha = "--rv32-chacha" in sys.argv[1:]
chacha_iram = "--chacha-iram" in sys.argv[1:]
raw_udp_queue = "--raw-udp-queue" in sys.argv[1:]
plaintext_pool = "--plaintext-pool" in sys.argv[1:]
poly1305_bench = "--poly1305-bench" in sys.argv[1:]
chacha_io = "--chacha-io" in sys.argv[1:]
compact_relay = "--compact-relay" in sys.argv[1:]
pool_sizing = "--pool-sizing" in sys.argv[1:]
direct_sdio_tx = "--direct-sdio-tx" in sys.argv[1:]
cpu_profile = "--cpu-profile" in sys.argv[1:]
relay_wait_profile = "--relay-wait-profile" in sys.argv[1:]
matched_lan_relay = "--matched-lan-relay" in sys.argv[1:]
poly1305_aligned = "--poly1305-aligned" in sys.argv[1:]
lwip_chacha_tune = "--lwip-chacha-tune" in sys.argv[1:]
socket_offload = "--socket-offload" in sys.argv[1:]
tailnet_accept_probe = "--tailnet-accept-probe" in sys.argv[1:]
tailnet_accept_ota_trial = "--tailnet-accept-ota-trial" in sys.argv[1:]
lp_poly_key = "--lp-poly-key" in sys.argv[1:]
lp_copy = "--lp-copy" in sys.argv[1:]
lp_x25519 = "--lp-x25519" in sys.argv[1:]
wg_rx_batch = "--wg-rx-batch" in sys.argv[1:]
live_profile = "--live-socket-profile" in sys.argv[1:]
poly1305_rsa = "--poly1305-rsa" in sys.argv[1:]
poly1305_paired = "--poly1305-paired" in sys.argv[1:]
poly1305_paired32 = "--poly1305-paired32" in sys.argv[1:]
lan_fixture_arg = next((arg.partition("=")[2] for arg in sys.argv[1:] if arg.startswith("--lan-fixture=")), None)
wifi_config_arg = next((arg.partition("=")[2] for arg in sys.argv[1:] if arg.startswith("--wifi-config=")), None)
if wg_rx_batch and not (socket_offload and raw_udp_queue and (live_profile or lp_x25519)
                        and not (lp_copy or lp_poly_key)):
    raise SystemExit("--wg-rx-batch requires raw UDP ingress and either profiling or fixed LP X25519 batching")
if lp_x25519 and not (socket_offload and not (lp_copy or lp_poly_key)):
    raise SystemExit("--lp-x25519 requires socket offload without other LP experiments")
if lp_copy and not (socket_offload and live_profile and lwip_chacha_tune and not lp_poly_key):
    raise SystemExit("--lp-copy requires live socket profiling and excludes --lp-poly-key")
if lp_poly_key and not (socket_offload and lwip_chacha_tune):
    raise SystemExit("--lp-poly-key requires --socket-offload --lwip-chacha-tune")
if wifi_config_arg and not (lan_fixture_arg or socket_offload):
    raise SystemExit("--wifi-config requires a hardware build")
lan_fixture = str(IPv4Address(lan_fixture_arg)) if lan_fixture_arg else None
if lan_fixture and not (tls and vpn_profile and not tokyo):
    raise SystemExit("--lan-fixture requires the local TLS benchmark")
if socket_offload and not (tls and not tokyo and direct_sdio_tx):
    raise SystemExit("--socket-offload requires TLS and direct SDIO transmission")
if tailnet_accept_probe and not socket_offload:
    raise SystemExit("--tailnet-accept-probe requires --socket-offload")
if tailnet_accept_ota_trial and not tailnet_accept_probe:
    raise SystemExit("--tailnet-accept-ota-trial requires --tailnet-accept-probe")
if wifi_config_arg:
    wifi = json.loads(Path(wifi_config_arg).read_text(encoding="utf-8-sig"))
    for field, minimum, maximum in (("ssid", 1, 32), ("password", 0, 63)):
        value = wifi.get(field)
        if (not isinstance(value, str) or not minimum <= len(value.encode("utf-8")) <= maximum
                or any(ord(char) < 32 for char in value)):
            raise SystemExit(f"Invalid Wi-Fi {field}")
    if wifi["password"] and len(wifi["password"].encode("utf-8")) < 8:
        raise SystemExit("Wi-Fi password must be empty or at least 8 bytes")
if tokyo and not (tls and vpn_profile):
    raise SystemExit("--tokyo requires --tls --rx-profile")
if split_wg_udp and not (tls and vpn_profile and not tokyo):
    raise SystemExit("--split-wg-udp requires --tls --rx-profile without --tokyo")
if fast_crypto and not split_wg_udp:
    raise SystemExit("--fast-crypto requires --split-wg-udp")
if zero_copy and not fast_crypto:
    raise SystemExit("--zero-copy requires --fast-crypto")
if wide_window and not fast_crypto:
    raise SystemExit("--wide-window requires --fast-crypto")
if pbuf_queue and (not fast_crypto or zero_copy):
    raise SystemExit("--pbuf-queue requires --fast-crypto without --zero-copy")
if (lean_control or dynamic_tls or trim_stacks) and not ram_profile:
    raise SystemExit("--lean-control, --dynamic-tls and --trim-stacks require --ram-profile")
if ram_profile and not pbuf_queue:
    raise SystemExit("--ram-profile requires --pbuf-queue")
if stream_mode and not ram_profile:
    raise SystemExit("--stream-mode requires --ram-profile")
if blocks and not stream_mode:
    raise SystemExit("SDIO alignment requires --stream-mode")
if tcp_window is not None and (wide_window or blocks != 3 or not dynamic_tls or not trim_stacks):
    raise SystemExit("--tcp-window requires the compact, 1536 B aligned Stream Mode")
if tcp_window is not None and not 2440 <= tcp_window <= 65535:
    raise SystemExit("--tcp-window must fit the unscaled TCP window (2440–65535 B)")
if tcp_mailbox is not None and (tcp_window is None or not 6 <= tcp_mailbox <= 64):
    raise SystemExit("--tcp-mailbox requires --tcp-window and a size between 6 and 64")
if pad_tail and tcp_window is None:
    raise SystemExit("--pad-tail requires --tcp-window")
if c6_sink and (tcp_window is None or pad_tail):
    raise SystemExit("--c6-sink requires --tcp-window and the default tail handling")
if aead_profile and not c6_sink:
    raise SystemExit("--aead-profile requires the C6 receive-only comparison image")
if chacha_profile and not aead_profile:
    raise SystemExit("--chacha-profile requires --aead-profile")
if receive_cache and (not aead_profile or chacha_profile):
    raise SystemExit("--receive-cache requires --aead-profile without --chacha-profile")
if rx_buffer_reuse and (not c6_sink or receive_cache):
    raise SystemExit("--rx-buffer-reuse requires --c6-sink without --receive-cache")
if rv32_chacha and (not aead_profile or not rx_buffer_reuse or chacha_profile):
    raise SystemExit("--rv32-chacha requires --aead-profile and --rx-buffer-reuse without --chacha-profile")
if chacha_iram and not rv32_chacha:
    raise SystemExit("--chacha-iram requires --rv32-chacha")
if raw_udp_queue and not rv32_chacha:
    raise SystemExit("--raw-udp-queue requires --rv32-chacha")
if plaintext_pool and not raw_udp_queue:
    raise SystemExit("--plaintext-pool requires --raw-udp-queue")
if poly1305_bench and not plaintext_pool:
    raise SystemExit("--poly1305-bench requires --plaintext-pool")
if chacha_io and not poly1305_bench:
    raise SystemExit("--chacha-io requires --poly1305-bench")
if compact_relay and (not chacha_io or blocks != 3 or pad_tail):
    raise SystemExit("--compact-relay requires --chacha-io and the 1536 B Stream Mode")
if pool_sizing and not compact_relay:
    raise SystemExit("--pool-sizing requires --compact-relay")
if direct_sdio_tx and not pool_sizing:
    raise SystemExit("--direct-sdio-tx requires --pool-sizing")
if cpu_profile and not direct_sdio_tx:
    raise SystemExit("--cpu-profile requires --direct-sdio-tx")
if relay_wait_profile and not cpu_profile:
    raise SystemExit("--relay-wait-profile requires --cpu-profile")
if matched_lan_relay and not cpu_profile:
    raise SystemExit("--matched-lan-relay requires --cpu-profile")
if poly1305_aligned and not cpu_profile:
    raise SystemExit("--poly1305-aligned requires --cpu-profile")
if poly1305_rsa and not poly1305_aligned:
    raise SystemExit("--poly1305-rsa requires --poly1305-aligned")
if poly1305_paired and (not poly1305_aligned or poly1305_rsa):
    raise SystemExit("--poly1305-paired requires --poly1305-aligned without --poly1305-rsa")
if poly1305_paired32 and (not poly1305_aligned or poly1305_rsa or poly1305_paired):
    raise SystemExit("--poly1305-paired32 requires --poly1305-aligned without other Poly1305 variants")
if lwip_chacha_tune and (not poly1305_aligned or poly1305_rsa or poly1305_paired or poly1305_paired32):
    raise SystemExit("--lwip-chacha-tune requires --poly1305-aligned with the baseline Poly1305")
if lwip_chacha_tune and chacha_iram:
    raise SystemExit("--lwip-chacha-tune already contains an independently selectable IRAM kernel")
copytree(work / "microlink/components/microlink", local_ml, dirs_exist_ok=True,
         ignore=ignore_patterns(".git", "build", ".component_hash", "CHECKSUMS.json"))
coord = local_ml / "src/ml_coord.c"
source = coord.read_text(encoding="utf-8")
if tls:
    if not socket_offload:
        source = source.replace('const char *ctrl_port = "443";', 'const char *ctrl_port = "18080";')
        source = source.replace('strncpy(n->hostname, hn->valuestring, sizeof(n->hostname) - 1);',
                                'const char *host = strcmp(hn->valuestring, "127.0.0.1") == 0 ? "192.168.4.1" : hn->valuestring;\n'
                                '                    strncpy(n->hostname, host, sizeof(n->hostname) - 1);')
else:
    source = source.replace('const char *ctrl_port = "80";', 'const char *ctrl_port = "18080";')
coord.write_text(source, encoding="utf-8")
for name, old, new in (
    ("ml_peer_nvs.c", "strncpy(entry.hostname_short, peer->hostname, sizeof(entry.hostname_short) - 1);",
     "memcpy(entry.hostname_short, peer->hostname, strnlen(peer->hostname, sizeof(entry.hostname_short) - 1));"),
    ("ml_wg_mgr.c", "strncpy(p->hostname, update->hostname, sizeof(p->hostname) - 1);",
     "memcpy(p->hostname, update->hostname, sizeof(p->hostname) - 1);"),
):
    path = local_ml / "src" / name
    source = path.read_text(encoding="utf-8")
    if source.count(old) != 1:
        raise ValueError(f"Unexpected MicroLink version in {path}")
    path.write_text(source.replace(old, new), encoding="utf-8")

copyfile(here / "vpn_client.c", host / "main/vpn_client.c")
originals = {}


def edit(path, old, new):
    data = path.read_bytes()
    originals.setdefault(path, data)
    text = data.decode("utf-8").replace("\r\n", "\n")
    if text.count(old) != 1:
        raise ValueError(f"Expected one {old!r} anchor at {path}")
    path.write_bytes(text.replace(old, new).encode("utf-8"))


try:
    if tcp_wnd_update is not None:
        edit(work / "idf554/components/lwip/lwip/src/include/lwip/opt.h",
             "#define TCP_WND_UPDATE_THRESHOLD        LWIP_MIN((TCP_WND / 4), (TCP_MSS * 4))",
             f"#define TCP_WND_UPDATE_THRESHOLD        {tcp_wnd_update}")
    if lan_fixture and not socket_offload:
        phase_source = host / "main/c6_phase.c"
        client_source = host / "main/vpn_client.c"
        edit(phase_source, '#define SERVER "192.168.4.1"', f'#define SERVER "{lan_fixture}"')
        edit(client_source, 'http://192.168.4.1:18083/vpn-config',
             f'http://{lan_fixture}:18083/vpn-config')
        edit(client_source, '.ctrl_host = "192.168.4.1"', f'.ctrl_host = "{lan_fixture}"')
    if lan_fixture or socket_offload:
        sdkconfig = here / "c6-packet.sdkconfig"
        config_lines = sdkconfig.read_text(encoding="utf-8").splitlines()
        for name, field in (("CONFIG_ESP_WIFI_SSID", "ssid"), ("CONFIG_ESP_WIFI_PASSWORD", "password")):
            old = next(line for line in config_lines if line.startswith(name + "="))
            value = wifi[field] if wifi_config_arg else ""
            edit(sdkconfig, old, name + "=" + json.dumps(value, ensure_ascii=False))
        if not wifi_config_arg:
            edit(host / "main/esp_hosted_coprocessor.c",
                 "\t\tESP_ERROR_CHECK(nvs_flash_erase());\n\t\tret = nvs_flash_init();",
                 '\t\tESP_LOGE(TAG, "Saved Wi-Fi NVS cannot be opened: %s", esp_err_to_name(ret));\n\t\treturn;')
            edit(host / "main/esp_hosted_coprocessor.c",
                 "\t\tfallback_to_sdkconfig_wifi_config();",
                 '\t\tESP_LOGI(TAG, "No saved Wi-Fi station configuration");' if socket_offload else
                 '\t\tESP_LOGE(TAG, "No Wi-Fi station configuration in C6 NVS");\n\t\treturn ESP_ERR_INVALID_STATE;')
            edit(host / "main/esp_hosted_coprocessor.c", "static int fallback_to_sdkconfig_wifi_config(void)",
                 "static __attribute__((unused)) int fallback_to_sdkconfig_wifi_config(void)")
    if socket_offload:
        coprocessor = host / "main/esp_hosted_coprocessor.c"
        edit(coprocessor, '\tESP_LOGI(TAG, "SSID: %s", wifi_cfg.sta.ssid);\n', "")
        edit(coprocessor, "strlen((const char *) wifi_cfg.sta.ssid)", "wifi_cfg.sta.ssid[0]")
    if trim_stacks:
        internal = local_ml / "include/microlink_internal.h"
        for task, padding, before, after in (
            ("NET_IO", "    ", 8, 6),
            ("WG_MGR", "    ", 8, 6),
            ("DERP_TX", "   ", 14, 9),
            ("COORD", "     ", 12, 11),
        ):
            edit(internal, f"#define ML_TASK_{task}_STACK{padding}({before} * 1024)",
                 f"#define ML_TASK_{task}_STACK{padding}({after} * 1024)")
    if zero_copy:
        internal = local_ml / "include/microlink_internal.h"
        edit(internal, "#define ML_ZC_TX_POOL_SIZE      24", "#define ML_ZC_TX_POOL_SIZE       8")
        edit(internal, "#define ML_ZC_DISCO_RING_SIZE   16", "#define ML_ZC_DISCO_RING_SIZE    8")
    if split_wg_udp:
        edit(host / "main/nw_split_router.c", "/* Check for iperf UDP port */",
             """/* A C6 WireGuard/DISCO socket owns this port outside the C6 ephemeral range. */
            if (dst_port == 51820 && is_local_udp_port_open(dst_port)) {
                return SLAVE_LWIP_BRIDGE;
            }

            /* Check for iperf UDP port */""")
    edit(host / "CMakeLists.txt", "project(network_adapter)",
         f'list(APPEND EXTRA_COMPONENT_DIRS "{local_ml.as_posix()}")\nproject(network_adapter)')
    edit(host / "main/CMakeLists.txt", "register_component()",
         'list(APPEND COMPONENT_SRCS vpn_client.c)\nregister_component()')
    edit(host / "main/idf_component.yml", "dependencies:",
         'dependencies:\n  microlink:\n    path: "../../../offload-bench/phases/vpn/microlink"')
    edit(host / "main/c6_phase.c", "static const char *TAG", """esp_err_t vpn_open(void);
esp_err_t vpn_request(void);
int vpn_read(uint8_t *buffer, size_t size);
void vpn_close(void);

static const char *TAG""")
    edit(host / "main/c6_phase.c", "phase <= 3", "phase <= 4")
    edit(host / "main/c6_phase.c", 'return mjpeg_probe(URL "/stream");', "return ESP_ERR_NOT_SUPPORTED;")
    edit(host / "main/c6_phase.c", "    wire.header = (jpeg_chunk_t){0, (uint32_t)phase, UINT32_MAX, 0};",
         """    if (phase == 4) {
        ESP_RETURN_ON_ERROR(vpn_open(), TAG, "Tailnet startup failed");
    }
    wire.header = (jpeg_chunk_t){0, (uint32_t)(phase == 4 ? 1 : phase), UINT32_MAX, 0};""")
    edit(host / "main/c6_phase.c", "    return relay(phase == 2);",
         """    if (phase == 4) {
        ESP_RETURN_ON_ERROR(vpn_request(), TAG, "Tailnet request failed");
        uint32_t offset = 0;
        while (true) {
            int n = vpn_read(wire.bytes, sizeof(wire.bytes));
            if (n <= 0) {
                ESP_LOGI("vpn_phase", "COPY DONE bytes=%" PRIu32 " heap_min=%u end=%d", offset,
                         (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), n);
                vpn_close();
                return offset ? ESP_OK : ESP_FAIL;
            }
            wire.header = (jpeg_chunk_t){0, 0, offset, esp_rom_crc32_le(0, wire.bytes, n)};
            ESP_RETURN_ON_ERROR(guition_bulk_send((uint8_t *)&wire, sizeof(wire.header) + n), TAG, "Tailnet relay failed");
            offset += n;
        }
    }
    return relay(phase == 2);""")

    settings = here / "c6-packet.sdkconfig"
    defaults = bench / "optimize/c6-packet.sdkconfig"
    if not defaults.is_file():
        defaults = defaults.with_suffix(".sdkconfig.example")
    default = defaults.read_text(encoding="utf-8")
    if stream_mode:
        default = default.replace("# CONFIG_ESP_SDIO_STREAMING_MODE is not set", "CONFIG_ESP_SDIO_STREAMING_MODE=y")
    if wide_window:
        default = default.replace("CONFIG_LWIP_TCP_WND_DEFAULT=11520", "CONFIG_LWIP_TCP_WND_DEFAULT=23040")
    if tcp_window is not None:
        default = default.replace("CONFIG_LWIP_TCP_WND_DEFAULT=11520", f"CONFIG_LWIP_TCP_WND_DEFAULT={tcp_window}")
        if tcp_mailbox is not None:
            default = default.replace("CONFIG_LWIP_TCP_RECVMBOX_SIZE=16", f"CONFIG_LWIP_TCP_RECVMBOX_SIZE={tcp_mailbox}")
    if dynamic_tls:
        default = default.replace("# CONFIG_MBEDTLS_DYNAMIC_BUFFER is not set", "CONFIG_MBEDTLS_DYNAMIC_BUFFER=y")
    if poly1305_bench:
        default = default.replace("# CONFIG_MBEDTLS_POLY1305_C is not set", "CONFIG_MBEDTLS_POLY1305_C=y")
    if cpu_profile:
        default = default.replace("# CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS is not set",
                                  "CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y")
    tls_settings = (
        f"CONFIG_ML_CTRL_TLS=y\nCONFIG_ML_DERP_REGION={7 if (tokyo or socket_offload) else 999}\n"
        + ("CONFIG_ML_CTRL_TLS_VERIFY_CERT=y\n" if socket_offload else "# CONFIG_ML_CTRL_TLS_VERIFY_CERT is not set\n")
        + ("CONFIG_ML_DERP_VERIFY_CERT=y\n" if (tokyo or socket_offload) else "# CONFIG_ML_DERP_VERIFY_CERT is not set\n")
    )
    settings.write_text(default + """
CONFIG_ML_MAX_PEERS=2
CONFIG_ML_NVS_MAX_PEERS=16
CONFIG_ML_H2_BUFFER_SIZE_KB=64
CONFIG_ML_JSON_BUFFER_SIZE_KB=64
CONFIG_ML_FILTER_MAX_ENTRIES=64
""" + (tls_settings if tls else "# CONFIG_ML_CTRL_TLS is not set\n")
    + ("CONFIG_ML_ZERO_COPY_WG=y\n" if zero_copy else "")
    + ("CONFIG_ULP_COPROC_ENABLED=y\nCONFIG_ULP_COPROC_TYPE_LP_CORE=y\nCONFIG_ULP_COPROC_RESERVE_MEM=8192\n"
       if lp_poly_key or lp_copy or lp_x25519 else ""), encoding="utf-8")
    if dma_profile or vpn_profile:
        from dma_profile import instrument_c6
        instrument_c6(host, work, here, edit)
    if vpn_profile:
        from vpn_rx_profile import instrument
        instrument(host, work, here, local_ml, edit)
    if pbuf_queue:
        from direct_pbuf import optimize as optimize_queue
        optimize_queue(local_ml, edit)
    if ram_profile:
        from c6_ram_profile import instrument as profile_ram, shrink_control_scratch
        profile_ram(host, here, edit)
        if lean_control:
            shrink_control_scratch(local_ml, edit)
    if blocks:
        from sdio_alignment import align
        align(host, edit, blocks, pad_tail)
    if fast_crypto:
        from direct_crypto import optimize
        optimize(local_ml, edit)
        label = "direct-zero-copy" if zero_copy else "direct-pbuf" if pbuf_queue else "direct-crypto"
        if wide_window:
            label += "-window"
    elif split_wg_udp:
        label = "direct-rx"
    else:
        label = "tokyo-rx" if tokyo else "rx-profile" if vpn_profile else "dma-profile" if dma_profile else "vpn-sync" if tls else "vpn"
    if ram_profile:
        label += "-ram"
    if lean_control:
        label += "-arena"
    if dynamic_tls:
        label += "-tls"
    if trim_stacks:
        label += "-stacks"
    if stream_mode:
        label += "-stream"
    if blocks:
        label += f"-{blocks * 512}"
    if tcp_window is not None:
        label += f"-wnd{tcp_window}-q{tcp_mailbox if tcp_mailbox is not None else 16}"
    if pad_tail:
        label += "-tail"
    if c6_sink:
        from c6_sink_profile import instrument as instrument_sink
        instrument_sink(host, edit)
        label += "-sink"
    if aead_profile:
        from wg_aead_profile import instrument as instrument_aead
        instrument_aead(local_ml, (here / "vpn_rx_profile.h").as_posix(), edit)
        label += "-aead-profile"
    if chacha_profile:
        from chacha_round_profile import instrument as instrument_chacha
        instrument_chacha(local_ml, (here / "vpn_rx_profile.h").as_posix(), edit)
        label += "-chacha-profile"
    if receive_cache:
        from receive_cache import instrument as instrument_receive_cache
        instrument_receive_cache(host, local_ml, (here / "vpn_rx_profile.h").as_posix(), edit)
        label += "-cache"
    if rx_buffer_reuse:
        from wg_receive_buffers import instrument as instrument_buffers
        instrument_buffers(host, local_ml, (here / "vpn_rx_profile.h").as_posix(), edit)
        label += "-rx-buffers"
    if rv32_chacha:
        from chacha_rv32 import instrument as instrument_rv32
        instrument_rv32(host, local_ml, here / "chacha_rv32.S", edit, iram=chacha_iram)
        label += "-rv32-chacha"
    if raw_udp_queue:
        from wg_raw_ingress import instrument as instrument_raw_ingress
        instrument_raw_ingress(host, local_ml, (here / "vpn_rx_profile.h").as_posix(), edit)
        label += "-raw-queue"
    if plaintext_pool:
        from wg_plain_pool import instrument as instrument_pool
        instrument_pool(host, local_ml, edit)
        label += "-plain-pool"
    if poly1305_bench:
        from wg_poly_bench import instrument as instrument_poly_bench
        instrument_poly_bench(host, local_ml, edit)
        label += "-poly-bench"
    if chacha_io:
        from chacha_io import instrument as instrument_chacha_io
        instrument_chacha_io(host, local_ml, (here / "vpn_rx_profile.h").as_posix(), edit)
        label += "-chacha-io"
    if compact_relay:
        from compact_relay import instrument_c6 as instrument_compact
        instrument_compact(host, edit)
        label += "-compact-relay"
    if pool_sizing:
        from wg_pool_sizing import instrument as instrument_pool_sizing
        instrument_pool_sizing(host, local_ml, edit)
        label += "-pool-sizing"
    if direct_sdio_tx:
        from sdio_tx_direct import instrument as instrument_direct_sdio_tx
        instrument_direct_sdio_tx(host, local_ml, work, edit)
        label += "-direct-tx"
    if cpu_profile:
        from c6_cpu_profile import instrument as instrument_cpu
        instrument_cpu(host, edit)
        label += "-cpu-profile"
    if relay_wait_profile:
        from relay_wait_profile import instrument as instrument_wait
        instrument_wait(host, work, edit)
        label += "-wait-profile"
    if matched_lan_relay:
        from matched_lan_relay import instrument as instrument_lan
        instrument_lan(host, edit, wait_profile=relay_wait_profile)
        label += "-matched-lan"
    if poly1305_aligned:
        from poly1305_aligned import instrument as instrument_poly_aligned
        instrument_poly_aligned(host, work, edit, wait_profile=relay_wait_profile)
        label += "-poly1305-aligned"
    if lwip_chacha_tune:
        from lwip_chacha_tune import instrument as instrument_lwip_chacha
        instrument_lwip_chacha(host, work, here, local_ml, edit, wait_profile=relay_wait_profile)
        label += "-lwip-chacha-tune"
    if poly1305_rsa:
        from poly1305_rsa import instrument as instrument_poly_rsa
        instrument_poly_rsa(host, work, local_ml, edit, wait_profile=relay_wait_profile)
        label += "-poly1305-rsa-irq"
    if poly1305_paired:
        from poly1305_paired import instrument as instrument_poly_paired
        instrument_poly_paired(host, work, local_ml, edit, wait_profile=relay_wait_profile)
        label += "-poly1305-paired"
    if poly1305_paired32:
        from poly1305_paired import instrument as instrument_poly_paired
        instrument_poly_paired(host, work, local_ml, edit, wait_profile=relay_wait_profile, limbs32=True)
        label += "-poly1305-paired32"
    if chacha_iram:
        label += "-chacha-iram"
    if lan_fixture or socket_offload:
        label += "-lan-hardware"
    if socket_offload:
        label = "socket-offload"
        main = host / "main"
        source = work.parent / "firmware/socket-offload"
        from c6_netmap_build import instrument as instrument_netmap
        instrument_netmap(local_ml, source / "services", edit)
        coprocessor = main / "esp_hosted_coprocessor.c"
        anchor = "static void process_rx_pkt(interface_buffer_handle_t *buf_handle)"
        edit(coprocessor, anchor,
             "void guition_sdio_credit_rx(const uint8_t *data, size_t size);\n\n" + anchor)
        edit(coprocessor, "#if TEST_RAW_TP\n\telse if (buf_handle->if_type == ESP_TEST_IF) {\n"
             "\t\tdebug_update_raw_tp_rx_count(payload_len);\n\t}\n#endif",
             "\telse if (buf_handle->if_type == ESP_TEST_IF) {\n"
             "\t\tguition_sdio_credit_rx(payload, payload_len);\n\t}")
        edit(main / "c6_offload.c", "esp_err_t phase_bench_start(void);", "esp_err_t c6_socket_app_start(void);")
        edit(main / "c6_offload.c", "ESP_ERROR_CHECK(phase_bench_start());", "ESP_ERROR_CHECK(c6_socket_app_start());")
        edit(main / "c6_offload.c", "BIT0 | BIT1, pdFALSE, pdTRUE", "BIT1, pdFALSE, pdTRUE")
        edit(main / "c6_offload.c", "(bits & (BIT0 | BIT1)) == (BIT0 | BIT1)", "(bits & BIT1) != 0")
        edit(main / "CMakeLists.txt", "mjpeg_probe.c c6_phase.c", "mjpeg_probe.c")
        edit(main / "CMakeLists.txt", "list(APPEND COMPONENT_SRCS vpn_client.c)\n", "")
        if not live_profile:
            profile = here / "vpn_rx_profile.h"
            edit(profile, "extern uint32_t vpn_probe_timeout_us;\n"
                 "uint32_t vpn_probe_start(void);\n"
                 "void vpn_probe_stop(enum vpn_stage stage, uint32_t start);\n"
                 "void vpn_probe_count(enum vpn_stage stage, uint32_t value);",
                 "#define vpn_probe_timeout_us 200000u\n"
                 "#define vpn_probe_start() 0u\n"
                 "#define vpn_probe_stop(stage, value) ((void)sizeof(stage), (void)sizeof(value))\n"
                 "#define vpn_probe_count(stage, value) ((void)sizeof(stage), (void)sizeof(value))")
        sources = (
            "app/c6_socket_app.c", "services/c6_socket_service.c", "services/c6_tcp_target.c",
            "services/c6_provision.c",
            "platform/guition/c6_sdio_link.c", "platform/guition/c6_p4_wake.c",
            "platform/guition/usb_config_line.c",
        )
        includes = ("services", "platform/guition", "protocol")
        edit(main / "CMakeLists.txt", "register_component()", "register_component()\n"
             "target_sources(${COMPONENT_LIB} PRIVATE " +
             " ".join(f'"{(source / name).as_posix()}"' for name in sources) + ")\n"
             "target_include_directories(${COMPONENT_LIB} PRIVATE " +
             " ".join(f'"{(source / name).as_posix()}"' for name in includes) + ")")
        if tailnet_accept_probe:
            cmake = main / "CMakeLists.txt"
            anchor = "register_component()"
            experiment = source / "experiments/c6_tailnet_accept_probe.c"
            edit(cmake, anchor, anchor + "\n"
                 f'target_sources(${{COMPONENT_LIB}} PRIVATE "{experiment.as_posix()}")\n'
                 "target_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_TAILNET_ACCEPT_PROBE)\n")
            label += "-tailnet-accept-probe"
            if tailnet_accept_ota_trial:
                edit(cmake, anchor, anchor + "\n"
                     "target_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_TAILNET_ACCEPT_OTA_TRIAL)\n")
                label += "-ota-trial"
        if lp_poly_key:
            from lp_poly_build import instrument as instrument_lp_poly
            instrument_lp_poly(host, local_ml, source, here, edit)
            label += "-lp-poly"
        if live_profile:
            from c6_live_profile import instrument as instrument_live
            instrument_live(host, work, here, source, edit)
            label += "-live-profile"
        else:
            app = source / "app/c6_socket_app.c"
            edit(app, "esp_err_t c6_socket_app_start(void)\n{",
                 'esp_err_t c6_socket_app_start(void)\n{\n'
                 '    esp_log_level_set("wg_rekey", ESP_LOG_WARN);\n'
                 '    esp_log_level_set("lp_x25519", ESP_LOG_WARN);')
        if lp_x25519:
            from lp_x25519_build import instrument as instrument_lp_x25519
            instrument_lp_x25519(host, local_ml, source, edit)
            label += "-lp-x25519"
        if wg_rx_batch:
            from wg_rx_batch import instrument as instrument_wg_rx_batch
            instrument_wg_rx_batch(local_ml, here, edit, fixed=lp_x25519, profile_enabled=live_profile)
            label += "-wg-rx-batch"
        if lp_copy:
            from lp_copy_build import instrument as instrument_copy
            instrument_copy(host, work, local_ml, source, here, edit)
            label += "-lp-copy"
    if tcp_wnd_update is not None:
        label += f"-wnd-update{tcp_wnd_update}"
    command = (
        "$build = [scriptblock]::Create((Get-Content -Raw 'work/offload-bench/optimize/build-bulk.ps1')); "
        f"& $build c6 packet -ImageLabel {label} -ExperimentPath work/offload-bench/phases; exit $LASTEXITCODE"
    )
    subprocess.run(["pwsh", "-NoProfile", "-Command", command], cwd=work.parent, check=True)
finally:
    for path, data in originals.items():
        path.write_bytes(data)
