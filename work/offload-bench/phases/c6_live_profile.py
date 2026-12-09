"""Instrument the live C6 camera socket without changing its transport."""

def instrument(host, work, here, app, edit):
    header = here / "vpn_rx_profile.h"
    edit(header, "STAGE_COUNT", "LIVE_TCP, LIVE_CREDIT, LIVE_APP_BYTES, LIVE_WAIT, LIVE_READ, LIVE_SDIO_WAIT, LIVE_DMA_WAIT, LIVE_TCP_AHEAD, LIVE_TCP_WND_CLOSED, STAGE_COUNT")
    edit(header, "extern uint32_t vpn_probe_timeout_us;", "#define vpn_probe_timeout_us 200000u")
    cmake = host / "main/CMakeLists.txt"
    edit(cmake, "register_component()", "register_component()\n"
         f'target_sources(${{COMPONENT_LIB}} PRIVATE "{(here / "c6_live_profile.c").as_posix()}")\n'
         f'target_include_directories(${{COMPONENT_LIB}} PRIVATE "{here.as_posix()}")')
    app_main = app / "app/c6_socket_app.c"
    edit(app_main, '            ESP_LOGI(TAG, "Tailscale connected");',
         '            extern void guition_c6_live_profile_start(void);\n'
         '            guition_c6_live_profile_start();\n'
         '            ESP_LOGI(TAG, "Tailscale connected");')
    service = app / "services/c6_socket_service.c"
    edit(service, '#include "c6_socket_service.h"', '#include "c6_socket_service.h"\n#include "vpn_rx_profile.h"')
    anchor = "            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);"
    edit(service, anchor, "            const uint32_t blocked = session.open ? vpn_probe_start() : 0;\n"
         + anchor + "\n            vpn_probe_stop(LIVE_SDIO_WAIT, blocked);")
    anchor = "        int count = c6_tcp_target_read(&session.target, header + 1, available, 20);"
    edit(service, anchor, "        const uint32_t started = vpn_probe_start();\n"
         + anchor + "\n        vpn_probe_stop(count == -2 ? LIVE_WAIT : LIVE_READ, started);")
    edit(service, "                session.credit -= count;",
         "                vpn_probe_count(LIVE_APP_BYTES, count);\n                session.credit -= count;")
    anchor = "                vTaskDelay(1);"
    edit(service, anchor, "                const uint32_t blocked = vpn_probe_start();\n"
         + anchor + "\n                vpn_probe_stop(LIVE_DMA_WAIT, blocked);")
    tcp = work / "idf554/components/lwip/lwip/src/core/tcp_in.c"
    signature = "void\ntcp_input(struct pbuf *p, struct netif *inp)"
    edit(tcp, signature, f'#include "{header.as_posix()}"\n\n'
         "static void tcp_input_impl(struct pbuf *p, struct netif *inp);\n\n" + signature + """
{
    const uint32_t started = inp->name[0] == 'w' && inp->name[1] == 'g' ? vpn_probe_start() : 0;
    tcp_input_impl(p, inp);
    vpn_probe_stop(LIVE_TCP, started);
}

static void
tcp_input_impl(struct pbuf *p, struct netif *inp)""")
    anchor = "    /* First, we check if we must trim the first edge."
    edit(tcp, anchor, """
    const struct netif *input = ip_current_input_netif();
    if (inseg.len && input && input->name[0] == 'w' && input->name[1] == 'g') {
      if (TCP_SEQ_LT(pcb->rcv_nxt, seqno)) {
        vpn_probe_count(LIVE_TCP_AHEAD, seqno - pcb->rcv_nxt);
      }
      if (pcb->rcv_ann_wnd == 0) {
        vpn_probe_count(LIVE_TCP_WND_CLOSED, 1);
      }
    }

""" + anchor)
    api = work / "idf554/components/lwip/lwip/src/api/api_msg.c"
    signature = "void\nlwip_netconn_do_recv(void *m)"
    edit(api, signature, f'#include "{header.as_posix()}"\n\n' + signature)
    anchor = "        tcp_recved(msg->conn->pcb.tcp, recved);"
    edit(api, anchor, "        const ip_addr_t *remote = &msg->conn->pcb.tcp->remote_ip;\n"
         "        const uint32_t started = IP_IS_V4(remote) && ip4_addr1(ip_2_ip4(remote)) == 100 &&\n"
         "            (ip4_addr2(ip_2_ip4(remote)) & 0xc0) == 64 ? vpn_probe_start() : 0;\n"
         + anchor + "\n        vpn_probe_stop(LIVE_CREDIT, started);")
