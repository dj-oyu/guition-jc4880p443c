"""Add local TCP and direct WireGuard receive-only phases to the same C6 image."""


def instrument(host, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "static esp_err_t drain(esp_http_client_handle_t",
         "static bool receive_only;\n\nstatic esp_err_t drain(esp_http_client_handle_t")
    edit(phase, "    size_t used = 0;", """    size_t used = 0;
    uint32_t body_crc = 0, body_bytes = 0, header_tail = 0;
    int64_t checksum_us = 0;
    bool header_complete = false;""")
    edit(phase, "            wire.header = (jpeg_chunk_t){0, 0, sent, esp_rom_crc32_le(0, wire.bytes, used)};",
         """            if (receive_only) {
                start = esp_timer_get_time();
                size_t body_start = 0;
                while (body_start < used && !header_complete) {
                    header_tail = (header_tail << 8) | wire.bytes[body_start++];
                    header_complete = header_tail == 0x0d0a0d0a;
                }
                if (header_complete) {
                    body_crc = esp_rom_crc32_le(body_crc, wire.bytes + body_start, used - body_start);
                    body_bytes += used - body_start;
                }
                checksum_us += esp_timer_get_time() - start;
                used = 0;
                continue;
            }
            wire.header = (jpeg_chunk_t){0, 0, sent, esp_rom_crc32_le(0, wire.bytes, used)};""")
    edit(phase, "    return sent && (count == 0 || vpn) ? result : ESP_FAIL;",
         """    if (receive_only) {
        if (!body_bytes) {
            return ESP_FAIL;
        }
        ESP_LOGI("c6_sink", "DONE body_bytes=%" PRIu32 " crc=%08" PRIx32
                 " checksum_guest_us=%" PRId64, body_bytes, body_crc, checksum_us);
        return ESP_OK;
    }
    return sent && (count == 0 || vpn) ? result : ESP_FAIL;""")
    edit(phase, "phase <= 12", "phase <= 14")
    edit(phase, "    bool vpn = phase == 4 || phase == 7 || phase == 8 || phase >= 9;",
         "    receive_only = phase == 13 || phase == 14;\n"
         "    bool vpn = phase == 4 || phase == 7 || phase == 8 || (phase >= 9 && phase != 13);")
    edit(phase, '    ESP_RETURN_ON_ERROR(guition_bulk_send((uint8_t *)&wire, sizeof(wire.header) + 1), TAG, "Phase marker failed");',
         '    if (!receive_only) {\n'
         '        ESP_RETURN_ON_ERROR(guition_bulk_send((uint8_t *)&wire, sizeof(wire.header) + 1), TAG, "Phase marker failed");\n'
         '    }')
    edit(phase, "    return relay(phase == 2, phase == 5);", "    return relay(phase == 2, phase == 5 || receive_only);")
