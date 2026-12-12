"""Build the instrumented C6 and P4 images for the local SDIO benchmark."""

from pathlib import Path
import subprocess
import sys


def instrument_c6(host, work, here, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, '#include "mjpeg_probe.h"', '#include "mjpeg_probe.h"\n#include "esp_timer.h"')
    edit(phase, "static int read_phase(void)", '#include "dma_relay.h"\n\nstatic int read_phase(void)')
    edit(phase, "static esp_err_t relay(bool remove_http_headers)",
         "static esp_err_t relay(bool remove_http_headers, bool batch)")
    source = phase.read_text(encoding="utf-8")
    edit(phase, source[source.index("    uint32_t offset = 0;"):source.index("done:\n")],
         "    result = drain(http, fd, false, batch);\n")
    edit(phase, "phase <= 4", "phase <= 7 && phase != 6")
    edit(phase, "if (phase == 4) {\n        ESP_RETURN_ON_ERROR(vpn_open()",
         "bool vpn = phase == 4 || phase == 7;\n    if (vpn) {\n        ESP_RETURN_ON_ERROR(vpn_open()")
    edit(phase, "(phase == 4 ? 1 : phase)", "(phase == 2 ? 2 : 1)")
    source = phase.read_text(encoding="utf-8")
    edit(phase, source[source.index("    if (phase == 4) {"):],
         """    if (vpn) {
        ESP_RETURN_ON_ERROR(vpn_request(), TAG, "Tailnet request failed");
        esp_err_t result = drain(NULL, -1, true, phase == 7);
        vpn_close();
        return result;
    }
    return relay(phase == 2, phase == 5);
}
""")
    temporary_header = here / "dma_relay.h"
    # The edit callback restores sources even if the build fails.
    edit(phase, '#include "dma_relay.h"', temporary_header.read_text(encoding="utf-8"))

    hal = work / "idf554/components/hal/sdio_slave_hal.c"
    edit(hal, "static void send_new_packet(sdio_slave_context_t *hal)",
         """static volatile uint32_t bench_link_starts;

uint32_t bench_sdio_link_starts(void)
{
    return bench_link_starts;
}

static void send_new_packet(sdio_slave_context_t *hal)""")
    edit(hal, "    sdio_slave_ll_send_start(hal->slc, (sdio_slave_ll_desc_t*)start_desc);",
         "    ++bench_link_starts;\n    sdio_slave_ll_send_start(hal->slc, (sdio_slave_ll_desc_t*)start_desc);")


