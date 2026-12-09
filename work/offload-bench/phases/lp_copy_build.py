"""Replace the LP key worker with a scoped pbuf copy experiment."""

def instrument(host, work, component, app, here, edit):
    worker_dir = app / "experiments"
    edit(host / "CMakeLists.txt", "project(network_adapter)",
         "list(APPEND COMPONENTS ulp)\nproject(network_adapter)")
    cmake = host / "main/CMakeLists.txt"
    text = cmake.read_text(encoding="utf-8")
    begin = text.index("register_component()")
    end = text.index("\n\n", begin)
    current = text[begin:end]
    edit(cmake, current, current + f"""
target_compile_definitions(${{COMPONENT_LIB}} PRIVATE GUITION_LP_COPY)
target_include_directories(${{COMPONENT_LIB}} PRIVATE "{worker_dir.as_posix()}")
target_sources(${{COMPONENT_LIB}} PRIVATE "{(worker_dir / 'lp_copy.c').as_posix()}")
ulp_embed_binary(guition_lp_copy
    "{(worker_dir / 'lp_copy_worker.c').as_posix()}"
    "{(worker_dir / 'lp_copy.c').as_posix()}")
""".rstrip())
    c6_app = app / "app/c6_socket_app.c"
    edit(c6_app, "#include \"usb_config_line.h\"",
         "#include \"usb_config_line.h\"\n#include \"lp_copy.h\"")
    edit(c6_app, "    const microlink_config_t config = {",
         "    lp_copy_start();\n    const microlink_config_t config = {")
    service = app / "services/c6_socket_service.c"
    edit(service, '#include "c6_socket_service.h"',
         '#include "c6_socket_service.h"\n#include "lp_copy.h"')
    edit(service, "            esp_err_t sent = c6_sdio_tx_commit",
         "            lp_copy_record_sdio_ready();\n            esp_err_t sent = c6_sdio_tx_commit")
    profile = here / "c6_live_profile.c"
    edit(profile, "#include \"vpn_rx_profile.h\"",
         "#include \"vpn_rx_profile.h\"\n#include \"lp_copy.h\"")
    edit(profile, "            for (size_t i = 0;", "            lp_copy_report();\n            for (size_t i = 0;")
    sockets = work / "idf554/components/lwip/lwip/src/api/sockets.c"
    anchor = "    pbuf_copy_partial(p, (u8_t *)mem + recvd, copylen, 0);"
    # Limit the hook to the existing TCP receive helper.
    text = sockets.read_text(encoding="utf-8")
    start = text.index("    /* copy the contents of the received buffer into\n")
    end = text.index("    recvd += copylen;", start)
    old = text[start:end]
    assert anchor in old
    edit(sockets, old, old.replace(anchor, f'''
    extern void lp_copy_pbuf(const struct pbuf *, void *, uint16_t);
    if (profile_credit == 2) {{
      lp_copy_pbuf(p, (u8_t *)mem + recvd, copylen);
    }} else {{
  {anchor}
    }}
'''.rstrip()))
    edit(sockets, "  received = lwip_recv_tcp(sock, mem, len, 0, credit, 1);",
         "  received = lwip_recv_tcp(sock, mem, len, 0, credit, credit ? 1 : 2);")
    tcp = component / "src/ml_tcp.c"
    edit(tcp, ": recv(sock->fd, buffer, len, 0);",
         ": bench_lwip_recv_credit(sock->fd, buffer, len, NULL);")
