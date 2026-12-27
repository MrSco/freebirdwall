#ifndef FLIGHTWALL_BOARD_LAYOUTS_H
#define FLIGHTWALL_BOARD_LAYOUTS_H
/* The FlightWall mini's partition tables and the rule that a board has
 * exactly one of them (board_check.c), kept free of SDK types so
 * tests/test_board_layouts.c can check it on the desktop. The installer has
 * the same tables (installer/src/rules.js LAYOUTS). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    const char *label;
    uint8_t type, subtype;      /* as stored in the partition table */
    uint32_t addr, size;
} FwPart;

enum { FW_LAYOUTS = 2, FW_LAYOUT_PARTS_MAX = 6 };

/* Read back from boards. The second has a 4 KiB `factoryprov` partition taken
 * from the start of `spiffs` (the vendor's assets); all else is the same. */
static const struct { size_t count; FwPart parts[FW_LAYOUT_PARTS_MAX]; } FW_LAYOUT[FW_LAYOUTS] = {
    {5, {{"nvs", 1, 0x02, 0x9000, 0x5000},
         {"otadata", 1, 0x00, 0xe000, 0x2000},
         {"app0", 0, 0x10, 0x10000, 0x2c0000},
         {"app1", 0, 0x11, 0x2d0000, 0x2c0000},
         {"spiffs", 1, 0x82, 0x590000, 0x270000}}},
    {6, {{"nvs", 1, 0x02, 0x9000, 0x5000},
         {"otadata", 1, 0x00, 0xe000, 0x2000},
         {"app0", 0, 0x10, 0x10000, 0x2c0000},
         {"app1", 0, 0x11, 0x2d0000, 0x2c0000},
         {"factoryprov", 1, 0x40, 0x590000, 0x1000},
         {"spiffs", 1, 0x82, 0x591000, 0x26f000}}},
};

static inline bool fw_part_equal(const FwPart *a, const FwPart *b){
    return !strcmp(a->label, b->label) && a->type == b->type && a->subtype == b->subtype &&
           a->addr == b->addr && a->size == b->size;
}

/* The layout the board's whole table is, or -1: same partitions, same order,
 * nothing missing and nothing extra. */
static inline int fw_layout_match(const FwPart *parts, size_t count){
    for (int l = 0; l < FW_LAYOUTS; ++l) {
        size_t i = 0;
        if (count != FW_LAYOUT[l].count) continue;
        while (i < count && fw_part_equal(&parts[i], &FW_LAYOUT[l].parts[i])) ++i;
        if (i == count) return l;
    }
    return -1;
}

#endif
