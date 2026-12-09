"""Compare TCP receive credit batching and short RV32 ChaCha20 output."""

import json


def instrument(host, work, here, component, edit, *, wait_profile):
    phase = host / "main/c6_phase.c"
    high = 54 if wait_profile else 53
    valid = f"((phase >= 24 && phase <= {high}) || phase == 56)"
    edit(phase, valid, f"({valid} || (phase >= 61 && phase <= 65))")
    edit(phase, "    bench_poly1305_aligned = phase == 56;", """    bench_poly1305_aligned = phase == 56 || phase >= 61;
    extern bool bench_lwip_credit_batch, bench_wg_chacha_short, bench_wg_chacha_columns;
    extern bool bench_wg_mbedtls_selftest(void);
    bench_lwip_credit_batch = phase == 61;
    bench_wg_chacha_short = phase == 62;
    bench_wg_chacha_columns = phase == 63;
    if (bench_wg_chacha_short) {
        ESP_RETURN_ON_FALSE(bench_chacha_rv32_selftest() && bench_wg_mbedtls_selftest(),
                            ESP_FAIL, TAG, "ChaCha20 short output self-test failed");
        ESP_LOGI(TAG, "ChaCha20 short output self-test passed");
    }""")
    edit(phase, '        ESP_LOGI(TAG, "ChaCha20 short output self-test passed");\n    }',
         '''        ESP_LOGI(TAG, "ChaCha20 short output self-test passed");
    }
    if (bench_wg_chacha_columns) {
        ESP_RETURN_ON_FALSE(bench_chacha_rv32_selftest(), ESP_FAIL, TAG, "ChaCha20 column cache self-test failed");
        ESP_LOGI(TAG, "ChaCha20 column cache self-test passed");
    }''')
    if wait_profile:
        edit(phase, "if (phase >= 53) {\n        profile_route_only = false;",
             "if (phase >= 53 && phase <= 63) {\n        profile_route_only = false;")
    else:
        edit(phase, "if (phase == 53 || phase == 56)",
             "if (phase == 53 || phase == 56 || (phase >= 61 && phase <= 63))")
    edit(phase, '"wg_plain_large",', '"wg_plain_large", "tcp_recv_credit",')
    instrument_lwip(work, here, component, edit)
    instrument_chacha(here, component, edit)
    instrument_column_cache(here, component, edit)
    instrument_iram_comparison(phase, here, component, edit)


def instrument_iram_comparison(phase, here, component, edit):
    edit(phase, "    bench_lwip_credit_batch = phase == 61;", """    bench_lwip_credit_batch = phase == 61 || phase >= 64;
    extern bool bench_wg_chacha_iram;
    bench_wg_chacha_iram = phase == 65;
    if (phase >= 64) {
        profile_route_only = true;
        cpu_profile_enabled = false;
    }
    if (bench_wg_chacha_iram) {
        ESP_RETURN_ON_FALSE(bench_chacha_rv32_selftest(), ESP_FAIL, TAG, "ChaCha20 IRAM self-test failed");
        ESP_LOGI(TAG, "ChaCha20 IRAM self-test passed");
    }""")
    source = (here / "chacha_rv32.S").read_text(encoding="utf-8")
    source = source.replace(".text.bench_chacha_rv32_blocks", ".iram1.bench_chacha_rv32_blocks")
    source = source.replace("bench_chacha_rv32_blocks", "bench_chacha_rv32_iram")
    assembly = "\n".join(json.dumps(line + "\n") for line in source.splitlines())
    chacha = component / "components/wireguard_lwip/src/crypto/refc/chacha20.c"
    edit(chacha, "bool bench_wg_chacha_columns;", f"__asm__(\n{assembly}\n);\n\n" + """
extern void bench_chacha_rv32_iram(uint32_t *state, uint8_t *out, const uint8_t *in, uint32_t blocks);
bool bench_wg_chacha_iram;
bool bench_wg_chacha_columns;""")
    edit(chacha, "        if (bench_wg_chacha_columns && blocks >= 2) {",
         """        if (bench_wg_chacha_iram) {
            bench_chacha_rv32_iram(ctx->state, out, in, blocks);
        } else if (bench_wg_chacha_columns && blocks >= 2) {""")


