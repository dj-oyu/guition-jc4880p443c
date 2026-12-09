"""Wire the C6 netmap reader into the local MicroLink component."""


def instrument(component, source_dir, edit):
    cmake = component / "CMakeLists.txt"
    anchor = 'target_compile_definitions(${COMPONENT_LIB} PRIVATE WIREGUARD_CRYPTO_REFC=1)'
    include_path = source_dir.as_posix()
    edit(cmake, anchor, anchor + "\n"
         f'target_sources(${{COMPONENT_LIB}} PRIVATE "{include_path}/netmap_json.c")\n'
         f'target_include_directories(${{COMPONENT_LIB}} PRIVATE "{include_path}")')

    path = component / "src/ml_coord.c"
    edit(path, "    bool followup = ml->auth_url[0] != '\\0';",
         """    if (ml->config.auth_key && ml->config.auth_key[0] && ml->auth_url[0]) {
        set_auth_url(ml, NULL);
    }
    bool followup = ml->auth_url[0] != '\\0';""")
    edit(path, "    int64_t t_reg_done = esp_timer_get_time();",
         """    if (is_authorized) {
        extern void c6_registration_accepted(void);
        c6_registration_accepted();
    }
    int64_t t_reg_done = esp_timer_get_time();""")
    text = path.read_text(encoding="utf-8")
    parser = text.index("static void parse_derp_map_from_map(")
    region = text.index("        memset(r, 0, sizeof(*r));", parser)
    done = text.index("\n        ml->derp_region_count++;", region)
    closing = text.index("\n}", done)
    body = "\n".join(line[4:] if line else "" for line in text[region:done].splitlines())
    edit(path, text[parser:closing + 2],
         "static void parse_derp_region(ml_derp_region_t *r, cJSON *region_obj)\n{\n" + body + "\n}")

    text = path.read_text(encoding="utf-8")
    fetch = text.index("static int do_fetch_peers(")
    start = text.index("    /* Null-terminate */", fetch)
    end = text.index("    int64_t t_map_done", start)
    edit(path, text[start:end], """    bool applied = c6_apply_netmap(ml, parse_start, parse_len, true);
    free(resp_buf);
    if (!applied) return -1;

""")

    text = path.read_text(encoding="utf-8")
    start = text.index("static void lp_handle_message(")
    end = text.index("/* Read one Noise frame", start)
    edit(path, text[start:end], """static void lp_handle_message(microlink_t *ml, const char *json, size_t len) {
    if (!c6_apply_netmap(ml, json, len, false)) {
        ESP_LOGW(TAG, "Could not apply long-poll netmap update (%u bytes)", (unsigned)len);
    }
}

""")

    text = path.read_text(encoding="utf-8")
    initial = text.index("static int do_read_initial_netmap(")
    start = text.index("    /* Parse the body (skipping the prefix)", initial)
    end = text.index("    /* Hand whatever follows the netmap", start)
    edit(path, text[start:end], """    if (!c6_apply_netmap(ml, (const char *)ml->coord_st.lp.msg + msg_off, msg_len, true)) {
        lp_reset(ml);
        return -1;
    }

""")

    text = path.read_text(encoding="utf-8")
    start = text.index("    /* Ingest self-node info / peers / DERPMap", initial)
    end = text.index("    /* Updates that arrived complete behind", start)
    edit(path, text[start:end], "")
    anchor = "static int do_fetch_peers(microlink_t *ml, ml_noise_state_t *noise) {"
    edit(path, anchor, '#include "netmap_apply.inc"\n\n' + anchor)
