"""Keep direct UDP datagrams in an owned lwIP pbuf across the WG RX queue."""


def optimize(component, edit):
    queue_types = component / "include/microlink_internal.h"
    edit(queue_types, "} ml_rx_packet_t;", "    struct pbuf *owned_pbuf;\n} ml_rx_packet_t;")
    net = component / "src/ml_net_io.c"
    edit(net, '#include "lwip/netdb.h"', '#include "lwip/netdb.h"\n#include "lwip/pbuf.h"')
    start = """                uint8_t *pkt_data = malloc(n);
                if (!pkt_data) break;
                memcpy(pkt_data, udp_buf, n);
                uint32_t src_ip = ntohl(src_addr.sin_addr.s_addr);
                uint16_t src_port = ntohs(src_addr.sin_port);
                route_udp_packet(ml, pkt_data, n, src_ip, src_port);"""
    edit(net, start, """                uint32_t src_ip = ntohl(src_addr.sin_addr.s_addr);
                uint16_t src_port = ntohs(src_addr.sin_port);
                if (classify_packet(udp_buf, n) == PKT_WIREGUARD) {
                    struct pbuf *p = pbuf_alloc(PBUF_RAW, n, PBUF_RAM);
                    if (!p) break;
                    if (pbuf_take(p, udp_buf, n) != ERR_OK) {
                        pbuf_free(p);
                        break;
                    }
                    ml_rx_packet_t pkt = {
                        .data = p->payload,
                        .len = n,
                        .src_ip = src_ip,
                        .src_port = src_port,
                        .owned_pbuf = p,
                    };
                    if (xQueueSend(ml->wg_rx_queue, &pkt, 0) == pdTRUE) {
                        ml_wg_mgr_wake(ml);
                    } else {
                        pbuf_free(p);
                    }
                } else {
                    uint8_t *pkt_data = malloc(n);
                    if (!pkt_data) break;
                    memcpy(pkt_data, udp_buf, n);
                    route_udp_packet(ml, pkt_data, n, src_ip, src_port);
                }""")

    manager = component / "src/ml_wg_mgr.c"
    file = manager.read_text(encoding="utf-8")
    begin = file.index("    if (!ml->wg_netif) {", file.index("static void process_wg_packet("))
    end = file.index("    /* Build source address */", begin)
    edit(manager, file[begin:end], """    struct netif *netif = ml->wg_netif;
    void *device = netif ? netif->state : NULL;
    struct pbuf *p = pkt->owned_pbuf;
    if (!device) {
        if (p) {
            pbuf_free(p);
        } else {
            free(pkt->data);
        }
        return;
    }
    if (!p) {
        p = pbuf_alloc(PBUF_RAW, pkt->len, PBUF_RAM);
        if (!p || pbuf_take(p, pkt->data, pkt->len) != ERR_OK) {
            if (p) pbuf_free(p);
            free(pkt->data);
            return;
        }
        free(pkt->data);
    }

""")

    lifecycle = component / "src/microlink.c"
    edit(lifecycle, '#include "microlink_internal.h"', '#include "microlink_internal.h"\n#include "lwip/pbuf.h"')
    edit(lifecycle, "        while (xQueueReceive(rxq[i], &pkt, 0) == pdTRUE) { free(pkt.data); dropped++; }",
         """        while (xQueueReceive(rxq[i], &pkt, 0) == pdTRUE) {
            if (pkt.owned_pbuf) {
                pbuf_free(pkt.owned_pbuf);
            } else {
                free(pkt.data);
            }
            dropped++;
        }""")
