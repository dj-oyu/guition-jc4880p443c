"""Time the three stages of authenticated WireGuard data decryption."""


def instrument(component, probe_header, edit):
    wireguard = component / "components/wireguard_lwip/src"
    aead = wireguard / "crypto/refc/chacha20poly1305.c"
    edit(aead, '#include "poly1305-donna.h"', f'#include "poly1305-donna.h"\n#include "{probe_header}"')
    signature = ("bool chacha20poly1305_decrypt(uint8_t *dst, const uint8_t *src, size_t src_len, "
                 "const uint8_t *ad, size_t ad_len, uint64_t nonce, const uint8_t *key)")
    edit(aead, signature + " {",
         signature.replace("bool chacha20poly1305_decrypt(", "static bool decrypt(")[:-1] + ", bool measure) {")
    edit(aead, "\t\tdst_len = src_len - POLY1305_MAC_SIZE;",
         "\t\tdst_len = src_len - POLY1305_MAC_SIZE;\n"
         "\t\tconst uint32_t started = measure ? vpn_probe_start() : 0;")
    edit(aead, "\t\t// Calculate the MAC before attempting decryption",
         "\t\tconst uint32_t key_done = started ? vpn_probe_start() : 0;\n\n"
         "\t\t// Calculate the MAC before attempting decryption")
    edit(aead, "\t\tif (crypto_equal(mac, src + dst_len, POLY1305_MAC_SIZE)) {",
         "\t\tconst bool authenticated = crypto_equal(mac, src + dst_len, POLY1305_MAC_SIZE);\n"
         "\t\tconst uint32_t auth_done = started ? vpn_probe_start() : 0;\n"
         "\t\tif (authenticated) {")
    edit(aead, "\t\t\tresult = true;\n\t\t}\n\t}\n\treturn result;\n}\n\n// AEAD_XChaCha20_Poly1305",
         """\t\t\tresult = true;
		}
        const uint32_t finished = started ? vpn_probe_start() : 0;
        if (finished) {
            vpn_probe_count(WG_AEAD_KEY, key_done - started);
            vpn_probe_count(WG_AEAD_AUTH, auth_done - key_done);
            if (authenticated) {
                vpn_probe_count(WG_AEAD_CHACHA, finished - auth_done);
                vpn_probe_count(WG_AEAD_BYTES, dst_len);
            }
        }
	}
	return result;
}

""" + signature + """ {
    return decrypt(dst, src, src_len, ad, ad_len, nonce, key, false);
}

bool bench_wg_aead_decrypt(uint8_t *dst, const uint8_t *src, size_t src_len,
                           uint64_t nonce, const uint8_t *key) {
    return decrypt(dst, src, src_len, NULL, 0, nonce, key, true);
}

// AEAD_XChaCha20_Poly1305""")
    edit(wireguard / "wireguard.c", "bool wireguard_decrypt_packet(",
         "bool bench_wg_aead_decrypt(uint8_t *dst, const uint8_t *src, size_t src_len,\n"
         "                           uint64_t nonce, const uint8_t *key);\n\n"
         "bool wireguard_decrypt_packet(")
    edit(wireguard / "wireguard.c", "return wireguard_aead_decrypt(dst, src, src_len, NULL, 0, counter, keypair->receiving_key);",
         "return bench_wg_aead_decrypt(dst, src, src_len, counter, keypair->receiving_key);")
