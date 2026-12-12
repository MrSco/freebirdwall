#ifndef FLIGHTWALL_OWNER_PACK_H
#define FLIGHTWALL_OWNER_PACK_H
/* Packs an unpackaged owned image with this device's key while it streams
 * past, byte for byte what tools/package_owned.py pack() makes: the empty
 * descriptor at desc_at ("FWOTA1\0\0", version 0, 32 zero bytes) becomes
 * version 1 + key, and the image checksum byte and appended SHA-256 (its last
 * 33 bytes) are made again. Patched bytes go to out as they are final; the
 * last 33 come out of finish. Also hashes the stream as received, for the
 * signed SHA-256 the caller compares. No allocator, no I/O of its own. */
#include <stddef.h>
#include <stdint.h>
#include "owner_sha256.h"

#define OP_TAIL 33u
enum { OP_OK = 0, OP_INVALID = -1, OP_DESCRIPTOR = -2, OP_OUT = -3, OP_STATE = -4 };

typedef int (*OwnerPackOut)(void *user, const unsigned char *bytes, size_t n);   /* 0 = ok */

typedef struct {
    OwnerSha256 raw, packed, whole;   /* as received; packed up to its checksum; the whole packed file */
    uint32_t size, desc_at, at;
    unsigned char key[32], delta, tail[OP_TAIL];
    int state;   /* 1 streaming, 0 done or failed */
} OwnerPack;

/* size: the whole image; desc_at: the descriptor's offset (in the signed
 * manifest). OP_INVALID when the descriptor cannot lie before the tail or
 * the key is all zero. */
int owner_pack_start(OwnerPack *p, uint32_t size, uint32_t desc_at, const unsigned char key[32]);
/* OP_DESCRIPTOR when the bytes at desc_at are not the empty descriptor. */
int owner_pack_feed(OwnerPack *p, const unsigned char *bytes, size_t n, OwnerPackOut out, void *user);
/* After exactly size bytes: writes the new checksum byte and SHA-256, and
 * gives the SHA-256 of the stream as received (raw_sha) and of the whole
 * packed file (packed_sha, as the desk and the read-back compute it). */
int owner_pack_finish(OwnerPack *p, OwnerPackOut out, void *user, unsigned char raw_sha[32],
                      unsigned char packed_sha[32]);
#endif