def instrument_lwip(work, here, component, edit):
    sockets = work / "idf554/components/lwip/lwip/src/api/sockets.c"
    helper = "static ssize_t\nlwip_recv_tcp(struct lwip_sock *sock, void *mem, size_t len, int flags)"
    header = (here / "vpn_rx_profile.h").as_posix()
    edit(sockets, helper, f'#include "{header}"\n\n' + CREDIT_HELPER + "\n" +
         helper[:-1] + ", size_t *credit, int profile_credit)")
    edit(sockets, "      err = netconn_recv_tcp_pbuf_flags(sock->conn, &p, apiflags);", """      if (credit && *credit && !(apiflags & NETCONN_DONTBLOCK)) {
        err = netconn_recv_tcp_pbuf_flags(sock->conn, &p, apiflags | NETCONN_DONTBLOCK);
        if (err == ERR_WOULDBLOCK) {
          /* Return credit before sleeping for the next segment. */
          bench_tcp_return_credit(sock, *credit, profile_credit);
          *credit = 0;
          err = netconn_recv_tcp_pbuf_flags(sock->conn, &p, apiflags);
        }
      } else {
        err = netconn_recv_tcp_pbuf_flags(sock->conn, &p, apiflags);
      }""")
    edit(sockets, "    netconn_tcp_recvd(sock->conn, (size_t)recvd);", """    if (credit) {
      *credit += (size_t)recvd;
      if (*credit >= 4096) {
        bench_tcp_return_credit(sock, *credit, profile_credit);
        *credit = 0;
      }
    } else {
      bench_tcp_return_credit(sock, (size_t)recvd, profile_credit);
    }""")
    edit(sockets, "lwip_recv_tcp(sock, mem, len, flags)",
         "lwip_recv_tcp(sock, mem, len, flags, NULL, 0)")
    edit(sockets, "message->msg_iov[i].iov_len, recv_flags);",
         "message->msg_iov[i].iov_len, recv_flags, NULL, 0);")
    edit(sockets, "  return recvd;\n}\n#endif", "  return recvd;\n}\n" + RECEIVE_WRAPPER + "\n#endif")

    tcp = component / "src/ml_tcp.c"
    edit(tcp, "    uint16_t peer_port;", "    uint16_t peer_port;\n    size_t bench_credit_pending;")
    edit(tcp, "    int n = recv(sock->fd, buffer, len, 0);", """    int n = sock->peer_port == 18083
        ? bench_lwip_recv_credit(sock->fd, buffer, len,
                                 bench_lwip_credit_batch ? &sock->bench_credit_pending : NULL)
        : recv(sock->fd, buffer, len, 0);""")
    edit(tcp, "int microlink_tcp_recv(", """bool bench_lwip_credit_batch;
extern ssize_t bench_lwip_recv_credit(int s, void *mem, size_t len, size_t *credit);

int microlink_tcp_recv(""")

    edit(here / "vpn_rx_profile.h", "WG_PLAIN_LARGE, STAGE_COUNT",
         "WG_PLAIN_LARGE, TCP_RECV_CREDIT, STAGE_COUNT")


def instrument_chacha(here, component, edit):
    refc = component / "components/wireguard_lwip/src/crypto/refc"
    source = (here / "chacha_rv32.S").read_text(encoding="utf-8")
    start = source.index("    output a4, 0")
    finish = source.index("    lw s0, 0(sp)")
    words = source[start:source.index("    output s2, 48", start)].splitlines()
    output = ["    beqz a2, 4f"]
    for offset in range(0, 12, 4):
        output.extend(words[offset:offset + 4])
        if offset < 8:
            output.extend(("    addi a3, a3, -1", "    beqz a3, 5f"))
    output.extend(("    j 5f", "4:"))
    output.extend(line.replace("output", "keystream") for line in words[:8])
    output.extend(("5:", "    lw t6, 48(a0)", "    addi t6, t6, 1", "    sw t6, 48(a0)"))
    source = (source[:start] + "\n".join(output) + "\n" + source[finish:])
    source = source.replace("bench_chacha_rv32_blocks", "bench_chacha_rv32_short")
    source = source.replace("/* a0: state, a1: destination, a2: source, a3: full block count. */",
                            KEYSTREAM_MACRO)
    source = source.replace(".purgem output", ".purgem output\n.purgem keystream")
    assembly = "\n".join(json.dumps(line + "\n") for line in source.splitlines())
    declaration = ("extern void bench_chacha_rv32_short(uint32_t *state, uint8_t *out, "
                   "const uint8_t *in, uint32_t chunks);")
    chacha = refc / "chacha20.c"
    edit(chacha, "bool bench_wg_chacha_tail;", f"__asm__(\n{assembly}\n);\n\n" +
         declaration + "\nbool bench_wg_chacha_short;\nbool bench_wg_chacha_tail;")
    edit(chacha, "    if (len && bench_wg_chacha_tail", """    if (bench_wg_chacha_short && len && len < 64 && len % 16 == 0 &&
        (((uintptr_t)out | (uintptr_t)in) & 3u) == 0) {
        bench_chacha_rv32_short(ctx->state, out, in, len / 16);
        return;
    }
    if (len && bench_wg_chacha_tail""")
    edit(chacha, "sizes[] = {0, 1,", "sizes[] = {0, 1, 16, 32, 48, 80, 96, 112,")
    aead = refc / "chacha20poly1305.c"
    edit(aead, "static void bench_wg_poly_key(struct chacha20_ctx *ctx, uint8_t key[32])\n{",
         declaration + """
extern bool bench_wg_chacha_short;

static void bench_wg_poly_key(struct chacha20_ctx *ctx, uint8_t key[32])
{
    if (bench_wg_chacha_short && ((uintptr_t)key & 3u) == 0) {
        bench_chacha_rv32_short(ctx->state, key, NULL, 2);
        return;
    }""")
    edit(aead, "    uint8_t one_time_key[32], lengths[16] = {0};",
         "    _Alignas(4) uint8_t one_time_key[32];\n    uint8_t lengths[16] = {0};")


