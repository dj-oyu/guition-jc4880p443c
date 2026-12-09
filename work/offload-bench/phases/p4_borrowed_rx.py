"""Read compact media records from Hosted-owned packets on the P4."""


def instrument(bench, sink, edit):
    driver = bench / "p4-bulk/local/espressif__esp_hosted/host/drivers/transport/sdio/sdio_drv.c"
    callback = "extern void guition_bulk_rx(const uint8_t *data, size_t length) __attribute__((weak));"
    edit(driver, callback, callback + """
extern bool guition_bulk_take(const uint8_t *data, size_t length, void *owner,
                              void (*release)(void *)) __attribute__((weak));""")
    edit(driver, "		} else if (buf_handle->if_type == ESP_TEST_IF && guition_bulk_rx) {",
         """        } else if (buf_handle->if_type == ESP_TEST_IF && guition_bulk_take &&
                   guition_bulk_take(buf_handle->payload, buf_handle->payload_len,
                                    buf_handle->priv_buffer_handle, buf_handle->free_buf_handle)) {
            buf_handle->payload_zcopy = true;
		} else if (buf_handle->if_type == ESP_TEST_IF && guition_bulk_rx) {""")

    edit(sink, "static uint8_t stream_read_buffer[2048];",
         "static uint8_t stream_copy_buffer[2048];\nstatic const uint8_t *stream_read_buffer;")
    edit(sink, "static bool phase_fill(void)", BORROWED + "\nstatic bool phase_fill(void)")
    edit(sink, """        read_count = xStreamBufferReceive(phase_stream, stream_read_buffer, sizeof(stream_read_buffer),
                                          pdMS_TO_TICKS(15000));""", """        if (compact_stream) {
            if (current_chunk.release) {
                current_chunk.release(current_chunk.owner);
                current_chunk.release = NULL;
            }
            if (xQueueReceive(phase_owned_queue, &current_chunk, pdMS_TO_TICKS(15000)) != pdTRUE) {
                read_count = 0;
                return false;
            }
            stream_read_buffer = current_chunk.data;
            read_count = current_chunk.length;
        } else {
            stream_read_buffer = stream_copy_buffer;
            read_count = xStreamBufferReceive(phase_stream, stream_copy_buffer, sizeof(stream_copy_buffer),
                                              pdMS_TO_TICKS(15000));
        }""")
    edit(sink, "    if (relay_error) {\n        return ESP_ERR_INVALID_CRC;\n    }",
         """    if (compact_stream) {
        do {
            if (!phase_line(line, sizeof(line))) {
                return ESP_ERR_TIMEOUT;
            }
        } while (!*line);
        if (strcmp(line, "--frame--")) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        current_chunk.release(current_chunk.owner);
        current_chunk.release = NULL;
    }
    if (relay_error) {
        return ESP_ERR_INVALID_CRC;
    }""")
    app = sink.with_name("p4_sink.c")
    edit(app, "    phase_stream = xStreamBufferCreate(65536, 1);",
         "    phase_owned_queue = xQueueCreate(20, sizeof(struct media_chunk));\n"
         "    assert(phase_owned_queue);\n    phase_stream = xStreamBufferCreate(65536, 1);")


BORROWED = r'''
struct media_chunk {
    const uint8_t *data;
    size_t length;
    void *owner;
    void (*release)(void *);
};

static QueueHandle_t phase_owned_queue;
static struct media_chunk current_chunk;

bool guition_bulk_take(const uint8_t *data, size_t length, void *owner, void (*release)(void *))
{
    if (!compact_stream || !owner || !release) {
        return false;
    }
    const struct media_chunk queued = {.data = data, .length = length, .owner = owner, .release = release};
    if (xQueueSend(phase_owned_queue, &queued, pdMS_TO_TICKS(3000)) != pdTRUE) {
        ESP_LOGE("phase_bench", "Relay queue capacity error");
        relay_error = true;
        release(owner);
        return true;
    }
    relay_offset += length;
    ++relay_packets;
    return true;
}
'''