def build_p4(here, perf=False, long_run=False, irq_ms=None, hold_ms=None, stream_mode=False, fenced=False,
             logical_tail=False, diagnose_stream=False, limit_cmd53=False, eight_dma_desc=False,
             pie_copy=False, compare_pie_copy=False, compact_relay=False, decode_reference=False,
             count_dma_only=False, borrow_rx=False, handoff_stats=False, pending_probe=None,
             timeline=False, live_timeline=False, rx_pool_backpressure=False, hardware=False,
             clock20=False, exact_rx_length=False, cmd53_8k=False, sample_phase_sweep=False,
             sample_phase1=False, panel_mjpeg=False, socket_offload=False, socket_rx_profile=False, socket_path_bench=None, socket_uncached_desc=False, socket_rx_ab=False, socket_uncached_rx=False, socket_batched_rx_sync=False, no_c6=False):
    bench = here.parent
    work = bench.parent
    originals = {}

    def edit(path, old, new):
        data = path.read_bytes()
        originals.setdefault(path, data)
        source = data.decode("utf-8").replace("\r\n", "\n")
        if source.count(old) != 1:
            raise ValueError(f"Expected one {old!r} in {path}")
        path.write_bytes(source.replace(old, new).encode("utf-8"))

    try:
        label = "dma-perf" if perf else "dma-profile"
        if hardware:
            config = bench / "optimize/p4-tick.sdkconfig"
            edit(config, "CONFIG_PARTITION_TABLE_SINGLE_APP=y", "# CONFIG_PARTITION_TABLE_SINGLE_APP is not set")
            edit(config, "# CONFIG_PARTITION_TABLE_CUSTOM is not set", "CONFIG_PARTITION_TABLE_CUSTOM=y")
            for name, original in (("CUSTOM_FILENAME", "partitions.csv"), ("FILENAME", "partitions_singleapp.csv")):
                edit(config, f'CONFIG_PARTITION_TABLE_{name}="{original}"',
                     f'CONFIG_PARTITION_TABLE_{name}="partitions-guition.csv"')
            edit(config, "CONFIG_PARTITION_TABLE_OFFSET=0x8000", "CONFIG_PARTITION_TABLE_OFFSET=0x9000")
        if clock20:
            config = bench / "optimize/p4-tick.sdkconfig"
            for key in ("CONFIG_ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ", "CONFIG_ESP_SDIO_CLOCK_FREQ_KHZ"):
                edit(config, f"{key}=40000", f"{key}=20000")
        if long_run:
            label += "-300"
            edit(bench / "p4-bulk/main/frame_wire.h", "RUN_FRAMES = 30,", "RUN_FRAMES = 300,")
        if perf:
            config = bench / "optimize/p4-tick.sdkconfig"
            edit(config, "CONFIG_COMPILER_OPTIMIZATION_DEBUG=y", "# CONFIG_COMPILER_OPTIMIZATION_DEBUG is not set")
            edit(config, "# CONFIG_COMPILER_OPTIMIZATION_PERF is not set", "CONFIG_COMPILER_OPTIMIZATION_PERF=y")
        if stream_mode:
            config = bench / "optimize/p4-tick.sdkconfig"
            for stem in ("CONFIG_ESP_HOSTED_SDIO", "CONFIG_ESP_SDIO"):
                edit(config, f"{stem}_OPTIMIZATION_RX_NONE=y", f"# {stem}_OPTIMIZATION_RX_NONE is not set")
                edit(config, f"# {stem}_OPTIMIZATION_RX_STREAMING_MODE is not set",
                     f"{stem}_OPTIMIZATION_RX_STREAMING_MODE=y")
            label += "-stream"
        driver = work / "idf554/components/esp_driver_sdmmc/src/sdmmc_transaction.c"
        edit(driver, '#include "esp_pm.h"', '#include "esp_pm.h"\n#include "esp_timer.h"')
        cmake = driver.parents[1] / "CMakeLists.txt"
        source = cmake.read_text(encoding="utf-8")
        if "esp_timer" not in source:
            edit(cmake, "PRIV_REQUIRES ", "PRIV_REQUIRES esp_timer ")
        edit(driver, "static QueueHandle_t s_request_mutex;", """// Monotonic totals for SDIO function 1 FIFO reads only.
volatile uint32_t bench_dma_starts, bench_dma_bytes, bench_dma_us, bench_dma_max;
static QueueHandle_t s_request_mutex;""")
        edit(driver, "    esp_err_t ret;\n    xSemaphoreTake(s_request_mutex, portMAX_DELAY);",
             """    esp_err_t ret;
    int64_t dma_started = 0;
    xSemaphoreTake(s_request_mutex, portMAX_DELAY);""")
        edit(driver, "        sdmmc_host_dma_prepare(cmdinfo->data, cmdinfo->datalen, cmdinfo->blklen);",
             """        if (cmdinfo->opcode == SD_IO_RW_EXTENDED &&
            !(cmdinfo->arg & (1U << 31)) &&
            ((cmdinfo->arg >> SD_ARG_CMD53_FUNC_SHIFT) & SD_ARG_CMD53_FUNC_MASK) == 1 &&
            ((cmdinfo->arg >> SD_ARG_CMD53_REG_SHIFT) & SD_ARG_CMD53_REG_MASK) >= 0x10000) {
            dma_started = esp_timer_get_time();
            ++bench_dma_starts;
            bench_dma_bytes += cmdinfo->datalen;
            if (cmdinfo->datalen > bench_dma_max) {
                bench_dma_max = cmdinfo->datalen;
            }
        }
        sdmmc_host_dma_prepare(cmdinfo->data, cmdinfo->datalen, cmdinfo->blklen);""")
        edit(driver, "out:\n", """out:
    if (dma_started) {
        bench_dma_us += esp_timer_get_time() - dma_started;
    }
""")
        if count_dma_only:
            edit(driver, "    int64_t dma_started = 0;\n", "")
            edit(driver, "            dma_started = esp_timer_get_time();\n", "")
            edit(driver, "    if (dma_started) {\n        bench_dma_us += esp_timer_get_time() - dma_started;\n    }\n", "")
            label += "-dma-counts"
        p4 = bench / "p4-bulk/main/p4_phase.h"
        edit(p4, "static uint32_t relay_offset;", """extern volatile uint32_t bench_dma_starts, bench_dma_bytes, bench_dma_us, bench_dma_max;
static uint32_t dma_starts_begin, dma_bytes_begin, dma_us_begin;
static uint32_t relay_offset, relay_packets;""")
        edit(p4, '    ESP_LOGI("phase_bench", "PASS',
             '''    ESP_LOGI("dma_p4", "PACKETS=%" PRIu32 " payload_bytes=%" PRIu32
             " dma_prepare=%" PRIu32 " dma_bytes=%" PRIu32 " dma_guest_us=%" PRIu32 " max_cmd53=%" PRIu32,
             relay_packets, relay_offset, bench_dma_starts - dma_starts_begin,
             bench_dma_bytes - dma_bytes_begin, bench_dma_us - dma_us_begin, bench_dma_max);
    ESP_LOGI("phase_bench", "PASS''')
        edit(p4, "        xQueueOverwrite(phase_queue, &header.length);", """        dma_starts_begin = bench_dma_starts;
        dma_bytes_begin = bench_dma_bytes;
        dma_us_begin = bench_dma_us;
        bench_dma_max = 0;
        xQueueOverwrite(phase_queue, &header.length);""")
        edit(p4, "    relay_offset += size;", "    relay_offset += size;\n    ++relay_packets;")
        edit(p4, "xStreamBufferSend(phase_stream, payload, size, 0) != size",
             "xStreamBufferSend(phase_stream, payload, size, pdMS_TO_TICKS(3000)) != size")
        edit(p4.with_name("p4_sink.c"), "xQueueReceive(phase_queue, &phase, pdMS_TO_TICKS(20000))",
             "xQueueReceive(phase_queue, &phase, pdMS_TO_TICKS(100000))")
        if irq_ms is not None:
            from sdio_irq_probe import instrument
            instrument(bench, edit, irq_ms)
            label += f"-irq{irq_ms}"
        if hold_ms is not None:
            from sdio_irq_probe import delay_after_irq
            delay_after_irq(bench, edit, hold_ms)
            label += f"-hold{hold_ms}"
        if fenced:
            from sdio_stream_buffer import fence
            fence(bench, edit)
            label += "-fenced"
        if diagnose_stream:
            sdio_driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
            edit(sdio_driver, "\t// break up the data stream into packets to send to the queue",
                 "\tconst uint32_t initial_len = buf_len;\n"
                 "\t// break up the data stream into packets to send to the queue")
            edit(sdio_driver, "\t\tif (!is_valid_sdio_rx_packet(buf, &len, &offset)) {",
                 "\t\tif (buf_len < sizeof(struct esp_payload_header) ||\n"
                 "\t\t    !is_valid_sdio_rx_packet(buf, &len, &offset)) {")
            edit(sdio_driver, '\t\t\tESP_LOGE(TAG, "Dropping packet(s) from stream");',
                 '''\t\t\tESP_LOGE(TAG, "Invalid stream header: burst=%" PRIu32 " position=%" PRIu32 " left=%" PRIu32,
                     initial_len, initial_len - buf_len, buf_len);
            ESP_LOG_BUFFER_HEX_LEVEL(TAG, buf, H_MIN(buf_len, 24), ESP_LOG_ERROR);
            ESP_LOGE(TAG, "Dropping packet(s) from stream");''')
            edit(p4, "    if (header.offset != relay_offset ||\n"
                     "        esp_rom_crc32_le(0, payload, size) != header.crc ||\n"
                     "        xStreamBufferSend(phase_stream, payload, size, pdMS_TO_TICKS(3000)) != size) {",
                 '''    uint32_t checksum = esp_rom_crc32_le(0, payload, size);
    size_t queued = 0;
    if (header.offset == relay_offset && checksum == header.crc) {
        queued = xStreamBufferSend(phase_stream, payload, size, pdMS_TO_TICKS(3000));
    }
    if (queued != size) {
        ESP_LOGE("phase_bench", "Relay detail: expected=%" PRIu32 " actual=%" PRIu32
                 " bytes=%zu queued=%zu crc=%08" PRIx32 "/%08" PRIx32,
                 relay_offset, header.offset, size, queued, checksum, header.crc);''')
            label += "-diagnose"
        if limit_cmd53:
            port = bench / "p4-bulk/local/espressif__esp_hosted/host/port/esp/freertos/src/port_esp_hosted_host_sdio.c"
            max_blocks = 16 if cmd53_8k else 32
            edit(port, "\t\tblocks = H_SDIO_RX_BLOCKS_TO_TRANSFER(remainder);",
                 "\t\tblocks = H_SDIO_RX_BLOCKS_TO_TRANSFER(remainder);\n"
                 f"\t\tif (blocks > {max_blocks}) {{\n\t\t\tblocks = {max_blocks};\n\t\t}}")
            label += "-cmd53-8k" if cmd53_8k else "-cmd53-16k"
        if exact_rx_length:
            driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
            begin = "#if H_SDIO_RX_BLOCK_ONLY_XFER\n\t\t\t/* Extend the transfer length"
            source = driver.read_text(encoding="utf-8")
            start = source.index(begin)
            middle = source.index("#else\n", start)
            end = source.index("#endif\n", middle)
            edit(driver, source[start:end + len("#endif\n")], source[middle + len("#else\n"):end])
            port = bench / "p4-bulk/local/espressif__esp_hosted/host/port/esp/freertos/src/port_esp_hosted_host_sdio.c"
            for kind in ("blocks", "bytes"):
                call = f"sdmmc_io_read_{kind}(card, function, addr, ptr, size);"
                edit(port, f"{call}\n\t\tif (res)\n\t\t\treturn res;",
                     f'{call}\n\t\tif (res) {{\n\t\t\tESP_LOGE(TAG, "CMD53 read_{kind}: bytes=%u error=0x%x", (unsigned)size, (unsigned)res);\n\t\t\treturn res;\n\t\t}}')
            label += "-exact-rx"
        if sample_phase_sweep or sample_phase1:
            port = bench / "p4-bulk/local/espressif__esp_hosted/host/port/esp/freertos/src/port_esp_hosted_host_sdio.c"
            phase_anchor = "\tconfig.max_freq_khz = sdio_config->clock_freq_khz;"
        if sample_phase1:
            edit(port, phase_anchor, phase_anchor + "\n\tconfig.input_delay_phase = SDMMC_DELAY_PHASE_1;")
            label += "-sample-phase1"
        if sample_phase_sweep:
            edit(port, '#include "esp_log.h"',
                 '#include "esp_log.h"\n#include "esp_attr.h"\n\n'
                 'static RTC_NOINIT_ATTR uint32_t bench_sdio_phase_cookie;\n'
                 'static RTC_NOINIT_ATTR uint32_t bench_sdio_next_phase;\n'
                 'static uint32_t bench_sdio_phase;')
            edit(port, phase_anchor,
                 """\tconfig.max_freq_khz = sdio_config->clock_freq_khz;
    if (bench_sdio_phase == 0) {
        if (bench_sdio_phase_cookie != 0x5344494f || bench_sdio_next_phase < 1 || bench_sdio_next_phase > 3) {
            bench_sdio_phase_cookie = 0x5344494f;
            bench_sdio_next_phase = 1;
        }
        bench_sdio_phase = bench_sdio_next_phase;
        bench_sdio_next_phase = bench_sdio_phase % 3 + 1;
    }
    config.input_delay_phase = (sdmmc_delay_phase_t)bench_sdio_phase;
    ESP_LOGI(TAG, "SDIO input sampling phase %u of 3", (unsigned)bench_sdio_phase);""")
            label += "-sample-sweep"
        if eight_dma_desc:
            sdmmc_host = work / "idf554/components/esp_driver_sdmmc/src/sdmmc_host.c"
            edit(sdmmc_host, "#define SDMMC_DMA_DESC_CNT  4", "#define SDMMC_DMA_DESC_CNT  8")
            label += "-8desc"
        if pie_copy or compare_pie_copy:
            from pie_copy_profile import instrument
            instrument(bench, p4, edit, compare=compare_pie_copy, timed=not count_dma_only)
            label += "-pie-compare" if compare_pie_copy else "-pie-copy"
        if logical_tail:
            edit(p4, "    size_t size = length - sizeof(header);",
                 """    size_t size = length - sizeof(header);
    if (header.length > size) {
        ESP_LOGE("phase_bench", "Invalid logical payload length");
        relay_error = true;
        return true;
    }
    if (header.length) {
        size = header.length;
    }""")
            label += "-tail"
        if compact_relay:
            from compact_relay import instrument_p4 as instrument_compact
            instrument_compact(p4, edit)
            label += "-compact-relay"
        if panel_mjpeg:
            from p4_panel_build import instrument as instrument_panel
            instrument_panel(bench, p4, edit)
            label += "-mjpeg-panel"
        if decode_reference:
            from decode_reference import instrument as instrument_decode
            instrument_decode(bench, p4, edit)
            label += "-decode"
        if borrow_rx:
            from p4_borrowed_rx import instrument as instrument_borrowed
            instrument_borrowed(bench, p4, edit)
            label += "-borrow-rx"
        if rx_pool_backpressure:
            from p4_rx_pool_backpressure import instrument as instrument_rx_pool_backpressure
            instrument_rx_pool_backpressure(bench, p4, edit)
            label += "-rx-pool-backpressure"
        if handoff_stats:
            from sdio_stream_buffer import measure_handoff
            measure_handoff(bench, p4, edit)
            label += "-handoff-stats"
        if pending_probe:
            from sdio_pending_probe import instrument as instrument_pending
            instrument_pending(bench, p4, edit, drain=pending_probe == "drain")
            label += "-pending-" + pending_probe
        if timeline:
            from sdio_timeline import instrument as instrument_timeline
            instrument_timeline(bench, p4, edit)
            label += "-timeline"
        if live_timeline:
            from sdio_timeline import live_samples
            live_samples(bench, edit)
            label += "-live"
        if hardware:
            label += "-lan-hardware"
        if clock20:
            label += "-sdio20mhz"
        if socket_offload or no_c6:
            label = "no-c6" if no_c6 else "socket-offload"
            main = bench / "p4-bulk/main"
            source = work.parent / "firmware/socket-offload"
            if no_c6:
                edit(bench / "optimize/p4-tick.sdkconfig", "CONFIG_ESP_HOSTED_ENABLED=y",
                     "# CONFIG_ESP_HOSTED_ENABLED is not set")
                # GUITION's samples run the PSRAM at 200 MHz. The C6 build keeps the 80 MHz its SDIO path was tuned on.
                edit(bench / "optimize/p4-tick.sdkconfig", "CONFIG_SPIRAM_SPEED_80M=y",
                     "CONFIG_SPIRAM_SPEED_200M=y")
            else:
                driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
                anchor = "void check_if_max_freq_used(uint8_t chip_type)"
                edit(driver, anchor, """esp_err_t guition_sdio_credit_send(void *packet, uint16_t size,
        void (*release)(void *))
{
    return esp_hosted_tx(ESP_TEST_IF, 0, packet, size, 0, packet, release, 0);
}

""" + anchor)
                edit(driver.parents[3] / "api/src/esp_hosted_api.c",
                     "ESP_ERROR_CHECK_WITHOUT_ABORT(transport_drv_reconfigure());\n\treturn ESP_OK;",
                     "return transport_drv_reconfigure();")
                edit(driver.parent.parent / "transport_drv.c",
                     "static int retry_slave_connection = 0;",
                     "int retry_slave_connection = 0;")
            common = source.parent / "common"
            mu = source.parent / "components/mu_render"
            kana = source.parent / "components/p4_kana_keyboard"
            probe = source.parent / "components/probe_tools"
            lua = source.parent / "components/probe_lua"
            agent = source.parent / "components/zclaw_agent"
            svg = source.parent / "components/svg_renderer"
            edit(bench / "p4-bulk/CMakeLists.txt", "project(offload_sink)",
                 'list(APPEND EXTRA_COMPONENT_DIRS ' +
                 " ".join(f'"{component.as_posix()}"' for component in (mu, kana, probe, lua, agent, svg)) +
                 ')\nproject(offload_sink)')
            edit(main / "p4_sink.c", (main / "p4_sink.c").read_text(encoding="utf-8"),
                 (source / "app/p4_socket_viewer.c").read_text(encoding="utf-8"))
            if socket_path_bench:
                from socket_path_bench import instrument as instrument_path_bench
                instrument_path_bench(main / "p4_sink.c", source / "services/p4_socket_transport.c", socket_path_bench, edit, rx_ab=socket_rx_ab)
                label += "-path-bench"
            if socket_rx_profile:
                from sdio_timeline import instrument_socket_rx
                instrument_socket_rx(driver, main / "p4_sink.c", edit, hold_ms)
                from sdio_cache_profile import instrument_cache
                instrument_cache(bench, driver, edit)
                label += "-rx-profile"
                if socket_uncached_desc:
                    from sdio_uncached_descriptors import instrument_uncached_descriptors
                    instrument_uncached_descriptors(bench, edit)
                    label += "-uncached-desc"
                if socket_rx_ab:
                    from sdio_uncached_rx import instrument_read_cost, instrument_uncached_rx
                    instrument_read_cost(driver, edit)
                    label += "-rx-ab"
                    if socket_uncached_rx:
                        instrument_uncached_rx(bench, driver, edit)
                        label += "-uncached-rx"
                if socket_batched_rx_sync:
                    from sdio_uncached_rx import instrument_batched_rx_sync
                    instrument_batched_rx_sync(bench, driver, edit)
                    label += "-batched-rx-sync"
            sources = (
                source / "platform/guition/p4_sdio_socket.c", source / "platform/guition/usb_config_line.c",
                source / "services/p4_socket_transport.c", source / "platform/guition/p4_touch.c",
                source / "platform/guition/p4_touch_lp.c",
                source / "app/p4_video_hud.c", source / "app/p4_launcher.c",
                source / "app/p4_settings.c",
                source / "app/p4_rss.c", source / "app/p4_standby.c", common / "mjpeg_multipart.c",
                source / "app/p4_workspace.c", source / "app/p4_agent_view.c",
                source / "app/p4_agent_runtime.c", source / "app/p4_device_catalog.c",
                source / "app/p4_agent_store.c",
                source / "app/p4_agent_markup.c",
                source / "app/p4_pc_setup.c", source / "app/p4_drawing.c", source / "app/p4_signage.c", source / "app/p4_svg_draw.c",
                source / "services/zero_wire_feed.c",
            )
            if not no_c6:
                sources += (source / "app/p4_network_settings.c",)
            for old, new in (
                ("CONFIG_FATFS_LFN_NONE=y", "# CONFIG_FATFS_LFN_NONE is not set"),
                ("# CONFIG_FATFS_LFN_HEAP is not set",
                 "CONFIG_FATFS_LFN_HEAP=y\nCONFIG_FATFS_API_ENCODING_UTF_8=y"),
                ("# CONFIG_FATFS_USE_LABEL is not set", "CONFIG_FATFS_USE_LABEL=y"),
            ):
                edit(bench / "optimize/p4-tick.sdkconfig", old, new)
            # The bundled FatFs implements exFAT but ESP-IDF 5.5 exposes no Kconfig switch.
            edit(work / "idf554/components/fatfs/src/ffconf.h",
                 "#define FF_FS_EXFAT\t\t0", "#define FF_FS_EXFAT\t\t1")
            if "--probe-sftp" in sys.argv[2:]:
                sources += (source / "app/p4_probe.c",)
                label += "-probe-sftp"
            if c6_ota_trial:
                sources += (source / "experiments/p4_c6_ota_trial.c",)
                cmake = main / "CMakeLists.txt"
                current = cmake.read_text(encoding="utf-8")
                edit(cmake, current, current + "\n"
                     f'configure_file("{c6_ota_trial.as_posix()}" "${{CMAKE_CURRENT_BINARY_DIR}}/c6_ota_trial.bin" COPYONLY)\n'
                     'target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_BINARY_DIR}/c6_ota_trial.bin" BINARY)\n'
                     'target_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_C6_OTA_TRIAL)\n')
                label += "-c6-ota-trial"
            includes = (source / "app", source / "services", source / "protocol", common)
            edit(main / "CMakeLists.txt", 'SRCS "p4_sink.c"',
                 'SRCS "p4_sink.c" ' + " ".join(f'"{path.as_posix()}"' for path in sources))
            edit(main / "CMakeLists.txt", 'INCLUDE_DIRS "."',
                 'INCLUDE_DIRS "." ' + " ".join(f'"{path.as_posix()}"' for path in includes))
            edit(main / "CMakeLists.txt", "PRIV_REQUIRES ",
                 "PRIV_REQUIRES esp_http_client esp_driver_usb_serial_jtag esp_driver_i2c "
                 "mbedtls tcp_transport http_parser mu_render p4_kana_keyboard probe_tools probe_lua zclaw_agent svg_renderer "
                 "ulp fatfs sdmmc esp_driver_sdmmc esp_driver_gpio esp_hw_support esp_event json ")
            if not socket_path_bench:
                cmake = main / "CMakeLists.txt"
                current = cmake.read_text(encoding="utf-8")
                edit(cmake, current, current + "\n"
                     "target_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_PANEL_LAUNCHER)\n")
            if no_c6:
                cmake = main / "CMakeLists.txt"
                current = cmake.read_text(encoding="utf-8")
                edit(cmake, current, current + "\n"
                     "target_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_NO_C6)\n")
            if "--signage-bench" in sys.argv[2:]:
                cmake = main / "CMakeLists.txt"
                current = cmake.read_text(encoding="utf-8")
                edit(cmake, current, current + "\n"
                     "target_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_SIGNAGE_BENCH)\n")
            if "--probe-sftp" in sys.argv[2:]:
                cmake = main / "CMakeLists.txt"
                current = cmake.read_text(encoding="utf-8")
                edit(cmake, current, current + "\n"
                     "target_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_PROBE_SFTP)\n")
            edit(bench / "optimize/p4-tick.sdkconfig",
                 "# CONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT is not set",
                 "CONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT=y")
            # A draft save can disable the flash cache while the LCD is scanning out.
            edit(bench / "optimize/p4-tick.sdkconfig",
                 "# CONFIG_LCD_DSI_ISR_CACHE_SAFE is not set",
                 "CONFIG_LCD_DSI_ISR_CACHE_SAFE=y")
            edit(bench / "optimize/p4-tick.sdkconfig", "# CONFIG_ULP_COPROC_ENABLED is not set",
                 "CONFIG_ULP_COPROC_ENABLED=y\nCONFIG_ULP_COPROC_TYPE_LP_CORE=y\nCONFIG_ULP_COPROC_RESERVE_MEM=4096")
            cmake = main / "CMakeLists.txt"
            current = cmake.read_text(encoding="utf-8")
            touch = source / "platform/guition"
            edit(cmake, current, current + "\n" +
                 'target_include_directories(${COMPONENT_LIB} INTERFACE '
                 '"${IDF_PATH}/components/esp_driver_uart/include" '
                 '"${IDF_PATH}/components/esp_driver_i2s/include" '
                 '"${IDF_PATH}/components/esp_adc/include" "${IDF_PATH}/components/esp_adc/esp32p4/include")\n' +
                 f'ulp_embed_binary(p4_touch_wake_lp "{(touch / "p4_touch_lp_program.c").as_posix()}" '
                 f'"{(touch / "p4_touch_lp.c").as_posix()}")\n')
            if not no_c6:
                hook = "\trelease_slave_reset_gpio_post_wakeup();"
                edit(driver, hook, hook + """
    extern bool guition_deep_resume_preserve_c6(void);
    if (guition_deep_resume_preserve_c6()) {
        const int rc = transport_card_init(bus_handle, CARD_INIT_TIMEOUT_MS);
        if (rc == ESP_OK) {
            set_transport_state(TRANSPORT_RX_ACTIVE);
        }
        return rc;
    }
""")
        if "--standby-bench" in sys.argv[2:]:
            cmake = bench / "p4-bulk/main/CMakeLists.txt"
            current = cmake.read_text(encoding="utf-8")
            edit(cmake, current, current + "\ntarget_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_STANDBY_BENCH)\n")
            label += "-standby-bench"
        if "--frame-timing" in sys.argv[2:]:
            cmake = bench / "p4-bulk/main/CMakeLists.txt"
            current = cmake.read_text(encoding="utf-8")
            edit(cmake, current, current + "\ntarget_compile_definitions(${COMPONENT_LIB} PRIVATE GUITION_FRAME_TIMING)\n")
            label += "-frame-timing"
        command = (
            "$build = [scriptblock]::Create((Get-Content -Raw 'work/offload-bench/optimize/build-bulk.ps1')); "
            f"& $build p4 tick -ImageLabel {label}; exit $LASTEXITCODE"
        )
        subprocess.run(["pwsh", "-NoProfile", "-Command", command], cwd=work.parent, check=True)
    finally:
        for path, data in originals.items():
            path.write_bytes(data)


