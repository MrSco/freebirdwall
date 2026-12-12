#include "owner_pack.h"

#define DESC_BYTES 44u

static const unsigned char MAGIC[8] = {'F', 'W', 'O', 'T', 'A', '1', 0, 0};

int owner_pack_start(OwnerPack *p, uint32_t size, uint32_t desc_at, const unsigned char key[32]) {
    unsigned int i, any = 0;
    if (!p || !key) return OP_INVALID;
    for (i = 0; i < sizeof(*p); ++i) ((unsigned char *)p)[i] = 0;
    for (i = 0; i < 32; ++i) any |= key[i];
    if (!any || size < OP_TAIL + DESC_BYTES || desc_at > size - OP_TAIL - DESC_BYTES) return OP_INVALID;
    p->size = size; p->desc_at = desc_at;
    /* The checksum is the XOR of segment bytes: version 0 -> 1 and the zero
     * key -> key change it by exactly these bytes. */
    p->delta = 0x01;
    for (i = 0; i < 32; ++i) { p->key[i] = key[i]; p->delta ^= key[i]; }
    owner_sha256_init(&p->raw); owner_sha256_init(&p->packed); owner_sha256_init(&p->whole);
    p->state = 1;
    return OP_OK;
}

static int fail(OwnerPack *p, int e) { p->state = 0; return e; }

int owner_pack_feed(OwnerPack *p, const unsigned char *bytes, size_t n, OwnerPackOut out, void *user) {
    unsigned char buf[128];
    size_t used = 0, i;
    if (!p || p->state != 1 || !out || (!bytes && n)) return p ? fail(p, OP_STATE) : OP_STATE;
    if (n > (size_t)(p->size - p->at)) return fail(p, OP_INVALID);
    owner_sha256_update(&p->raw, bytes, n);
    for (i = 0; i < n; ++i, ++p->at) {
        unsigned char b = bytes[i];
        if (p->at >= p->size - OP_TAIL) { p->tail[p->at - (p->size - OP_TAIL)] = b; continue; }
        if (p->at >= p->desc_at && p->at < p->desc_at + DESC_BYTES) {
            uint32_t k = p->at - p->desc_at;
            unsigned char want = k < 8 ? MAGIC[k] : 0;
            if (b != want) return fail(p, OP_DESCRIPTOR);
            b = k < 8 ? b : k == 8 ? 1 : k < 12 ? 0 : p->key[k - 12];
        }
        buf[used++] = b;
        if (used == sizeof buf) {
            owner_sha256_update(&p->packed, buf, used);
            owner_sha256_update(&p->whole, buf, used);
            if (out(user, buf, used)) return fail(p, OP_OUT);
            used = 0;
        }
    }
    if (used) {
        owner_sha256_update(&p->packed, buf, used);
        owner_sha256_update(&p->whole, buf, used);
        if (out(user, buf, used)) return fail(p, OP_OUT);
    }
    return OP_OK;
}

int owner_pack_finish(OwnerPack *p, OwnerPackOut out, void *user, unsigned char raw_sha[32],
                      unsigned char packed_sha[32]) {
    unsigned char last[OP_TAIL];
    if (!p || p->state != 1 || !out) return p ? fail(p, OP_STATE) : OP_STATE;
    if (p->at != p->size) return fail(p, OP_INVALID);
    last[0] = (unsigned char)(p->tail[0] ^ p->delta);
    owner_sha256_update(&p->packed, last, 1);
    owner_sha256_final(&p->packed, last + 1);          /* the image's appended SHA-256 */
    owner_sha256_update(&p->whole, last, OP_TAIL);
    owner_sha256_final(&p->whole, packed_sha);
    owner_sha256_final(&p->raw, raw_sha);
    p->state = 0;
    return out(user, last, OP_TAIL) ? OP_OUT : OP_OK;
}
