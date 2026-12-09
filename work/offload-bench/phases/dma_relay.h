uint32_t bench_sdio_link_starts(void);

static esp_err_t drain(esp_http_client_handle_t http, int fd, bool vpn, bool batch)
{
    uint32_t reads = 0, packets = 0, sent = 0, received = 0;
    uint32_t sizes[6] = {0};
    uint32_t link_begin = bench_sdio_link_starts();
    size_t used = 0;
    int64_t read_us = 0, send_us = 0;
    int count;
    esp_err_t result = ESP_OK;

    do {
        size_t available = sizeof(wire.bytes) - used;
        int64_t start = esp_timer_get_time();
        if (vpn) {
            count = vpn_read(wire.bytes + used, available);
        } else if (http) {
            count = esp_http_client_read(http, (char *)wire.bytes + used, available);
        } else {
            count = recv(fd, wire.bytes + used, available, 0);
        }
        read_us += esp_timer_get_time() - start;
        if (count > 0) {
            unsigned bin = count <= 128 ? 0 : count <= 512 ? 1 : count <= 1024 ? 2 :
                           count <= 1440 ? 3 : count < sizeof(wire.bytes) ? 4 : 5;
            ++sizes[bin];
            ++reads;
            received += count;
            used += count;
        }
        if (used && (!batch || used == sizeof(wire.bytes) || count <= 0)) {
            wire.header = (jpeg_chunk_t){0, 0, sent, esp_rom_crc32_le(0, wire.bytes, used)};
            start = esp_timer_get_time();
            result = guition_bulk_send((uint8_t *)&wire, sizeof(wire.header) + used);
            send_us += esp_timer_get_time() - start;
            if (result != ESP_OK) {
                break;
            }
            ++packets;
            sent += used;
            used = 0;
        }
    } while (count > 0);

    ESP_LOGI("dma_c6", "reads=%" PRIu32 " recv_bytes=%" PRIu32 " packets=%" PRIu32
             " sent_bytes=%" PRIu32 " bins=%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32
             " tx_links=%" PRIu32 " read_guest_us=%" PRId64 " send_guest_us=%" PRId64 " end=%d",
             reads, received, packets, sent, sizes[0], sizes[1], sizes[2], sizes[3], sizes[4], sizes[5],
             bench_sdio_link_starts() - link_begin, read_us, send_us, count);
    return sent && (count == 0 || vpn) ? result : ESP_FAIL;
}
