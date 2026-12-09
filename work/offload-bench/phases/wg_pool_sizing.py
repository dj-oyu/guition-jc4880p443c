"""Compare sized WireGuard plaintext arenas while counting heap fallbacks."""


def instrument(host, component, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "(phase >= 24 && phase <= 35)", "(phase >= 24 && phase <= 41)")
    edit(phase, "compact_stream = phase == 35;",
         "compact_stream = phase >= 35;\n    profile_pool_counts = (phase >= 36 && phase <= 38) || phase == 41;\n"
         "    bench_relay_timing = phase < 39;\n"
         "    extern bool bench_cache_rcv_timeout;\n    bench_cache_rcv_timeout = phase == 40;")
    edit(phase, "static bool compact_stream;", "static bool compact_stream;\nstatic bool bench_relay_timing = true;")
    edit(phase, "int64_t start = esp_timer_get_time();",
         "int64_t start = bench_relay_timing ? esp_timer_get_time() : 0;")
    edit(phase, "        read_us += esp_timer_get_time() - start;",
         "        if (bench_relay_timing) {\n            read_us += esp_timer_get_time() - start;\n        }")
    edit(phase, """            start = esp_timer_get_time();
            result = guition_bulk_send(record, record_size);
            send_us += esp_timer_get_time() - start;""",
         """            start = bench_relay_timing ? esp_timer_get_time() : 0;
            result = guition_bulk_send(record, record_size);
            if (bench_relay_timing) {
                send_us += esp_timer_get_time() - start;
            }""")
    edit(phase, "extern bool bench_plain_pool_start(unsigned slots);",
         "extern bool bench_plain_pool_start(unsigned slots, unsigned payload, unsigned small_slots);")
    edit(phase, "bench_plain_pool_start(phase >= 30 ? 16 : (phase - 25) * 8)",
         "bench_plain_pool_start(phase == 37 || phase == 38 ? 24 : phase >= 30 ? 16 : (phase - 25) * 8,\n"
         "                                                     phase == 37 ? 1120 : phase == 41 ? 1248 : 1280,\n"
         "                                                     phase == 41 ? 12 : 0)")

    pool = component / "components/wireguard_lwip/src/wireguardif.c"
    edit(pool, "enum { BENCH_PLAIN_PAYLOAD = 1280 };", "#include <stddef.h>")
    edit(pool, "uint8_t payload[LWIP_MEM_ALIGN_SIZE(PBUF_TRANSPORT) + BENCH_PLAIN_PAYLOAD];",
         "uint8_t payload[];")
    edit(pool, "static struct bench_plain_slot *bench_plain_slots;",
         "static uint8_t *bench_plain_slots;\nstatic size_t bench_plain_stride, bench_plain_buffer;\n"
         "static unsigned bench_plain_payload;")
    edit(pool, "bool bench_plain_pool_start(unsigned slots)", """static uint8_t *bench_plain_small_slots;
static size_t bench_plain_small_stride;
static uint32_t bench_plain_small_free;
enum { BENCH_SMALL_PAYLOAD = 256 };

bool bench_plain_pool_start(unsigned slots, unsigned payload, unsigned small_slots)""")
    edit(pool, "    bench_plain_slots = heap_caps_calloc(slots, sizeof(*bench_plain_slots), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);",
         """    bench_plain_payload = payload;
    bench_plain_buffer = LWIP_MEM_ALIGN_SIZE(PBUF_TRANSPORT) + payload;
    bench_plain_stride = LWIP_MEM_ALIGN_SIZE(offsetof(struct bench_plain_slot, payload) + bench_plain_buffer);
    bench_plain_slots = heap_caps_calloc(slots, bench_plain_stride, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);""")
    edit(pool, "slots * sizeof(*bench_plain_slots), sizeof(*bench_plain_slots));",
         "slots * bench_plain_stride, bench_plain_stride);")
    edit(pool, "    __atomic_store_n(&bench_plain_free, bench_plain_capacity, __ATOMIC_RELEASE);",
         """    if (small_slots) {
        bench_plain_small_stride = LWIP_MEM_ALIGN_SIZE(offsetof(struct bench_plain_slot, payload) +
            LWIP_MEM_ALIGN_SIZE(PBUF_TRANSPORT) + BENCH_SMALL_PAYLOAD);
        bench_plain_small_slots = heap_caps_calloc(small_slots, bench_plain_small_stride,
                                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!bench_plain_small_slots) {
            heap_caps_free(bench_plain_slots);
            bench_plain_slots = NULL;
            return false;
        }
        __atomic_store_n(&bench_plain_small_free, UINT32_MAX >> (32 - small_slots), __ATOMIC_RELEASE);
        ESP_LOGI("plain_pool", "small_slots=%u small_bytes=%zu", small_slots,
                 small_slots * bench_plain_small_stride);
    }
    __atomic_store_n(&bench_plain_free, bench_plain_capacity, __ATOMIC_RELEASE);""")
    edit(pool, "slot - bench_plain_slots", "((uint8_t *)slot - bench_plain_slots) / bench_plain_stride")
    edit(pool, "    if (len > BENCH_PLAIN_PAYLOAD) {", """    enum vpn_stage size_class = len <= 256 ? WG_PLAIN_SMALL :
        len <= 1056 ? WG_PLAIN_1056 : len <= 1120 ? WG_PLAIN_1120 : WG_PLAIN_LARGE;
    vpn_probe_count(size_class, len);
    if (bench_plain_small_slots && len <= BENCH_SMALL_PAYLOAD) {
        struct pbuf *small = bench_plain_get_small(len);
        if (small) {
            return small;
        }
    }
    if (len > bench_plain_payload) {""")
    edit(pool, "struct bench_plain_slot *slot = &bench_plain_slots[index];",
         "struct bench_plain_slot *slot = (struct bench_plain_slot *)(bench_plain_slots + index * bench_plain_stride);")
    edit(pool, "slot->payload, sizeof(slot->payload)", "slot->payload, bench_plain_buffer")
    edit(pool, "static struct pbuf *bench_plain_get(size_t len)", SMALL_POOL + "\nstatic struct pbuf *bench_plain_get(size_t len)")

    tcp = component / "src/ml_tcp.c"
    edit(tcp, "struct microlink_tcp_socket {", "bool bench_cache_rcv_timeout;\n\nstruct microlink_tcp_socket {\n    uint32_t recv_timeout_ms;")
    edit(tcp, "    if (timeout_ms > 0) {",
         "    if (timeout_ms > 0 && (!bench_cache_rcv_timeout || sock->recv_timeout_ms != timeout_ms)) {")
    edit(tcp, "        setsockopt(sock->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));",
         """        if (setsockopt(sock->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0) {
            sock->recv_timeout_ms = timeout_ms;
        }""")


