#ifndef FLIGHTWALL_WEB_UPDATE_H
#define FLIGHTWALL_WEB_UPDATE_H
/* Firmware updates from the website (UPDATES.md "Updates from the website").
 *
 * The wall reads https://mrsco.github.io/freebirdwall/firmware/latest.json:
 * one image, its size, SHA-256, where its key goes and when it was built,
 * signed with the project's update key (ECDSA P-256; the public half is
 * update_key.h). It offers the image only when the signature verifies and
 * the image was built after the running one. Installing downloads it in
 * 128 KiB ranges, puts this wall's own key into its descriptor as it streams
 * (shared/owner_pack.c, the same bytes the desk's packager makes), writes it
 * into the slot not running (owner_update.h), and only selects it when the
 * received bytes match the signed SHA-256 and the written image reads back
 * right; then the wall restarts. The new image keeps itself once it has run
 * a minute online with the panel up; otherwise the bootloader rolls back.
 *
 * When: a check 3 minutes after the wall is online, then every 6 hours, and
 * when the dashboard asks. Installs when the dashboard asks, or by itself
 * when owned_config.auto_update is on (the default). Runs on the feed task
 * (its TLS context and the shared block). Logs versions and stages only. */
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Feed task, once per pass while online. Returns true when it made a
 * request (the feed then starts its pass again). */
bool fw_web_update_step(void);

/* The dashboard: check now / install what the last check found. Return
 * false when that cannot start (nothing newer to install, already busy). */
bool fw_web_update_check(void);
bool fw_web_update_install(void);

typedef struct {
    const char *state;        /* idle, checking, downloading, installing, failed */
    const char *error;        /* plain words, "" when none */
    char running[33], running_built[20];
    char available[33], available_built[20];   /* "" before a check found one */
    bool newer;               /* available is newer than running */
    bool keyed;               /* this image carries its key (needed to install) */
    uint32_t checked;         /* unix seconds of the last check, 0 never */
    uint32_t done, total;     /* bytes while downloading */
} FwWebUpdateStatus;

void fw_web_update_status(FwWebUpdateStatus *out);

#ifdef __cplusplus
}
#endif
#endif
