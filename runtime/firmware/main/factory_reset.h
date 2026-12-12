#ifndef FLIGHTWALL_FACTORY_RESET_H
#define FLIGHTWALL_FACTORY_RESET_H
/* Wipes the owner's data so the wall can go to a new owner (SETUP.md
 * "Factory reset"). Erased, key by key, never the whole partition:
 *  - fw_owned: every owned setting, sign-in, Sync, airport name, the
 *    FlightAware key and the image flags (the owned namespace, all of it);
 *  - wifi: stock's saved networks ("nets" and the legacy "ssid", "pass",
 *    "open"; the four keys stock's FUN_4202c9ec erases);
 *  - usercfg: the vendor settings copy ("json", "config_hash"; downloaded
 *    again once online);
 *  - the Wi-Fi driver's stored station config (an empty one, written with
 *    storage switched to FLASH for that one call, as the setup save does).
 * Kept: api (the factory feed key), identity (id, certificate, setup
 * password), the firmware slots, bootloader and partition table, and the
 * Wi-Fi log in RTC memory (it never holds names or passwords). Stats live in
 * memory only, so the restart clears them. Never logs values. */
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Erases the above now. Returns the first error (it still tries every
 * step). Call it only right before a restart: what runs in memory keeps the
 * old values until then. */
esp_err_t fw_factory_reset_erase(void);

/* Erases and restarts after delay_ms (so a reply can go out first). Returns
 * ESP_ERR_INVALID_STATE when one is already on its way. */
esp_err_t fw_factory_reset_schedule(unsigned delay_ms);

#ifdef __cplusplus
}
#endif
#endif