SMALL_POOL = r'''
static void bench_plain_release_small(struct pbuf *p)
{
    const size_t index = ((uint8_t *)p - bench_plain_small_slots) / bench_plain_small_stride;
    __atomic_fetch_or(&bench_plain_small_free, UINT32_C(1) << index, __ATOMIC_RELEASE);
}

static struct pbuf *bench_plain_get_small(size_t len)
{
    uint32_t available = __atomic_load_n(&bench_plain_small_free, __ATOMIC_RELAXED);
    while (available) {
        const unsigned index = __builtin_ctz(available);
        const uint32_t remaining = available & (available - 1);
        if (__atomic_compare_exchange_n(&bench_plain_small_free, &available, remaining, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            struct bench_plain_slot *slot = (struct bench_plain_slot *)(bench_plain_small_slots +
                                                               index * bench_plain_small_stride);
            slot->custom.custom_free_function = bench_plain_release_small;
            const pbuf_type type = (pbuf_type)(PBUF_TYPE_ALLOC_SRC_MASK_APP_MIN | PBUF_TYPE_FLAG_STRUCT_DATA_CONTIGUOUS);
            struct pbuf *p = pbuf_alloced_custom(PBUF_TRANSPORT, len, type, &slot->custom, slot->payload,
                                                LWIP_MEM_ALIGN_SIZE(PBUF_TRANSPORT) + BENCH_SMALL_PAYLOAD);
            LWIP_ASSERT("small plaintext slot must fit", p != NULL);
            vpn_probe_count(WG_PLAIN_POOL_HIT, len);
            return p;
        }
    }
    return NULL;
}
'''
