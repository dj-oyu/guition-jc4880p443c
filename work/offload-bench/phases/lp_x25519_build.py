"""Precompute single-use WireGuard handshake public keys on the C6 LP core."""


def instrument(host, component, app, edit):
    worker_dir = app / "platform/esp32c6"
    edit(host / "CMakeLists.txt", "project(network_adapter)",
         "list(APPEND COMPONENTS ulp)\nproject(network_adapter)")
    cmake = host / "main/CMakeLists.txt"
    text = cmake.read_text(encoding="utf-8")
    begin = text.index("register_component()")
    end = text.index("\n\n", begin)
    current = text[begin:end]
    crypto = component / "components/wireguard_lwip/src/crypto/refc"
    edit(cmake, current, current + f"""
target_include_directories(${{COMPONENT_LIB}} PRIVATE "{worker_dir.as_posix()}")
target_sources(${{COMPONENT_LIB}} PRIVATE "{(worker_dir / 'lp_x25519.c').as_posix()}")
ulp_embed_binary(guition_lp_x25519
    "{(worker_dir / 'lp_x25519_worker.c').as_posix()};{(crypto / 'x25519.c').as_posix()}"
    "{(worker_dir / 'lp_x25519.c').as_posix()}")
""".rstrip())
    # The embedded LP build does not inherit the parent component's includes.
    worker = worker_dir / "lp_x25519_worker.c"
    edit(worker, '#include "x25519.h"', f'#include "{(crypto / "x25519.h").as_posix()}"')
    c6_app = app / "app/c6_socket_app.c"
    edit(c6_app, '#include "usb_config_line.h"', '#include "usb_config_line.h"\n#include "lp_x25519.h"')
    edit(c6_app, "    bool logged_in = false;", "    lp_x25519_start();\n    bool logged_in = false;")

    wireguard = component / "components/wireguard_lwip/src/wireguard.c"
    header = (worker_dir / "lp_x25519.h").as_posix()
    edit(wireguard, '#include "wireguard.h"',
         '#include "wireguard.h"\n#include "esp_log.h"\n#include "esp_timer.h"\n'
         f'#include <inttypes.h>\n#include "{header}"')
    edit(wireguard, "bool wireguard_create_handshake_initiation(", GENERATE + "\nbool wireguard_create_handshake_initiation(")
    for whitespace, role in (("\t", "initiation"), ("\t\t", "response")):
        old = (f"\n{whitespace}wireguard_generate_private_key(handshake->ephemeral_private);\n"
               f"{whitespace}if (wireguard_generate_public_key(dst->ephemeral, handshake->ephemeral_private)) {{")
        new = (f'\n{whitespace}if (generate_ephemeral_pair(handshake->ephemeral_private, dst->ephemeral, "{role}")) {{')
        edit(wireguard, old, new)

    instrument_rekey(component, app, edit)


