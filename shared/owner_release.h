#ifndef FLIGHTWALL_OWNER_RELEASE_H
#define FLIGHTWALL_OWNER_RELEASE_H
/* The text a website update's signature covers (latest.json; UPDATES.md
 * "Updates from the website"), exactly as installer/tools/release_update.py
 * signed_text() builds it. Returns its length, 0 when it does not fit. */
#include <stddef.h>
#include <stdint.h>

size_t owner_release_text(char *out, size_t cap, const char *version, const char *built, uint32_t size,
                          const char *sha256_hex, uint32_t desc_at, const char *path);
#endif
