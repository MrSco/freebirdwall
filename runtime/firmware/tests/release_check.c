/* Desktop driver for the wall's website-update signature check
 * (tests/test_release.py): the signed text from shared/owner_release.c, its
 * SHA-256, and the source-built TLS library's ECDSA P-256 check, as
 * web_update.cpp runs them.
 *   release_check <pubkey hex 130> <sig hex> <version> <built> <size> <sha256> <desc_at> <path>
 * Prints {"verified":true|false,"text_bytes":N}. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "owner_release.h"
#include "owner_sha256.h"
#include "tls_port.h"

static size_t unhex(const char *s, unsigned char *out, size_t cap){
    size_t n = strlen(s) / 2;
    if (n > cap) return 0;
    for (size_t i = 0; i < n; ++i) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return 0; out[i] = (unsigned char)v; }
    return n;
}

int main(int argc, char **argv){
    unsigned char key[65], sig[80], digest[32];
    static unsigned char arena[49152];
    char text[320];
    if (argc != 9) return 2;
    size_t kn = unhex(argv[1], key, sizeof key), sn = unhex(argv[2], sig, sizeof sig);
    size_t n = owner_release_text(text, sizeof text, argv[3], argv[4], (uint32_t)strtoul(argv[5], NULL, 10), argv[6],
                                  (uint32_t)strtoul(argv[7], NULL, 10), argv[8]);
    OwnerSha256 h;
    owner_sha256_init(&h);
    owner_sha256_update(&h, text, n);
    owner_sha256_final(&h, digest);
    int ok = n && kn == 65 && sn && fw_tls_ecdsa_p256_verify(arena, sizeof arena, key, kn, digest, sig, sn);
    printf("{\"verified\":%s,\"text_bytes\":%u}\n", ok ? "true" : "false", (unsigned)n);
    return 0;
}
