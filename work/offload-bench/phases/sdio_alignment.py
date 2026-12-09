"""Use complete Hosted wire frames whose total size is a multiple of 512 bytes."""


def align(host, edit, block_count, pad_tail=False):
    phase = host / "main/c6_phase.c"
    edit(phase, '#include "frame_wire.h"', '#include "frame_wire.h"\n#include "esp_hosted_header.h"')
    edit(phase, "    uint8_t bytes[1460];",
         f"    uint8_t bytes[{block_count} * 512 - sizeof(jpeg_chunk_t) - sizeof(struct esp_payload_header)];")
    edit(phase, "        esp_err_t result = drain(NULL, -1, true, phase == 7);",
         "        // Fill complete aligned wire frames across partial TCP reads.\n"
         "        esp_err_t result = drain(NULL, -1, true, true);")
    if block_count == 3:
        tx = host / "main/esp_hosted_coprocessor.c"
        edit(tx, "#include <inttypes.h>", '#include <inttypes.h>\n#include "esp_hosted_header.h"')
        edit(tx, "length > 1476", "length > 1536 - sizeof(struct esp_payload_header)")
    if pad_tail:
        edit(phase, "            start = esp_timer_get_time();\n            result = guition_bulk_send((uint8_t *)&wire, sizeof(wire.header) + used);",
             """            if (used < sizeof(wire.bytes)) {
                wire.header.length = used;
                memset(wire.bytes + used, 0, sizeof(wire.bytes) - used);
            }
            start = esp_timer_get_time();
            result = guition_bulk_send((uint8_t *)&wire, sizeof(wire.header) + sizeof(wire.bytes));""")
