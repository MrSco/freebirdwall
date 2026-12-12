#include "owner_release.h"
#include <stdio.h>

size_t owner_release_text(char *out, size_t cap, const char *version, const char *built, uint32_t size,
                          const char *sha256_hex, uint32_t desc_at, const char *path) {
    int n = snprintf(out, cap, "freebirdwall-update-1\nversion=%s\nbuilt=%s\nsize=%lu\nsha256=%s\ndesc_at=%lu\npath=%s\n",
                     version, built, (unsigned long)size, sha256_hex, (unsigned long)desc_at, path);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
