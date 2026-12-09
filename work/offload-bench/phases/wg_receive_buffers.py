"""Compare the normal receive path with direct reads and in-place decryption."""


def instrument(host, component, probe_header, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "phase <= 14", "phase <= 20")
    edit(phase, "    int phase = read_phase();", """    int phase = read_phase();
    extern bool bench_wg_inplace, bench_udp_read_into_pbuf;
    bench_wg_inplace = phase == 18 || phase == 20;
    bench_udp_read_into_pbuf = phase == 19 || phase == 20;""")

    wireguard = component / "components/wireguard_lwip/src/wireguardif.c"
    edit(wireguard, "static void wireguardif_process_data_message(",
         "bool bench_wg_inplace;\n\nstatic void wireguardif_process_data_message(")
    edit(wireguard, "struct message_transport_data *data_hdr, size_t data_len, const ip_addr_t *addr, u16_t port) {",
         "struct message_transport_data *data_hdr, size_t data_len, const ip_addr_t *addr, u16_t port,\n"
         "                                              struct pbuf **incoming) {")
    edit(wireguard, "\t\t\tpbuf = NULL;\n\t\t\tif (nonce < REJECT_AFTER_MESSAGES) {",
         """\t\t\tpbuf = NULL;
            const size_t transport_header = sizeof(*data_hdr);
            const size_t plaintext_len = src_len - WIREGUARD_AUTHTAG_LEN;
            const bool can_reuse = bench_wg_inplace && !ip_addr_isany(addr) && plaintext_len > 0 &&
                (*incoming)->ref == 1 && (*incoming)->next == NULL &&
                pbuf_match_allocsrc(*incoming, PBUF_RAM) &&
                !((*incoming)->flags & PBUF_FLAG_IS_CUSTOM) &&
                (*incoming)->len == transport_header + src_len;
            if (nonce < REJECT_AFTER_MESSAGES && can_reuse) {
                pbuf = *incoming;
            } else if (nonce < REJECT_AFTER_MESSAGES) {
                vpn_probe_count(WG_RX_PLAIN_ALLOC, plaintext_len);""")
    edit(wireguard, "\t\t\t\tmemset(pbuf->payload, 0, pbuf->tot_len);\n\t\t\t\tuint32_t started = vpn_probe_start();\n"
                    "\t\t\t\tbool decrypt_ok = wireguard_decrypt_packet(pbuf->payload, src, src_len, nonce, keypair);\n"
                    "\t\t\t\tvpn_probe_stop(WG_DECRYPT, started);",
         """                if (!can_reuse) {
                    memset(pbuf->payload, 0, pbuf->tot_len);
                }
                uint32_t started = vpn_probe_start();
                bool decrypt_ok = wireguard_decrypt_packet(can_reuse ? src : pbuf->payload, src, src_len, nonce, keypair);
                vpn_probe_stop(WG_DECRYPT, started);
                if (can_reuse) {
                    // Keep the caller as owner on failure. The AEAD verifies the tag before it writes.
                    if (!decrypt_ok || pbuf_remove_header(pbuf, transport_header) != 0) {
                        return;
                    }
                    // This pbuf has one segment and one owner. Exclude the tag from the delivered data.
                    pbuf->len = pbuf->tot_len = (u16_t)plaintext_len;
                    *incoming = NULL;
                    vpn_probe_count(WG_RX_INPLACE, plaintext_len);
                }""")
    edit(wireguard, "wireguardif_process_data_message(device, peer, msg_data, len - 16, addr, port);",
         "wireguardif_process_data_message(device, peer, msg_data, len - 16, addr, port, &p);")
    edit(wireguard, "\t// Release data!\n\tpbuf_free(p);", "\tif (p) {\n\t\tpbuf_free(p);\n\t}")

    net = component / "src/ml_net_io.c"
    edit(net, '#include "lwip/pbuf.h"', f'#include "lwip/pbuf.h"\n#include "{probe_header}"\n\nbool bench_udp_read_into_pbuf;')
    edit(net, "    uint8_t udp_buf[ML_MAX_PACKET_SIZE + 64];",
         "    uint8_t udp_buf[ML_MAX_PACKET_SIZE + 64];\n    struct pbuf *udp_spare = NULL;")
    edit(net, "                int n = ml_recvfrom(ml->disco_sock4, udp_buf, sizeof(udp_buf),",
         """                if (bench_udp_read_into_pbuf && !udp_spare) {
                    udp_spare = pbuf_alloc(PBUF_RAW, sizeof(udp_buf), PBUF_RAM);
                }
                uint8_t *udp_data = udp_spare ? udp_spare->payload : udp_buf;
                int n = ml_recvfrom(ml->disco_sock4, udp_data, sizeof(udp_buf),""")
    edit(net, "                if (classify_packet(udp_buf, n) == PKT_WIREGUARD) {\n"
              "                    struct pbuf *p = pbuf_alloc(PBUF_RAW, n, PBUF_RAM);\n"
              "                    if (!p) break;\n"
              "                    if (pbuf_take(p, udp_buf, n) != ERR_OK) {\n"
              "                        pbuf_free(p);\n"
              "                        break;\n"
              "                    }",
         """                if (classify_packet(udp_data, n) == PKT_WIREGUARD) {
                    struct pbuf *p = udp_spare;
                    if (p) {
                        udp_spare = NULL;
                        pbuf_realloc(p, n);
                        vpn_probe_count(WG_UDP_PBUF, n);
                    } else {
                        p = pbuf_alloc(PBUF_RAW, n, PBUF_RAM);
                        if (!p) break;
                        if (pbuf_take(p, udp_data, n) != ERR_OK) {
                            pbuf_free(p);
                            break;
                        }
                        vpn_probe_count(WG_UDP_COPY, n);
                    }""")
    edit(net, "                    memcpy(pkt_data, udp_buf, n);\n                    route_udp_packet",
         "                    memcpy(pkt_data, udp_data, n);\n                    route_udp_packet")
    edit(net, '    ESP_LOGI(TAG, "Net I/O task exiting");',
         '    if (udp_spare) {\n        pbuf_free(udp_spare);\n    }\n    ESP_LOGI(TAG, "Net I/O task exiting");')
