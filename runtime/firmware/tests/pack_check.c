/* Desktop driver for shared/owner_pack.c (tests/test_pack.py):
 *   pack_check <image> <key hex> <desc_at> <chunk> <out>
 * Streams the image through the packer in pieces of <chunk> bytes, writes the
 * packed image to <out>, prints {"rc":..,"raw":"<sha>","packed":"<sha>"}. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "owner_pack.h"

static int put(void *user, const unsigned char *b, size_t n){
    return fwrite(b, 1, n, (FILE *)user) == n ? 0 : 1;
}

static void hex(const unsigned char *b, char *out){
    for (int i = 0; i < 32; ++i) sprintf(out + 2 * i, "%02x", b[i]);
}

int main(int argc, char **argv){
    unsigned char key[32], raw[32], packed[32], *img;
    char rh[65] = "", ph[65] = "";
    long size;
    size_t chunk, at = 0;
    int rc;
    OwnerPack p;
    FILE *f, *o;
    if (argc != 6) return 2;
    for (int i = 0; i < 32; ++i) { unsigned v; sscanf(argv[2] + 2 * i, "%2x", &v); key[i] = (unsigned char)v; }
    f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
    img = malloc((size_t)size);
    if (!img || fread(img, 1, (size_t)size, f) != (size_t)size) return 2;
    fclose(f);
    chunk = (size_t)strtoul(argv[4], NULL, 10);
    o = fopen(argv[5], "wb");
    if (!o) return 2;
    rc = owner_pack_start(&p, (uint32_t)size, (uint32_t)strtoul(argv[3], NULL, 10), key);
    while (!rc && at < (size_t)size) {
        size_t n = (size_t)size - at < chunk ? (size_t)size - at : chunk;
        rc = owner_pack_feed(&p, img + at, n, put, o);
        at += n;
    }
    if (!rc) {
        rc = owner_pack_finish(&p, put, o, raw, packed);
        if (!rc) { hex(raw, rh); hex(packed, ph); }
    }
    fclose(o);
    printf("{\"rc\":%d,\"raw\":\"%s\",\"packed\":\"%s\"}\n", rc, rh, ph);
    return 0;
}
