#ifndef FLIGHTWALL_OWNER_UPDATE_H
#define FLIGHTWALL_OWNER_UPDATE_H
/* The owner's Wi-Fi update service on port 8787 (UPDATES.md): the same keyed
 * protocol as the owner-modified stock firmware, so the desk works unchanged —
 * GET /v1/firmware, PUT /v1/firmware, POST /v1/firmware/confirm — plus
 * POST /v1/firmware/switch to boot the image in the other slot (stock). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define FW_UPDATE_PORT 8787

/* Hashes the running image and starts the server. display_ok feeds the
 * health check a confirmation requires. */
bool fw_owner_update_start(bool display_ok);

/* True once this boot's pending image was confirmed (kept). */
bool fw_owner_update_confirmed(void);

/* Keeps a pending keepable image once it has been up a minute, online, with
 * the panel running (app_main.c asks while it waits). True when kept. */
bool fw_owner_update_self_confirm(void);

/* A website update (web_update.h), written like an upload into the slot not
 * running: begin, write in order, then finish with the SHA-256 of the whole
 * packed file. finish verifies, reads back, selects the slot and restarts
 * the wall 0.3 s later; abort drops a write that failed. begin refuses while
 * this image is unconfirmed or another write runs. */
bool fw_owner_update_local_begin(uint32_t length);
bool fw_owner_update_local_write(const uint8_t *p, size_t n);
bool fw_owner_update_local_finish(const uint8_t packed_sha[32]);
void fw_owner_update_local_abort(void);
bool fw_owner_update_busy(void);

#ifdef __cplusplus
}
#endif
#endif