def instrument_column_cache(here, component, edit):
    source = (here / "chacha_rv32.S").read_text(encoding="utf-8")
    source = source.replace("bench_chacha_rv32_blocks", "bench_chacha_rv32_columns")
    source = source.replace("    addi sp, sp, -32", "    addi sp, sp, -80")
    load_start = source.index("\n1:\n") + len("\n1:\n")
    loop_start = source.index("    li s7, 5", load_start)
    # Column zero depends on the counter in s2. Columns one through three
    # depend only on the rest of the input state, which stays fixed in this call.
    independent = ("a5", "a6", "a7", "t1", "t2", "t3", "t5", "s0", "s1", "s3", "s4", "s5")
    load_state = source[load_start:loop_start].splitlines()
    seed_loads = []
    seed_stores = []
    seed_clear = []
    for index, line in enumerate(load_state):
        reg = line.split()[1].rstrip(",")
        if reg in independent:
            slot = 32 + 4 * len(seed_stores)
            seed_loads.append(line)
            seed_stores.append(f"    sw {reg}, {slot}(sp)")
            seed_clear.append(f"    sw zero, {slot}(sp)")
            load_state[index] = f"    lw {reg}, {slot}(sp)"
    round_lines = source.split(".macro double_round\n", 1)[1].split(".endm", 1)[0].splitlines()
    seed = "\n".join(seed_loads + round_lines[1:4] + seed_stores)
    first_round = "\n".join([round_lines[0], *round_lines[4:]])
    source = (source[:load_start - len("1:\n")] + seed + "\n1:\n" + "\n".join(load_state) +
              "\n" + first_round + "\n    double_round\n" + source[loop_start:])
    source = source.replace("    li s7, 5", "    li s7, 4")
    source = source.replace("    addi sp, sp, 32", "\n".join(seed_clear) + "\n    addi sp, sp, 80")
    assembly = "\n".join(json.dumps(line + "\n") for line in source.splitlines())
    chacha = component / "components/wireguard_lwip/src/crypto/refc/chacha20.c"
    edit(chacha, "bool bench_wg_chacha_short;", f"__asm__(\n{assembly}\n);\n\n" + """
extern void bench_chacha_rv32_columns(uint32_t *state, uint8_t *out, const uint8_t *in, uint32_t blocks);
bool bench_wg_chacha_columns;
bool bench_wg_chacha_short;""")
    edit(chacha, "        bench_chacha_rv32_blocks(ctx->state, out, in, blocks);",
         """        if (bench_wg_chacha_columns && blocks >= 2) {
            bench_chacha_rv32_columns(ctx->state, out, in, blocks);
        } else {
            bench_chacha_rv32_blocks(ctx->state, out, in, blocks);
        }""")


CREDIT_HELPER = """static void
bench_tcp_return_credit(struct lwip_sock *sock, size_t credit, int profile)
{
  uint32_t started = profile ? vpn_probe_start() : 0;
  netconn_tcp_recvd(sock->conn, credit);
  if (started) {
    vpn_probe_stop(TCP_RECV_CREDIT, started);
  }
}
"""


RECEIVE_WRAPPER = """
ssize_t bench_lwip_recv_credit(int s, void *mem, size_t len, size_t *credit);

ssize_t
bench_lwip_recv_credit(int s, void *mem, size_t len, size_t *credit)
{
  struct lwip_sock *sock = get_socket(s);
  ssize_t received;
  if (!sock) {
    return -1;
  }
  if (NETCONNTYPE_GROUP(netconn_type(sock->conn)) != NETCONN_TCP) {
    set_errno(EINVAL);
    done_socket(sock);
    return -1;
  }
  received = lwip_recv_tcp(sock, mem, len, 0, credit, 1);
  done_socket(sock);
  return received;
}
"""


KEYSTREAM_MACRO = r"""
.macro keystream word, offset
    lw  s6, \offset(a0)
    add \word, \word, s6
    sw  \word, \offset(a1)
.endm

/* a0: state, a1: destination, a2: source or NULL for key, a3: 16-byte chunks. */
"""
