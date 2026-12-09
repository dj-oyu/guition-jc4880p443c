"""Wire the C6 LP one-time-key worker into the socket-offload build."""


def instrument(host, component, app, here, edit):
    worker_dir = app / "experiments"
    edit(host / "CMakeLists.txt", "project(network_adapter)",
         "list(APPEND COMPONENTS ulp)\nproject(network_adapter)")
    cmake = host / "main/CMakeLists.txt"
    expected = "register_component()"
    text = cmake.read_text(encoding="utf-8")
    begin = text.index(expected)
    end = text.index("\n\n", begin)
    current = text[begin:end]
    edit(cmake, current, current + f"""
target_compile_definitions(${{COMPONENT_LIB}} PRIVATE GUITION_LP_POLY)
target_include_directories(${{COMPONENT_LIB}} PRIVATE "{worker_dir.as_posix()}")
target_sources(${{COMPONENT_LIB}} PRIVATE "{(worker_dir / 'lp_poly.c').as_posix()}")
ulp_embed_binary(guition_lp_poly
    "{(worker_dir / 'lp_poly_worker.c').as_posix()};{(here / 'chacha_rv32.S').as_posix()}"
    "{(worker_dir / 'lp_poly.c').as_posix()}")
""".rstrip())

    header = (worker_dir / "lp_poly.h").as_posix()
    wg = component / "components/wireguard_lwip/src"
    edit(wg / "wireguardif.c", "static void wireguardif_process_data_message(",
         f'#include "{header}"\n' + PREFETCH + "\nstatic void wireguardif_process_data_message(")
    manager = component / "src/ml_wg_mgr.c"
    edit(manager, "static void process_wg_packet(microlink_t *ml, const ml_rx_packet_t *pkt) {",
         MANAGER + "\nstatic void process_wg_packet(microlink_t *ml, const ml_rx_packet_t *pkt) {\n"
         "    prefetch_next_poly_key(ml);")
    aead = wg / "crypto/refc/chacha20poly1305.c"
    edit(aead, '#include "poly1305-donna.h"', '#include "poly1305-donna.h"\n' + f'#include "{header}"')
    old = "        if (use_mbedtls) {\n            chacha20_init(&chacha20_state, key, nonce);"
    edit(aead, old, """        if (measure && lp_poly_take(key, nonce, one_time_key)) {
            chacha20_init(&chacha20_state, key, nonce);
            chacha20_state.state[12] = 1;
            if (!use_mbedtls) {
                poly1305_init(&poly1305_state, one_time_key);
                crypto_zero(one_time_key, sizeof(one_time_key));
            }
        } else if (use_mbedtls) {
            chacha20_init(&chacha20_state, key, nonce);""")


PREFETCH = r'''
void wireguardif_lp_prefetch(struct netif *netif, const uint8_t *data, size_t len)
{
    if (!netif || !netif->state || !data || len < sizeof(struct message_transport_data) + WIREGUARD_AUTHTAG_LEN ||
        wireguard_get_message_type(data, len) != MESSAGE_TRANSPORT_DATA ||
        xSemaphoreTake(s_wg_tx_lock, 0) != pdTRUE) {
        return;
    }
    struct message_transport_data header;
    memcpy(&header, data, sizeof(header));
    uint64_t nonce = U8TO64_LITTLE(header.counter);
    uint8_t key[LP_POLY_KEY_SIZE];
    bool valid = false;
    struct wireguard_peer *peer = peer_lookup_by_receiver(netif->state, header.receiver);
    struct wireguard_keypair *keypair = peer ? get_peer_keypair_for_idx(peer, header.receiver) : NULL;
    if (nonce < REJECT_AFTER_MESSAGES && keypair && keypair->receiving_valid &&
        !wireguard_expired(keypair->keypair_millis, REJECT_AFTER_TIME)) {
        memcpy(key, keypair->receiving_key, sizeof(key));
        valid = true;
    }
    wg_state_unlock();
    if (valid) {
        lp_poly_submit(key, nonce);
        crypto_zero(key, sizeof(key));
    }
}
'''


MANAGER = r'''
void wireguardif_lp_prefetch(struct netif *netif, const uint8_t *data, size_t len);

static void prefetch_next_poly_key(microlink_t *ml)
{
    ml_rx_packet_t next;
    if (xQueuePeek(ml->wg_rx_queue, &next, 0) != pdTRUE || next.via_derp ||
        (next.owned_pbuf && next.owned_pbuf->len < 16)) {
        return;
    }
    wireguardif_lp_prefetch((struct netif *)ml->wg_netif, next.data, next.len);
}
'''
