#pragma once
/* The panel library for tests/test_logo_ahead.cpp: a frame in memory. The
 * configuration has the real one's layout (display.cpp checks the offsets). */
#include <cstdint>
#include <cstring>
struct HUB75_I2S_CFG {
    enum shift_driver { SHIFTREG = 0, FM6124, FM6126A };
    enum line_driver { TYPE138 = 0 };
    enum clk_speed { HZ_8M = 8000000 };
    struct i2s_pins { int8_t r1, g1, b1, r2, g2, b2, a, b, c, d, e, lat, oe, clk; };
    uint16_t mx_width, mx_height, chain_length;
    i2s_pins gpio;
    shift_driver driver;
    line_driver line_decoder;
    bool double_buff;
    clk_speed i2sspeed;
    uint8_t latch_blanking;
    bool clkphase;
    uint16_t min_refresh_rate;
    HUB75_I2S_CFG(uint16_t w, uint16_t h, uint16_t n, i2s_pins g, shift_driver d, line_driver l, bool db, clk_speed s,
                  uint8_t lb, bool cp, uint16_t mr, uint8_t)
        : mx_width(w), mx_height(h), chain_length(n), gpio(g), driver(d), line_decoder(l), double_buff(db), i2sspeed(s),
          latch_blanking(lb), clkphase(cp), min_refresh_rate(mr) {}
};
struct MatrixPanel_I2S_DMA {
    uint8_t px[64][128][3];
    explicit MatrixPanel_I2S_DMA(const HUB75_I2S_CFG &){ std::memset(px, 0, sizeof px); }
    bool begin(){ return true; }
    void setBrightness8(uint8_t){}
    void clearScreen(){ std::memset(px, 0, sizeof px); }
    void drawPixelRGB888(int x, int y, uint8_t r, uint8_t g, uint8_t b){
        if (x < 0 || y < 0 || x >= 128 || y >= 64) return;
        px[y][x][0] = r; px[y][x][1] = g; px[y][x][2] = b;
    }
    void fillRect(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b){
        for (int j = y; j < y + h; ++j) for (int i = x; i < x + w; ++i) drawPixelRGB888(i, j, r, g, b);
    }
};
