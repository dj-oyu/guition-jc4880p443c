"""Benchmark raw media bytes on the existing Hosted test channel."""


def instrument_c6(host, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "(phase >= 24 && phase <= 34)", "(phase >= 24 && phase <= 35)")
    edit(phase, "profile_route_only = phase == 34;", "profile_route_only = phase >= 34;\n    compact_stream = phase == 35;")
    edit(phase, "static esp_err_t drain(", "static bool compact_stream;\n\nstatic esp_err_t drain(")
    edit(phase, "    do {\n        size_t available = sizeof(wire.bytes) - used;",
         """    uint8_t *payload = compact_stream ? (uint8_t *)&wire : wire.bytes;
    const size_t capacity = compact_stream ? sizeof(wire.header) + sizeof(wire.bytes) : sizeof(wire.bytes);
    do {
        size_t available = capacity - used;""")
    edit(phase, "count = vpn_read(wire.bytes + used, available);",
         "count = vpn_read(payload + used, available);")
    edit(phase, "count < sizeof(wire.bytes) ? 4 : 5;", "count < capacity ? 4 : 5;")
    edit(phase, "used == sizeof(wire.bytes) || count <= 0", "used == capacity || count <= 0")
    edit(phase, """            wire.header = (jpeg_chunk_t){0, 0, sent, esp_rom_crc32_le(0, wire.bytes, used)};
            start = esp_timer_get_time();
            result = guition_bulk_send((uint8_t *)&wire, sizeof(wire.header) + used);""",
         """            uint8_t *record = (uint8_t *)&wire;
            size_t record_size = used;
            if (!compact_stream) {
                wire.header = (jpeg_chunk_t){0, 0, sent, esp_rom_crc32_le(0, wire.bytes, used)};
                record_size += sizeof(wire.header);
            }
            start = esp_timer_get_time();
            result = guition_bulk_send(record, record_size);""")
    edit(phase, "(phase == 2 ? 2 : 1), UINT32_MAX, 0};",
         "(phase == 2 ? 2 : 1), UINT32_MAX, compact_stream};")


def instrument_p4(sink, edit):
    edit(sink, "static bool phase_bulk_receive(const uint8_t *bytes, size_t length)\n{",
         """static bool compact_stream;

static bool phase_bulk_receive(const uint8_t *bytes, size_t length)
{
    if (compact_stream) {
        if (xStreamBufferSend(phase_stream, bytes, length, pdMS_TO_TICKS(3000)) != length) {
            ESP_LOGE("phase_bench", "Relay queue capacity error");
            relay_error = true;
        }
        relay_offset += length;
        ++relay_packets;
        return true;
    }""")
    edit(sink, "    if (header.offset == UINT32_MAX) {",
         """    if (header.offset == UINT32_MAX) {
        compact_stream = header.crc == 1;""")
