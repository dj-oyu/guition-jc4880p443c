"""Queue received WireGuard pbufs from the existing lwIP socket PCB."""


HOOK = r'''
#include "lwip/udp.h"
#include "lwip/tcpip.h"
#include "{probe}"

unsigned bench_raw_udp_depth;

static void bench_raw_udp_receive(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                                  const ip_addr_t *addr, u16_t port)
{{
    microlink_t *ml = arg;
    uint8_t short_header[4];
    const uint8_t *header = p->payload;
    if (p->len < sizeof(short_header)) {{
        header = pbuf_copy_partial(p, short_header, sizeof(short_header), 0) == sizeof(short_header)
            ? short_header : NULL;
    }}
    if (p->tot_len >= 32 && addr && IP_IS_V4(addr) &&
        header && header[0] == 4 && (header[1] | header[2] | header[3]) == 0) {{
        if (uxQueueMessagesWaiting(ml->wg_rx_queue) < bench_raw_udp_depth) {{
            ml_rx_packet_t packet = {{
                .data = p->payload,
                .len = p->tot_len,
                .src_ip = ntohl(ip_addr_get_ip4_u32(addr)),
                .src_port = port,
                .owned_pbuf = p,
            }};
            const u16_t len = p->tot_len;
            if (xQueueSend(ml->wg_rx_queue, &packet, 0) == pdTRUE) {{
                vpn_probe_count(WG_RAW_QUEUED, len);
                ml_wg_mgr_wake(ml);
                return;
            }}
        }}
        vpn_probe_count(WG_RAW_FALLBACK, p->tot_len);
    }}
    ml->bench_raw_previous(ml->bench_raw_arg, pcb, p, addr, port);
}}

static void bench_raw_udp_attach(microlink_t *ml)
{{
    if (!bench_raw_udp_depth || !ml->disco_local_port) {{
        return;
    }}
    LOCK_TCPIP_CORE();
    struct udp_pcb *match = NULL;
    for (struct udp_pcb *pcb = udp_pcbs; pcb; pcb = pcb->next) {{
        if (pcb->local_port == ml->disco_local_port && pcb->recv && IP_IS_V4_VAL(pcb->local_ip)) {{
            if (match) {{
                match = NULL;
                break;
            }}
            match = pcb;
        }}
    }}
    if (match) {{
        ml->bench_raw_pcb = match;
        ml->bench_raw_previous = match->recv;
        ml->bench_raw_arg = match->recv_arg;
        udp_recv(match, bench_raw_udp_receive, ml);
    }}
    UNLOCK_TCPIP_CORE();
    if (match) {{
        ESP_LOGI("raw_queue", "WG data queue attached port=%u depth=%u", ml->disco_local_port, bench_raw_udp_depth);
    }} else {{
        ESP_LOGE("raw_queue", "Could not attach WG data queue");
    }}
}}

static void bench_raw_udp_detach(microlink_t *ml)
{{
    if (!ml->bench_raw_pcb) {{
        return;
    }}
    LOCK_TCPIP_CORE();
    for (struct udp_pcb *pcb = udp_pcbs; pcb; pcb = pcb->next) {{
        if (pcb == ml->bench_raw_pcb && pcb->recv == bench_raw_udp_receive && pcb->recv_arg == ml) {{
            udp_recv(pcb, ml->bench_raw_previous, ml->bench_raw_arg);
            break;
        }}
    }}
    ml->bench_raw_pcb = NULL;
    UNLOCK_TCPIP_CORE();
}}
'''


def instrument(host, component, probe_header, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "(phase <= 20 || phase == 22)", "(phase <= 20 || phase == 22 || phase == 24 || phase == 25)")
    edit(phase, "bench_wg_inplace = phase == 18 || phase == 20 || phase == 22;",
         "bench_wg_inplace = phase == 18 || phase == 20 || phase == 22 || phase == 24 || phase == 25;\n"
         "    extern unsigned bench_raw_udp_depth;\n"
         "    bench_raw_udp_depth = phase == 24 ? 8 : phase == 25 ? 16 : 0;")
    edit(phase, "bench_chacha_rv32 = phase == 22;", "bench_chacha_rv32 = phase == 22 || phase == 24 || phase == 25;")

    internal = component / "include/microlink_internal.h"
    edit(internal, '#include "esp_heap_caps.h"', '#include "esp_heap_caps.h"\n#include "lwip/udp.h"')
    edit(internal, "    int disco_sock4;", """    struct udp_pcb *bench_raw_pcb;
    udp_recv_fn bench_raw_previous;
    void *bench_raw_arg;
    int disco_sock4;""")

    lifecycle = component / "src/microlink.c"
    edit(lifecycle, '#include "lwip/sockets.h"', '#include "lwip/sockets.h"\n' + HOOK.format(probe=probe_header))
    edit(lifecycle, "    if (ml->disco_sock4 >= 0) { ml_close_sock(ml->disco_sock4); ml->disco_sock4 = -1; }",
         "    bench_raw_udp_detach(ml);\n"
         "    if (ml->disco_sock4 >= 0) { ml_close_sock(ml->disco_sock4); ml->disco_sock4 = -1; }")
    edit(lifecycle, "    int old_disco = ml->disco_sock4;", "    bench_raw_udp_detach(ml);\n    int old_disco = ml->disco_sock4;")
    for message in ("DISCO/magicsock UDP socket bound to port %d", "Rebind: DISCO socket rebound to port %d"):
        anchor = f'        ESP_LOGI(TAG, "{message}", ml->disco_local_port);'
        edit(lifecycle, anchor, anchor + "\n        bench_raw_udp_attach(ml);")

    manager = component / "src/ml_wg_mgr.c"
    edit(manager, "    /* Build source address */", """    if (p->next) {
        p = pbuf_coalesce(p, PBUF_RAW);
        if (p->next) {
            vpn_probe_count(WG_RAW_CHAIN_DROP, p->tot_len);
            pbuf_free(p);
            return;
        }
        vpn_probe_count(WG_RAW_COALESCED, p->tot_len);
    }

    /* Build source address */""")
