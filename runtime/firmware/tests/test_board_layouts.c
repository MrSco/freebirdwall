/* The board check's partition-table rule (main/board_layouts.h). */
#include <stdio.h>
#include "board_layouts.h"

static int checks, failed;
#define CHECK(c) do { ++checks; if (!(c)) { ++failed; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

int main(void){
    for (int l = 0; l < FW_LAYOUTS; ++l) {
        FwPart t[FW_LAYOUT_PARTS_MAX + 1];
        const size_t n = FW_LAYOUT[l].count;
        memset(t, 0, sizeof t);
        memcpy(t, FW_LAYOUT[l].parts, n * sizeof t[0]);
        CHECK(fw_layout_match(t, n) == l);
        /* the partitions leave no gap from app0 to the end of the 8 MB flash */
        for (size_t i = 3; i < n; ++i) CHECK(t[i].addr == t[i - 1].addr + t[i - 1].size);
        CHECK(t[n - 1].addr + t[n - 1].size == 0x800000);
        /* any one field off, in any partition */
        for (size_t i = 0; i < n; ++i) {
            const FwPart good = t[i];
            t[i].label = "other"; CHECK(fw_layout_match(t, n) == -1); t[i] = good;
            t[i].type ^= 1;       CHECK(fw_layout_match(t, n) == -1); t[i] = good;
            t[i].subtype ^= 4;    CHECK(fw_layout_match(t, n) == -1); t[i] = good;
            t[i].addr += 0x1000;  CHECK(fw_layout_match(t, n) == -1); t[i] = good;
            t[i].size -= 0x1000;  CHECK(fw_layout_match(t, n) == -1); t[i] = good;
        }
        /* one missing, one more */
        CHECK(fw_layout_match(t, n - 1) == -1);
        t[n] = (FwPart){"extra", 1, 0x40, 0x7ff000, 0x1000};
        CHECK(fw_layout_match(t, n + 1) == -1);
    }
    /* a mix of the two: factoryprov, with spiffs where the first layout has it */
    {
        FwPart t[6];
        memcpy(t, FW_LAYOUT[1].parts, sizeof t);
        t[5] = FW_LAYOUT[0].parts[4];
        CHECK(fw_layout_match(t, 6) == -1);
    }
    CHECK(fw_layout_match(NULL, 0) == -1);
    printf("%s: %d layout checks\n", failed ? "FAIL" : "PASS", checks);
    return failed != 0;
}
