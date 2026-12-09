"""Compare bounded WireGuard-to-lwIP delivery batches on the live C6."""

HEADER = r'''#pragma once

#include "lwip/err.h"
#include "lwip/ip_addr.h"

struct pbuf;
struct netif;
struct udp_pcb;

enum { WG_BATCH_MAX_PACKETS = 4 };
struct wg_rx_batch {
    struct pbuf *packets[WG_BATCH_MAX_PACKETS];
    struct netif *netif;
    unsigned count;
};

unsigned guition_wg_batch_limit(void);
void guition_wg_batch_flush(struct wg_rx_batch *batch);
void guition_wg_batch_receive(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                             const ip_addr_t *addr, u16_t port, struct wg_rx_batch *batch);
'''

DELIVERY = r'''
#if !LWIP_TCPIP_CORE_LOCKING_INPUT
#error WireGuard receive batching requires the configured lwIP input core lock
#endif

unsigned guition_wg_batch_limit(void)
{
    static uint32_t start;
    static unsigned previous;
    const uint32_t now = vpn_probe_start();
    if (!start) {
        start = now;
    }
    const uint32_t elapsed = now - start;
    const unsigned limit = elapsed < 30000000u ? 1 :
                           elapsed < 60000000u ? 2 :
                           elapsed < 90000000u ? WG_BATCH_MAX_PACKETS : 1;
    if (previous != limit) {
        previous = limit;
        ESP_LOGI("wg_rx_batch", "limit=%u", limit);
    }
    return limit;
}

void guition_wg_batch_flush(struct wg_rx_batch *batch)
{
    if (!batch->count) {
        return;
    }

    const uint32_t started = vpn_probe_start();
    LOCK_TCPIP_CORE();
    const uint32_t locked = vpn_probe_start();
    for (unsigned i = 0; i < batch->count; ++i) {
        struct pbuf *packet = batch->packets[i];
        if (ip_input(packet, batch->netif) != ERR_OK) {
            pbuf_free(packet);
        }
    }
    UNLOCK_TCPIP_CORE();
    vpn_probe_count(WG_BATCH_LOCK_WAIT, locked - started);
    vpn_probe_count(WG_BATCH_PACKETS, batch->count);
    batch->count = 0;
}

static err_t guition_wg_deliver(struct pbuf *packet, struct netif *netif,
                               struct wg_rx_batch *batch)
{
    if (!batch || netif->input != tcpip_input) {
        if (batch) {
            guition_wg_batch_flush(batch);
        }
        return netif->input(packet, netif);
    }
    if (batch->count == WG_BATCH_MAX_PACKETS ||
        (batch->count && batch->netif != netif)) {
        guition_wg_batch_flush(batch);
    }
    batch->netif = netif;
    batch->packets[batch->count++] = packet;
    return ERR_OK;
}
'''


def instrument(component, here, edit, *, fixed=False, profile_enabled=True):
    src = component / "components/wireguard_lwip/src"
    header = src / "wg_rx_batch_experiment.h"
    header.write_text(HEADER, encoding="utf-8")
    profile_header = here / "vpn_rx_profile.h"
    edit(profile_header, "STAGE_COUNT", "WG_BATCH_LOCK_WAIT, WG_BATCH_PACKETS, STAGE_COUNT")
    if profile_enabled:
        profile = here / "c6_live_profile.c"
        edit(profile, '{LIVE_SDIO_WAIT, "sdio_credit_wait_us"},',
             '{LIVE_SDIO_WAIT, "sdio_credit_wait_us"},\n'
             '        {WG_BATCH_LOCK_WAIT, "wg_batch_lock_wait_us"},\n'
             '        {WG_BATCH_PACKETS, "wg_batch_packets"},')

    wireguard = src / "wireguardif.c"
    edit(wireguard, '#include "wireguardif.h"',
         '#include "wireguardif.h"\n#include "wg_rx_batch_experiment.h"\n#include "esp_log.h"')
    old = ("static void wireguardif_process_data_message(struct wireguard_device *device, struct wireguard_peer *peer, "
           "struct message_transport_data *data_hdr, size_t data_len, const ip_addr_t *addr, u16_t port,\n"
           "                                              struct pbuf **incoming) {")
    delivery = DELIVERY
    if fixed:
        begin = delivery.index("unsigned guition_wg_batch_limit(void)")
        end = delivery.index("void guition_wg_batch_flush(", begin)
        delivery = delivery[:begin] + """unsigned guition_wg_batch_limit(void)
{
    return WG_BATCH_MAX_PACKETS;
}

""" + delivery[end:]
    edit(wireguard, old, delivery + "\n" + old[:-3] + ", struct wg_rx_batch *batch) {")
    edit(wireguard, "err_t input_err = device->netif->input(pbuf, device->netif);",
         "err_t input_err = guition_wg_deliver(pbuf, device->netif, batch);")
    old = ("void wireguardif_network_rx(void *arg, struct udp_pcb *pcb, struct pbuf *p, "
           "const ip_addr_t *addr, u16_t port) {")
    edit(wireguard, old, old + """
    guition_wg_batch_receive(arg, pcb, p, addr, port, NULL);
}

void guition_wg_batch_receive(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                              const ip_addr_t *addr, u16_t port, struct wg_rx_batch *batch) {""")
    edit(wireguard, "wireguardif_process_data_message(device, peer, msg_data, len - 16, addr, port, &p);",
         "wireguardif_process_data_message(device, peer, msg_data, len - 16, addr, port, &p, batch);")

    manager = component / "src/ml_wg_mgr.c"
    edit(manager, "static void process_wg_packet(microlink_t *ml, const ml_rx_packet_t *pkt) {",
         f'#include "{header.as_posix()}"\n\n'
         "static void process_wg_packet(microlink_t *ml, const ml_rx_packet_t *pkt, struct wg_rx_batch *batch) {")
    edit(manager, "    wireguardif_network_rx(device, NULL, p, &addr, pkt->src_port);",
         "    guition_wg_batch_receive(device, NULL, p, &addr, pkt->src_port, batch);")
    edit(manager, """            process_wg_packet(ml, &wg_pkt);
            while (xQueueReceive(ml->wg_rx_queue, &wg_pkt, 0) == pdTRUE) {
                process_wg_packet(ml, &wg_pkt);
            }""", """            const unsigned limit = guition_wg_batch_limit();
            struct wg_rx_batch batch = {0};
            do {
                if (wg_pkt.via_derp) {
                    guition_wg_batch_flush(&batch);
                    process_wg_packet(ml, &wg_pkt, NULL);
                } else {
                    process_wg_packet(ml, &wg_pkt, &batch);
                    if (batch.count >= limit) {
                        guition_wg_batch_flush(&batch);
                    }
                }
            } while (xQueueReceive(ml->wg_rx_queue, &wg_pkt, 0) == pdTRUE);
            guition_wg_batch_flush(&batch);""")
