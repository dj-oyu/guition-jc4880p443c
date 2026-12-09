"""Attach the physical GUITION panel and per-core counters to the P4 bench."""


def instrument(bench, phase, edit):
    here = bench / "phases"
    platform = bench.parents[1] / "firmware/socket-offload/platform/guition"
    main = phase.parent
    official = bench.parents[1] / "official-assets/1-Demo/idf_examples/ESP-IDF_5.5.4/video_lcd_display/main/app_lcd.c"
    original = official.read_text(encoding="utf-8")
    marker = "static const st7701_lcd_init_cmd_t lcd_cmd[] = {"
    commands = original.split(marker, 1)[1].split("\n};", 1)[0]
    (main / "guition_st7701_init.inc").write_text(
        "/* Register sequence from the GUITION video_lcd_display sample, CC0-1.0. */\n"
        "static const panel_command_t guition_lcd_commands[] = {" + commands + "\n};\n",
        encoding="utf-8",
    )

    sdk = bench / "optimize/p4-tick.sdkconfig"
    for name in ("FREERTOS_USE_TRACE_FACILITY", "FREERTOS_GENERATE_RUN_TIME_STATS"):
        edit(sdk, f"# CONFIG_{name} is not set", f"CONFIG_{name}=y")
    edit(sdk, "# CONFIG_SPIRAM is not set",
         "CONFIG_SPIRAM=y\nCONFIG_SPIRAM_SPEED_80M=y\nCONFIG_SPIRAM_USE_MALLOC=y")
    cmake = main / "CMakeLists.txt"
    edit(cmake, "PRIV_REQUIRES esp_timer", "PRIV_REQUIRES esp_lcd esp_driver_jpeg esp_driver_ppa esp_driver_gpio esp_driver_ledc esp_hw_support esp_mm esp_timer")
    edit(cmake, 'SRCS "p4_sink.c"',
         f'SRCS "p4_sink.c" "{(platform / "p4_panel.c").as_posix()}" INCLUDE_DIRS "." "{platform.as_posix()}" "{here.as_posix()}"')
    edit(main / "p4_sink.c", '#include "p4_phase.h"', '#include "p4_panel.h"\n#include "p4_phase.h"')
    edit(main / "p4_sink.c", "    ESP_ERROR_CHECK(nvs_flash_init());",
         "    ESP_ERROR_CHECK(nvs_flash_init());\n    ESP_ERROR_CHECK(panel_video_init());")
    edit(phase, "    char line[256];\n    if (phase == 1) {", """    char line[256];
    bool display = phase == 1;
    p4_load_begin();
    if (phase == 1) {""")
    edit(phase, """            if (!phase_line(line, sizeof(line))) {
                return ESP_FAIL;
            }
        } while (*line);
    }""", """            if (!phase_line(line, sizeof(line))) {
                return ESP_FAIL;
            }
            if (!strcmp(line, "X-Bench-Display: off")) {
                display = false;
            }
        } while (*line);
    }""")
    edit(phase, "        uint32_t checksum = 0;\n        for (size_t remaining",
         """        uint8_t *image = NULL;
        if (display) {
            esp_err_t ret = panel_video_acquire(&image);
            if (ret != ESP_OK) {
                return ret;
            }
        }
        uint32_t checksum = 0;
        for (size_t remaining""")
    edit(phase, "            checksum = esp_rom_crc32_le(checksum, stream_read_buffer + read_pos, size);",
         """            if (display) {
                memcpy(image + frame_length - remaining, stream_read_buffer + read_pos, size);
            }
            checksum = esp_rom_crc32_le(checksum, stream_read_buffer + read_pos, size);""")
    edit(phase, "        phase_add_frame(checksum);\n        total += frame_length;",
         """        if (display) {
            panel_video_submit(image, frame_length);
        }
        phase_add_frame(checksum);
        total += frame_length;""")
    edit(phase, "    phase_pass(phase, total, start);",
         """    if (display) {
        esp_err_t ret = panel_video_finish(RUN_FRAMES);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    p4_load_end(display);
    phase_pass(phase, total, start);""")
