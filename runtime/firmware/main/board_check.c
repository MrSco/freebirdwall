/* The board check; see board_check.h. */
#include "board_check.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_layouts.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_partition.h"
#include "esp_spi_flash.h"
#include "nvs.h"
#include "wall_log.h"

/* PSRAM_CAP is in later IDF tables only: EFUSE_BLK1 bits 131..132 (IDF 5.1
 * esp32s3 esp_efuse_table.csv): 0 none, 1 8 MB, 2 2 MB. */
static const esp_efuse_desc_t PSRAM_CAP_BITS = {EFUSE_BLK1, 131, 2};
static const esp_efuse_desc_t *PSRAM_CAP[] = {&PSRAM_CAP_BITS, NULL};

static FwBoard s_board;

const FwBoard *fw_board(void){ return &s_board; }

/* The board's whole table, in its own order, against the known layouts. */
static bool table_matches(void){
    FwPart parts[FW_LAYOUT_PARTS_MAX];
    size_t n = 0;
    bool fits = true;
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it; it = esp_partition_next(it)) {       /* the end releases the iterator */
        const esp_partition_t *p = esp_partition_get(it);
        if (n == FW_LAYOUT_PARTS_MAX) { fits = false; continue; }
        parts[n++] = (FwPart){p->label, (uint8_t)p->type, (uint8_t)p->subtype, p->address, p->size};
    }
    return fits && fw_layout_match(parts, n) >= 0;
}

/* display_config.model from the vendor app's stored settings (read only). */
static void vendor_model(char *out, size_t cap){
    nvs_handle_t h;
    size_t n = 0;
    char *b;
    out[0] = 0;
    if (nvs_open("usercfg", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, "json", NULL, &n) == ESP_OK && n > 0 && n <= 4096 && (b = malloc(n + 1))) {
        if (nvs_get_blob(h, "json", b, &n) == ESP_OK) {
            const char *m;
            b[n] = 0;
            if ((m = strstr(b, "\"model\"")) != NULL) {     /* "model" : "mini-v1", spaces allowed */
                size_t i = 0;
                m += 7;
                while (*m == ' ' || *m == '\t') ++m;
                if (*m == ':') {
                    ++m;
                    while (*m == ' ' || *m == '\t') ++m;
                    if (*m == '"') {
                        ++m;
                        while (m[i] && m[i] != '"' && i + 1 < cap) { out[i] = m[i]; ++i; }
                    }
                }
                out[i] = 0;
            }
        }
        free(b);
    }
    nvs_close(h);
}

bool fw_board_check(FwBoard *out){
    FwBoard b;
    uint8_t cap = 0;
    memset(&b, 0, sizeof b);
    b.flash_octal = esp_efuse_read_field_bit(ESP_EFUSE_FLASH_TYPE) ? 1 : 0;
    if (esp_efuse_read_field_blob(PSRAM_CAP, &cap, 2) == ESP_OK) b.psram_cap = cap;
    b.flash_mb = (int)(spi_flash_get_chip_size() >> 20);
    b.partitions = table_matches();
    vendor_model(b.model, sizeof b.model);
    if (b.flash_octal) snprintf(b.why, sizeof b.why, "octal flash: GPIO 33-37 are not free");
    else if (b.psram_cap == 1) snprintf(b.why, sizeof b.why, "octal PSRAM: GPIO 33-37 are not free");
    else if (b.flash_mb != 8) snprintf(b.why, sizeof b.why, "flash is %d MB, not 8 MB", b.flash_mb);
    else if (!b.partitions) snprintf(b.why, sizeof b.why, "partition table is not the FlightWall's");
    else if (b.model[0] && strcmp(b.model, "mini-v1")) snprintf(b.why, sizeof b.why, "vendor model is not mini-v1");
    b.ok = !b.why[0];
    fw_state("{\"board_ok\":%s,\"why\":\"%s\",\"flash_octal\":%d,\"psram_cap\":%d,\"flash_mb\":%d,\"partitions\":%s,"
             "\"model\":\"%s\"}", b.ok ? "true" : "false", b.why, b.flash_octal, b.psram_cap, b.flash_mb,
             b.partitions ? "true" : "false", b.model);
    s_board = b;
    if (out) *out = b;
    return b.ok;
}