def instrument_rekey(component, app, edit):
    target = app / "services/c6_tcp_target.c"
    edit(target, '#include "c6_tcp_target.h"',
         '#include "c6_tcp_target.h"\n\nvoid guition_rekey_target(uint32_t peer_host_order);')
    edit(target, "        return target->tailnet ? 0 : ECONNREFUSED;",
         "        if (target->tailnet) {\n"
         "            guition_rekey_target(peer);\n"
         "        }\n"
         "        return target->tailnet ? 0 : ECONNREFUSED;")
    edit(target, "        microlink_tcp_close(target->tailnet);",
         "        guition_rekey_target(0);\n        microlink_tcp_close(target->tailnet);")
    wire = component / "components/wireguard_lwip/src/wireguardif.c"
    edit(wire, '#include "wireguardif.h"',
         '#include "wireguardif.h"\n#include "esp_timer.h"\n#include <inttypes.h>\n#include <stdatomic.h>')
    edit(wire, "static void wireguardif_process_response_message(",
         REKEY_TARGET + "\nstatic void wireguardif_process_response_message(")
    edit(wire, "\twg_hs_lock();\n\tstruct wireguard_peer *peer = peer_lookup_by_handshake",
         "\tconst int64_t rekey_begin = esp_timer_get_time();\n"
         "\twg_hs_lock();\n\tstruct wireguard_peer *peer = peer_lookup_by_handshake")
    edit(wire, "\twireguard_start_session(peer, true);",
         "\tconst bool renewing = peer->curr_keypair.valid && guition_is_rekey_target(peer);\n"
         "\twireguard_start_session(peer, true);")
    edit(wire, '\tuint8_t wg_idx = wireguard_peer_index(device, peer);\n\tESP_LOGI(WG_TAG, "Handshake complete',
         '\tuint8_t wg_idx = wireguard_peer_index(device, peer);\n'
         '\tif (renewing && !ip_addr_isany(addr)) {\n'
         '\t\tESP_LOGI("wg_rekey", "role=initiator_finish peer=%u begin_us=%" PRIi64 " end_us=%" PRIi64,\n'
         '\t\t         wg_idx, rekey_begin, esp_timer_get_time());\n'
         '\t}\n\tESP_LOGI(WG_TAG, "Handshake complete')
    edit(wire, "\t\t\t\twg_hs_lock();\n\t\t\t\tpeer = wireguard_process_initiation_message",
         "\t\t\t\tconst int64_t rekey_begin = esp_timer_get_time();\n"
         "\t\t\t\twg_hs_lock();\n\t\t\t\tpeer = wireguard_process_initiation_message")
    edit(wire, '\t\t\t\t\tstruct message_handshake_response resp_msg;\n\t\t\t\t\tbool resp_ok',
         '\t\t\t\t\twg_state_lock();\n'
         '\t\t\t\t\tconst bool renewing = peer->curr_keypair.valid && guition_is_rekey_target(peer);\n'
         '\t\t\t\t\twg_state_unlock();\n'
         '\t\t\t\t\tstruct message_handshake_response resp_msg;\n\t\t\t\t\tbool resp_ok')
    edit(wire, '\t\t\t\t\tif (resp_ok) {\n\t\t\t\t\t\tstruct pbuf *resp',
         '\t\t\t\t\tif (resp_ok && renewing && !ip_addr_isany(addr)) {\n'
         '\t\t\t\t\t\tESP_LOGI("wg_rekey", "role=responder peer=%u begin_us=%" PRIi64 " end_us=%" PRIi64,\n'
         '\t\t\t\t\t\t         wireguard_peer_index(device, peer), rekey_begin, esp_timer_get_time());\n'
         '\t\t\t\t\t}\n'
         '\t\t\t\t\tif (resp_ok) {\n\t\t\t\t\t\tstruct pbuf *resp')
    edit(wire, "\twg_hs_lock();\n\tbool created = wireguard_create_handshake_initiation",
         "\tconst int64_t rekey_begin = esp_timer_get_time();\n"
         "\tbool renewing = false;\n"
         "\twg_hs_lock();\n\tbool created = wireguard_create_handshake_initiation")
    edit(wire, "\t\tpeer->last_initiation_tx = wireguard_sys_now();",
         "\t\trenewing = peer->curr_keypair.valid && guition_is_rekey_target(peer);\n"
         "\t\tpeer->last_initiation_tx = wireguard_sys_now();")
    edit(wire, "\tWG_DEBUG(\"[WG_TX] Starting handshake to %s:%u\",",
         '\tif (renewing && !ip_addr_isany(&dest.ip)) {\n'
         '\t\tESP_LOGI("wg_rekey", "role=initiator_send peer=%u begin_us=%" PRIi64 " end_us=%" PRIi64,\n'
         '\t\t         wireguard_peer_index(device, peer), rekey_begin, esp_timer_get_time());\n'
         '\t}\n\tWG_DEBUG("[WG_TX] Starting handshake to %s:%u",')


REKEY_TARGET = "\nstatic _Atomic uint32_t rekey_target;\n\nvoid guition_rekey_target(uint32_t peer_host_order)\n{\n    atomic_store_explicit(&rekey_target, peer_host_order, memory_order_relaxed);\n}\n\n/* Call with the WireGuard state lock held. The camera is a tailnet IPv4 peer\n * with an exact allowed address. Report only that peer's events. */\nstatic bool guition_is_rekey_target(const struct wireguard_peer *peer)\n{\n    const uint32_t address = atomic_load_explicit(&rekey_target, memory_order_relaxed);\n    if (!address) {\n        return false;\n    }\n    for (unsigned i = 0; i < WIREGUARD_MAX_SRC_IPS; ++i) {\n        const struct wireguard_allowed_ip *allowed = &peer->allowed_source_ips[i];\n        if (allowed->valid && IP_IS_V4_VAL(allowed->ip) &&\n            ip4_addr_get_u32(ip_2_ip4(&allowed->ip)) == lwip_htonl(address)) {\n            return true;\n        }\n    }\n    return false;\n}\n"

GENERATE = r'''
static bool generate_ephemeral_pair(uint8_t *private_key, uint8_t *public_key, const char *role)
{
    const int64_t start = esp_timer_get_time();
    uint32_t lp_cycles = 0;
    const bool used_lp = lp_x25519_take(private_key, public_key, &lp_cycles);
    bool success = true;
    if (!used_lp) {
        wireguard_generate_private_key(private_key);
        success = wireguard_generate_public_key(public_key, private_key);
    }
    ESP_LOGI("lp_x25519", "role=%s mode=%s ephemeral_us=%" PRIi64 " lp_cycles=%" PRIu32 " ok=%u",
             role, used_lp ? "lp" : "hp_fallback",
             esp_timer_get_time() - start, lp_cycles, (unsigned)success);
    return success;
}
'''
