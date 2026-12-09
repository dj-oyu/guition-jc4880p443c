"""Benchmark fixed plaintext buffers owned until lwIP releases them."""


POOL = r'''
#include "esp_heap_caps.h"

enum {{ BENCH_PLAIN_PAYLOAD = 1280 }};

struct bench_plain_slot {{
    struct pbuf_custom custom;
    _Alignas(MEM_ALIGNMENT) uint8_t payload[LWIP_MEM_ALIGN_SIZE(PBUF_TRANSPORT) + BENCH_PLAIN_PAYLOAD];
}};

static struct bench_plain_slot *bench_plain_slots;
static uint32_t bench_plain_free;
static uint32_t bench_plain_capacity;

bool bench_plain_pool_start(unsigned slots)
{{
    if (slots == 0 || slots > 32 || bench_plain_slots) {{
        return false;
    }}
    bench_plain_slots = heap_caps_calloc(slots, sizeof(*bench_plain_slots), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!bench_plain_slots) {{
        return false;
    }}
    bench_plain_capacity = UINT32_MAX >> (32 - slots);
    __atomic_store_n(&bench_plain_free, bench_plain_capacity, __ATOMIC_RELEASE);
    ESP_LOGI("plain_pool", "slots=%u bytes=%zu slot_bytes=%zu", slots,
             slots * sizeof(*bench_plain_slots), sizeof(*bench_plain_slots));
    return true;
}}

static void bench_plain_release(struct pbuf *p)
{{
    struct bench_plain_slot *slot = (struct bench_plain_slot *)p;
    const uint32_t bit = UINT32_C(1) << (slot - bench_plain_slots);
    __atomic_fetch_or(&bench_plain_free, bit, __ATOMIC_RELEASE);
}}

static struct pbuf *bench_plain_get(size_t len)
{{
    if (!bench_plain_slots || !len) {{
        return NULL;
    }}
    if (len > BENCH_PLAIN_PAYLOAD) {{
        vpn_probe_count(WG_PLAIN_POOL_OVERSIZE, len);
        return NULL;
    }}

    uint32_t available = __atomic_load_n(&bench_plain_free, __ATOMIC_RELAXED);
    while (available) {{
        const unsigned index = __builtin_ctz(available);
        const uint32_t remaining = available & (available - 1);
        if (__atomic_compare_exchange_n(&bench_plain_free, &available, remaining, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {{
            struct bench_plain_slot *slot = &bench_plain_slots[index];
            slot->custom.custom_free_function = bench_plain_release;
            // The payload is inline in the slot and stable until its last reference is released.
            const pbuf_type type = (pbuf_type)(PBUF_TYPE_ALLOC_SRC_MASK_APP_MIN | PBUF_TYPE_FLAG_STRUCT_DATA_CONTIGUOUS);
            struct pbuf *p = pbuf_alloced_custom(PBUF_TRANSPORT, len, type, &slot->custom,
                                                  slot->payload, sizeof(slot->payload));
            LWIP_ASSERT("plaintext slot must fit", p != NULL);
            vpn_probe_count(WG_PLAIN_POOL_HIT, len);
            vpn_probe_count(WG_PLAIN_POOL_IN_USE, __builtin_popcount(bench_plain_capacity & ~remaining));
            return p;
        }}
    }}
    vpn_probe_count(WG_PLAIN_POOL_FULL, len);
    return NULL;
}}
'''


def instrument(host, component, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "(phase <= 20 || phase == 22 || phase == 24 || phase == 25)",
         "(phase <= 20 || phase == 22 || (phase >= 24 && phase <= 29))")
    edit(phase, "bench_wg_inplace = phase == 18 || phase == 20 || phase == 22 || phase == 24 || phase == 25;",
         "bench_wg_inplace = phase == 18 || phase == 20 || phase == 22 || phase >= 24;")
    edit(phase, "bench_raw_udp_depth = phase == 24 ? 8 : phase == 25 ? 16 : 0;",
         "bench_raw_udp_depth = phase == 25 ? 16 : phase >= 24 ? 8 : 0;\n"
         "    if (phase >= 26) {\n"
         "        extern bool bench_plain_pool_start(unsigned slots);\n"
         "        ESP_RETURN_ON_FALSE(bench_plain_pool_start((phase - 25) * 8), ESP_ERR_NO_MEM, TAG,\n"
         '                            "Plaintext pool initialization failed");\n'
         "    }")
    edit(phase, "bench_chacha_rv32 = phase == 22 || phase == 24 || phase == 25;",
         "bench_chacha_rv32 = phase == 22 || phase >= 24;")

    wireguard = component / "components/wireguard_lwip/src/wireguardif.c"
    edit(wireguard, "bool bench_wg_inplace;", POOL.format() + "\nbool bench_wg_inplace;")
    edit(wireguard, "                vpn_probe_count(WG_RX_PLAIN_ALLOC, plaintext_len);\n"
                    "\t\t\t\t// We don't know the unpadded size until we have decrypted the packet and validated/inspected the IP header\n"
                    "\t\t\t\tpbuf = pbuf_alloc(PBUF_TRANSPORT, src_len - WIREGUARD_AUTHTAG_LEN, PBUF_RAM);",
         """                pbuf = bench_plain_get(plaintext_len);
                if (!pbuf) {
                    vpn_probe_count(WG_RX_PLAIN_ALLOC, plaintext_len);
                    pbuf = pbuf_alloc(PBUF_TRANSPORT, plaintext_len, PBUF_RAM);
                }""")
