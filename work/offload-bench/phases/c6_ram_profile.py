"""Profile the C6 connection lifecycle and reuse control-plane scratch memory."""


def instrument(host, here, edit):
    phase = host / "main/c6_phase.c"
    source = (here / "c6_ram_profile.c").read_text(encoding="utf-8")
    edit(phase, "uint32_t bench_sdio_link_starts(void);",
         source + "\nuint32_t bench_sdio_link_starts(void);")
    edit(phase, "            sent += used;", "            sent += used;\n            ram_probe_progress(sent);")
    edit(phase, "    int phase = read_phase();",
         '    heap_caps_register_failed_alloc_callback(ram_probe_alloc_failure);\n'
         '    ram_probe_log("boot", 0);\n'
         '    ESP_LOGI("ram_c6", "tcp_window=%d tcp_mailbox=%d", CONFIG_LWIP_TCP_WND_DEFAULT,\n'
         '             CONFIG_LWIP_TCP_RECVMBOX_SIZE);\n'
         '    int phase = read_phase();')
    edit(phase, "        vpn_profile_begin();",
         '        ram_probe_log("before_stream", 0);\n        vpn_profile_begin();')
    edit(phase, "        vpn_close();",
         '        ram_probe_log("end_stream", 0);\n'
         '        vpn_close();\n'
         '        vTaskDelay(pdMS_TO_TICKS(100));\n'
         '        ram_probe_log("socket_closed", 0);\n'
         '        ram_probe_stacks();')

    client = host / "main/vpn_client.c"
    edit(client, 'static const char *TAG', 'void ram_probe_log(const char *stage, uint32_t bytes);\n\nstatic const char *TAG')
    edit(client, "    esp_err_t err = microlink_start(client);",
         '    ram_probe_log("client_initialized", 0);\n    esp_err_t err = microlink_start(client);')
    edit(client, "    int64_t deadline = esp_timer_get_time() + 60000000;",
         '    ram_probe_log("tasks_started", 0);\n    int64_t deadline = esp_timer_get_time() + 60000000;')
    edit(client, "    for (unsigned attempt = 0; attempt < 3; ++attempt) {",
         '    ram_probe_log("enrolled", 0);\n    for (unsigned attempt = 0; attempt < 3; ++attempt) {')


def shrink_control_scratch(ml, edit):
    coord = ml / "src/ml_coord.c"
    edit(coord, "/* Grow *buf to hold at least need bytes: doubling from 8 KB,",
         "#define LP_SCRATCH_BASE 2048u\n\n"
         "/* Grow *buf to hold at least need bytes: doubling from 2 KB,")
    edit(coord, "    size_t ncap = *cap ? *cap : 8192;",
         "    size_t ncap = *cap ? *cap : LP_SCRATCH_BASE;")
    source = coord.read_text(encoding="utf-8")
    start = source.index("    /* The buffer grew to the netmap size;")
    end = source.index("    if (ml->coord_st.lp.msg_len > 0", start)
    edit(coord, source[start:end], """    /* Registration and operation share these reassembly buffers. Return
     * bootstrap-size allocations at the transition while retaining deltas. */
    size_t bootstrap_capacity = ml->coord_st.lp.h2_cap + ml->coord_st.lp.msg_cap;
    lp_release_boot_scratch(&ml->coord_st.lp.h2, &ml->coord_st.lp.h2_cap,
                            ml->coord_st.lp.h2_len);
    lp_release_boot_scratch(&ml->coord_st.lp.msg, &ml->coord_st.lp.msg_cap,
                            ml->coord_st.lp.msg_len);
    ESP_LOGI(TAG, "Control scratch boot=%u operational=%u", (unsigned)bootstrap_capacity,
             (unsigned)(ml->coord_st.lp.h2_cap + ml->coord_st.lp.msg_cap));
""")
    edit(coord, "static void log_map_health(cJSON *root) {", """static void lp_release_boot_scratch(uint8_t **buffer, size_t *capacity, size_t used)
{
    if (*capacity <= LP_SCRATCH_BASE || used > LP_SCRATCH_BASE) {
        return;
    }
    if (used == 0) {
        free(*buffer);
        *buffer = NULL;
        *capacity = 0;
        return;
    }
    uint8_t *small = ml_psram_malloc(LP_SCRATCH_BASE);
    if (small) {
        memcpy(small, *buffer, used);
        free(*buffer);
        *buffer = small;
        *capacity = LP_SCRATCH_BASE;
    }
}

static void log_map_health(cJSON *root) {""")
    edit(coord, "    if (lp_drain_messages(ml) < 0) return -1;\n\n    if (h2.stream5_closed) {",
         """    if (lp_drain_messages(ml) < 0) return -1;
    /* Release a large temporary allocation after a complete operational burst.
     * Keep small buffers available for frequent PINGs and peer updates. */
    if (!ml->coord_st.lp.h2_len && ml->coord_st.lp.h2_cap > 8192) {
        lp_release_boot_scratch(&ml->coord_st.lp.h2, &ml->coord_st.lp.h2_cap, 0);
    }
    if (!ml->coord_st.lp.msg_len && ml->coord_st.lp.msg_cap > 8192) {
        lp_release_boot_scratch(&ml->coord_st.lp.msg, &ml->coord_st.lp.msg_cap, 0);
    }

    if (h2.stream5_closed) {""")