if __name__ == "__main__":
    here = Path(__file__).resolve().parent
    hold_options = {f"--hold{ms}": ms for ms in (1, 2, 4, 6, 8, 10)}
    interval_options = {"--irq1", "--irq5", *hold_options}
    flags = {"--perf", "--long", "--stream", "--fenced", "--logical-tail", "--diagnose-stream",
             "--limit-cmd53", "--eight-dma-desc", "--pie-copy", "--compare-pie-copy", "--compact-relay",
             "--decode-reference", "--dma-counts", "--borrow-rx", "--handoff-stats",
             "--pending-observe", "--pending-drain", "--timeline", "--timeline-live", "--rx-pool-backpressure",
             "--hardware", "--clock20", "--exact-rx-length", "--cmd53-8k", "--sample-phase-sweep",
             "--sample-phase1", "--panel-mjpeg", "--socket-offload", "--socket-rx-profile", "--socket-uncached-desc", "--socket-rx-ab", "--socket-uncached-rx", "--socket-batched-rx-sync", "--frame-timing", "--standby-bench"}
    flags.update(("--probe-sftp", "--no-c6", "--signage-bench"))
    path_args = [arg for arg in sys.argv[2:] if arg.startswith("--socket-path-bench=")]
    ota_args = [arg for arg in sys.argv[2:] if arg.startswith("--c6-ota-trial-image=")]
    c6_ota_trial = None
    if ota_args:
        if len(ota_args) != 1 or "--socket-offload" not in sys.argv[2:] or path_args or any(
            flag in sys.argv[2:] for flag in ("--probe-sftp", "--standby-bench")
        ):
            raise SystemExit("--c6-ota-trial-image requires the standard socket-offload build")
        c6_ota_trial = Path(ota_args[0].partition("=")[2]).resolve(strict=True)
        if any(ch in c6_ota_trial.as_posix() for ch in ('"', "$", ";")):
            raise SystemExit("Unsupported OTA trial image path")
        image = c6_ota_trial.read_bytes()
        if not image.startswith(b"\xe9") or len(image) > 1920 * 1024 or any(
            marker not in image for marker in (b"GUITION C6 TCP probe", b"Restoring previous C6 OTA slot")
        ):
            raise SystemExit("Expected a C6 TCP probe image with timed slot restoration")
    path_bench = path_args[0].split("=", 1)[1] if path_args else None
    if len(path_args) > 1 or path_args and "--socket-offload" not in sys.argv[2:]:
        raise SystemExit("--socket-path-bench is a single LAN,TAILNET IPv4 pair and requires --socket-offload")
    if (sys.argv[1:2] != ["p4"] or set(sys.argv[2:]) - (flags | interval_options | set(path_args) | set(ota_args))
            or len(set(sys.argv[2:]) & interval_options) > 1):
        raise SystemExit("Usage: dma_profile.py p4 [--perf] [--long] [--stream] [--fenced] [--logical-tail] "
                         "[--diagnose-stream] [--limit-cmd53] [--eight-dma-desc] [--pie-copy|--compare-pie-copy] "
                         "[--irq1|--irq5|--hold1|--hold2|--hold4|--hold6|--hold8|--hold10] "
                         "[--compact-relay] [--decode-reference] [--dma-counts] [--borrow-rx] [--handoff-stats] "
                         "[--rx-pool-backpressure] [--hardware] [--clock20] [--exact-rx-length] [--cmd53-8k] "
                         "[--sample-phase-sweep|--sample-phase1] [--panel-mjpeg] [--socket-offload] [--socket-rx-profile] [--no-c6]")
    no_c6 = "--no-c6" in sys.argv[2:]
    if no_c6 and (not {"--hardware", "--panel-mjpeg"} <= set(sys.argv[2:]) or
                  {"--socket-offload", "--standby-bench", "--frame-timing"} & set(sys.argv[2:])):
        raise SystemExit("--no-c6 requires --hardware --panel-mjpeg and a launcher build without SDIO diagnostics")
    if "--frame-timing" in sys.argv[2:] and "--panel-mjpeg" not in sys.argv[2:]:
        raise SystemExit("--frame-timing requires --panel-mjpeg")
    if "--panel-mjpeg" in sys.argv[2:] and (
        "--hardware" not in sys.argv[2:] or "--decode-reference" in sys.argv[2:]
    ):
        raise SystemExit("--panel-mjpeg requires --hardware and cannot use --decode-reference")
    if "--socket-offload" in sys.argv[2:] and "--panel-mjpeg" not in sys.argv[2:]:
        raise SystemExit("--socket-offload requires --panel-mjpeg")
    if "--probe-sftp" in sys.argv[2:] and (
            "--socket-offload" not in sys.argv[2:] or path_bench or "--standby-bench" in sys.argv[2:]):
        raise SystemExit("--probe-sftp requires the normal --socket-offload launcher build")
    if "--socket-batched-rx-sync" in sys.argv[2:] and (
            not {"--stream", "--socket-offload", "--socket-rx-profile"} <= set(sys.argv[2:]) or
            "--socket-uncached-rx" in sys.argv[2:]):
        raise SystemExit("--socket-batched-rx-sync requires profiled cached socket RX in Stream Mode")
    if "--socket-uncached-rx" in sys.argv[2:] and "--socket-rx-ab" not in sys.argv[2:]:
        raise SystemExit("--socket-uncached-rx requires --socket-rx-ab")
    if "--socket-rx-ab" in sys.argv[2:] and (not path_bench or not {"--socket-rx-profile", "--socket-uncached-desc", "--pie-copy"} <= set(sys.argv[2:])):
        raise SystemExit("--socket-rx-ab requires path benchmark, RX profile, uncached descriptors and PIE copy")
    if "--socket-uncached-desc" in sys.argv[2:] and "--socket-rx-profile" not in sys.argv[2:]:
        raise SystemExit("--socket-uncached-desc requires --socket-rx-profile")
    if "--socket-rx-profile" in sys.argv[2:] and not {"--socket-offload", "--stream", "--fenced"} <= set(sys.argv[2:]):
        raise SystemExit("--socket-rx-profile requires --socket-offload --stream --fenced")
    if {"--sample-phase-sweep", "--sample-phase1"} <= set(sys.argv[2:]):
        raise SystemExit("Select one SDIO input sampling mode")
    if "--borrow-rx" in sys.argv[1:] and "--compact-relay" not in sys.argv[1:]:
        raise SystemExit("--borrow-rx requires --compact-relay")
    if "--rx-pool-backpressure" in sys.argv[1:] and not {"--borrow-rx", "--stream", "--fenced"} <= set(sys.argv[2:]):
        raise SystemExit("--rx-pool-backpressure requires --borrow-rx --stream --fenced")
    if "--handoff-stats" in sys.argv[1:] and not {"--fenced", "--pie-copy"} <= set(sys.argv[2:]):
        raise SystemExit("--handoff-stats requires --fenced and --pie-copy")
    pending = [option for option in ("observe", "drain") if f"--pending-{option}" in sys.argv[2:]]
    if pending and (len(pending) != 1 or "--stream" not in sys.argv[2:]):
        raise SystemExit("Select one pending mode with --stream")
    if "--timeline" in sys.argv[1:] and not {"--hold6", "--handoff-stats"} <= set(sys.argv[2:]):
        raise SystemExit("--timeline requires --hold6 and --handoff-stats")
    if "--timeline-live" in sys.argv[1:] and "--timeline" not in sys.argv[2:]:
        raise SystemExit("--timeline-live requires --timeline")
    irq_ms = 1 if "--irq1" in sys.argv[1:] else 5 if "--irq5" in sys.argv[1:] else None
    hold_ms = next((hold_options[flag] for flag in sys.argv[2:] if flag in hold_options), None)
    hardware_socket_viewer = path_bench is None and {
        "--hardware", "--socket-offload", "--socket-rx-profile", "--stream", "--fenced", "--pie-copy",
    } <= set(sys.argv[2:])
    build_p4(here, "--perf" in sys.argv[1:], "--long" in sys.argv[1:], irq_ms, hold_ms,
             "--stream" in sys.argv[1:], "--fenced" in sys.argv[1:], "--logical-tail" in sys.argv[1:],
             "--diagnose-stream" in sys.argv[1:], bool({"--limit-cmd53", "--cmd53-8k"} & set(sys.argv[1:])),
             "--eight-dma-desc" in sys.argv[1:], "--pie-copy" in sys.argv[1:], "--compare-pie-copy" in sys.argv[1:],
             "--compact-relay" in sys.argv[1:], "--decode-reference" in sys.argv[1:],
             "--dma-counts" in sys.argv[1:], "--borrow-rx" in sys.argv[1:], "--handoff-stats" in sys.argv[1:],
             pending[0] if pending else None, "--timeline" in sys.argv[1:], "--timeline-live" in sys.argv[1:],
             rx_pool_backpressure="--rx-pool-backpressure" in sys.argv[1:], hardware="--hardware" in sys.argv[1:],
             clock20="--clock20" in sys.argv[1:], exact_rx_length="--exact-rx-length" in sys.argv[1:],
             cmd53_8k="--cmd53-8k" in sys.argv[1:], sample_phase_sweep="--sample-phase-sweep" in sys.argv[1:],
             sample_phase1="--sample-phase1" in sys.argv[1:], panel_mjpeg="--panel-mjpeg" in sys.argv[1:],
             socket_offload="--socket-offload" in sys.argv[1:],
             socket_rx_profile="--socket-rx-profile" in sys.argv[1:],
             socket_path_bench=path_bench,
             socket_uncached_desc="--socket-uncached-desc" in sys.argv[1:],
             socket_rx_ab="--socket-rx-ab" in sys.argv[1:],
             socket_uncached_rx="--socket-uncached-rx" in sys.argv[1:],
             socket_batched_rx_sync=hardware_socket_viewer or "--socket-batched-rx-sync" in sys.argv[1:],
             no_c6=no_c6)
