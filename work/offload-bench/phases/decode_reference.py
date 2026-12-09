"""Capture decoded RGB565 in an emulator-only P4 image."""


def instrument(bench, sink, edit):
    config = bench / "optimize/p4-tick.sdkconfig"
    edit(config, "# CONFIG_SPIRAM is not set",
         "CONFIG_SPIRAM=y\nCONFIG_SPIRAM_SPEED_80M=y\nCONFIG_SPIRAM_USE_MALLOC=y")
    edit(sink.with_name("CMakeLists.txt"), "PRIV_REQUIRES esp_timer", "PRIV_REQUIRES esp_driver_jpeg esp_timer")
    edit(sink, "static esp_err_t phase_parse_relay(", DECLARATIONS + "\nstatic esp_err_t phase_parse_relay(")
    edit(sink, "    size_t total = 0;\n    for (unsigned frame", """
    size_t first_capacity, last_capacity;
    const jpeg_decode_memory_alloc_cfg_t input = { .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER };
    uint8_t *first_jpeg = jpeg_alloc_decoder_mem(MAX_JPEG, &input, &first_capacity);
    uint8_t *last_jpeg = jpeg_alloc_decoder_mem(MAX_JPEG, &input, &last_capacity);
    if (!first_jpeg || !last_jpeg || first_capacity < MAX_JPEG || last_capacity < MAX_JPEG) {
        free(first_jpeg);
        free(last_jpeg);
        return ESP_ERR_NO_MEM;
    }
    size_t first_size = 0, last_size = 0;
    size_t total = 0;
    for (unsigned frame""")
    edit(sink, "        uint32_t checksum = 0;\n        for (size_t remaining",
         """        uint8_t *capture = frame == 0 ? first_jpeg : frame + 1 == RUN_FRAMES ? last_jpeg : NULL;
        if (frame == 0) {
            first_size = frame_length;
        } else if (frame + 1 == RUN_FRAMES) {
            last_size = frame_length;
        }
        uint32_t checksum = 0;
        for (size_t remaining""")
    edit(sink, "            checksum = esp_rom_crc32_le(checksum, stream_read_buffer + read_pos, size);",
         """            if (capture) {
                memcpy(capture + frame_length - remaining, stream_read_buffer + read_pos, size);
            }
            checksum = esp_rom_crc32_le(checksum, stream_read_buffer + read_pos, size);""")
    edit(sink, "    phase_pass(phase, total, start);", """    esp_err_t decoded = bench_capture_pixels(first_jpeg, first_size, last_jpeg, last_size);
    free(first_jpeg);
    free(last_jpeg);
    if (decoded != ESP_OK) {
        return decoded;
    }
    phase_pass(phase, total, start);""")


DECLARATIONS = r'''
#include <stdio.h>
#include <stdlib.h>
#include "driver/jpeg_decode.h"

static esp_err_t bench_capture_pixels(const uint8_t *first, size_t first_len,
                                     const uint8_t *last, size_t last_len)
{
    enum { width = 768, height = 432, bytes = width * height * 2, chunk_size = 256 };
    const jpeg_decode_engine_cfg_t engine = { .timeout_ms = 1000 };
    const jpeg_decode_cfg_t format = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
        .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_RGB,
    };
    const jpeg_decode_memory_alloc_cfg_t output = { .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER };
    jpeg_decoder_handle_t decoder;
    esp_err_t result = jpeg_new_decoder_engine(&engine, &decoder);
    if (result != ESP_OK) {
        return result;
    }
    size_t capacity;
    uint8_t *pixels = jpeg_alloc_decoder_mem(bytes, &output, &capacity);
    if (!pixels || capacity < bytes) {
        free(pixels);
        jpeg_del_decoder_engine(decoder);
        return ESP_ERR_NO_MEM;
    }
    const uint8_t *images[] = {first, last};
    const size_t lengths[] = {first_len, last_len};
    const unsigned indices[] = {0, RUN_FRAMES - 1};
    for (unsigned frame = 0; frame < 2; ++frame) {
        uint32_t size = 0;
        result = jpeg_decoder_process(decoder, &format, images[frame], lengths[frame],
                                      pixels, capacity, &size);
        if (result != ESP_OK || size != bytes) {
            result = result == ESP_OK ? ESP_ERR_INVALID_SIZE : result;
            break;
        }
        static const char hex[] = "0123456789abcdef";
        char line[chunk_size * 2 + 1];
        for (unsigned offset = 0; offset < size; offset += chunk_size) {
            unsigned count = size - offset < chunk_size ? size - offset : chunk_size;
            for (unsigned i = 0; i < count; ++i) {
                uint8_t value = pixels[offset + i];
                line[2 * i] = hex[value >> 4];
                line[2 * i + 1] = hex[value & 15];
            }
            line[2 * count] = 0;
            printf("PIXELS %u %u %s\n", indices[frame], offset, line);
        }
    }
    free(pixels);
    jpeg_del_decoder_engine(decoder);
    return result;
}
'''
