#include "lcd_display.h"
#include "board_config.h"
#include "han_font.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

static const char *TAG = "LCD";

#define LCD_HOST              SPI2_HOST
#define LCD_PIXEL_CLOCK_HZ    (40 * 1000 * 1000)

#define RGB565(r, g, b)  ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))

#define COL_BG        RGB565(10, 14, 26)
#define COL_HEADER    RGB565(18, 28, 48)
#define COL_CARD      RGB565(22, 34, 58)
#define COL_PANEL     RGB565(18, 26, 44)
#define COL_TEXT      RGB565(232, 236, 244)
#define COL_MUTED     RGB565(118, 130, 156)
#define COL_BORDER    RGB565(52, 72, 108)
#define COL_ACCENT    RGB565(48, 148, 255)
#define COL_ACCENT_2  RGB565(72, 210, 170)
#define COL_WARN      RGB565(245, 176, 56)
#define COL_OK        RGB565(56, 210, 120)
#define COL_RED       RGB565(230, 72, 72)
#define COL_BAR_BG    RGB565(34, 44, 68)
#define COL_BAR_FILL  RGB565(56, 180, 255)

/* legacy aliases */
#define COL_ON        COL_OK
#define COL_OFF       COL_MUTED

/* 测试用纯色（RGB565 标准值） */
#define COL_PURE_WHITE  0xFFFF
#define COL_PURE_YELLOW 0xFFE0
#define COL_PURE_GREEN  0x07E0
#define COL_PURE_RED    0xF800

#define UI_PAD            6
#define UI_HEADER_H       26
#define UI_FOOTER_H       14
#define UI_CARD_H         50
#define UI_CARD_GAP       6
#define UI_PANEL_H        66
#if BOARD_LCD_H_RES > BOARD_LCD_V_RES
#define UI_CARD_W         (((BOARD_LCD_H_RES - UI_PAD * 2) - UI_CARD_GAP * 2) / 3)
#define UI_CONTENT_W      (BOARD_LCD_H_RES - UI_PAD * 2)
#else
#define UI_CARD_W         (((BOARD_LCD_H_RES - UI_PAD * 2) - UI_CARD_GAP * 2) / 3)
#define UI_CONTENT_W      (BOARD_LCD_H_RES - UI_PAD * 2)
#endif

static esp_lcd_panel_handle_t s_panel;
static uint16_t *s_fb;
static SemaphoreHandle_t s_fb_lock;
static lcd_reasonix_stats_t s_reasonix = {0};
static volatile bool s_dirty = true;
static char s_last_ip[16] = "0.0.0.0";
static char s_display_ip[16] = "0.0.0.0";
static bool s_wifi_connected = false;

/* 8x8 font, ASCII 32..127 */
static const uint8_t s_font8x8[96][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00},
    {0x36,0x36,0x00,0x00,0x00,0x00,0x00,0x00},
    {0x36,0x36,0x7F,0x36,0x7F,0x36,0x36,0x00},
    {0x0C,0x3E,0x03,0x1E,0x30,0x1F,0x0C,0x00},
    {0x00,0x63,0x33,0x18,0x0C,0x66,0x63,0x00},
    {0x1C,0x36,0x1C,0x6E,0x3B,0x33,0x6E,0x00},
    {0x06,0x06,0x03,0x00,0x00,0x00,0x00,0x00},
    {0x18,0x0C,0x06,0x06,0x06,0x0C,0x18,0x00},
    {0x06,0x0C,0x18,0x18,0x18,0x0C,0x06,0x00},
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00},
    {0x00,0x0C,0x0C,0x3F,0x0C,0x0C,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x06,0x00},
    {0x00,0x00,0x00,0x3F,0x00,0x00,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C,0x00},
    {0x60,0x30,0x18,0x0C,0x06,0x03,0x01,0x00},
    {0x3E,0x63,0x73,0x7B,0x6F,0x67,0x3E,0x00},
    {0x0C,0x0E,0x0C,0x0C,0x0C,0x0C,0x3F,0x00},
    {0x1E,0x33,0x30,0x1C,0x06,0x33,0x3F,0x00},
    {0x1E,0x33,0x30,0x1C,0x30,0x33,0x1E,0x00},
    {0x38,0x3C,0x36,0x33,0x7F,0x30,0x78,0x00},
    {0x3F,0x03,0x1F,0x30,0x30,0x33,0x1E,0x00},
    {0x1C,0x06,0x03,0x1F,0x33,0x33,0x1E,0x00},
    {0x3F,0x33,0x30,0x18,0x0C,0x0C,0x0C,0x00},
    {0x1E,0x33,0x33,0x1E,0x33,0x33,0x1E,0x00},
    {0x1E,0x33,0x33,0x3E,0x30,0x18,0x0E,0x00},
    {0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x00},
    {0x00,0x0C,0x0C,0x00,0x00,0x0C,0x06,0x00},
    {0x18,0x0C,0x06,0x03,0x06,0x0C,0x18,0x00},
    {0x00,0x00,0x3F,0x00,0x00,0x3F,0x00,0x00},
    {0x06,0x0C,0x18,0x30,0x18,0x0C,0x06,0x00},
    {0x1E,0x33,0x30,0x18,0x0C,0x00,0x0C,0x00},
    {0x3E,0x63,0x7B,0x7B,0x7B,0x03,0x1E,0x00},
    {0x0C,0x1E,0x33,0x33,0x3F,0x33,0x33,0x00},
    {0x3F,0x66,0x66,0x3E,0x66,0x66,0x3F,0x00},
    {0x3C,0x66,0x03,0x03,0x03,0x66,0x3C,0x00},
    {0x1F,0x36,0x66,0x66,0x66,0x36,0x1F,0x00},
    {0x7F,0x06,0x06,0x3E,0x06,0x06,0x7F,0x00},
    {0x7F,0x06,0x06,0x3E,0x06,0x06,0x06,0x00},
    {0x3C,0x66,0x03,0x03,0x73,0x66,0x7C,0x00},
    {0x33,0x33,0x33,0x3F,0x33,0x33,0x33,0x00},
    {0x1E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00},
    {0x78,0x30,0x30,0x30,0x33,0x33,0x1E,0x00},
    {0x67,0x66,0x36,0x1E,0x36,0x66,0x67,0x00},
    {0x06,0x06,0x06,0x06,0x06,0x06,0x7F,0x00},
    {0x63,0x77,0x7F,0x6B,0x63,0x63,0x63,0x00},
    {0x63,0x67,0x6F,0x7B,0x73,0x63,0x63,0x00},
    {0x1C,0x36,0x63,0x63,0x63,0x36,0x1C,0x00},
    {0x3F,0x66,0x66,0x3E,0x06,0x06,0x06,0x00},
    {0x1E,0x33,0x33,0x33,0x3B,0x1E,0x38,0x00},
    {0x3F,0x66,0x66,0x3E,0x36,0x66,0x67,0x00},
    {0x1E,0x33,0x07,0x0E,0x38,0x33,0x1E,0x00},
    {0x3F,0x2D,0x0C,0x0C,0x0C,0x0C,0x1E,0x00},
    {0x33,0x33,0x33,0x33,0x33,0x33,0x3F,0x00},
    {0x33,0x33,0x33,0x33,0x33,0x1E,0x0C,0x00},
    {0x63,0x63,0x63,0x6B,0x7F,0x77,0x63,0x00},
    {0x63,0x63,0x36,0x1C,0x1C,0x36,0x63,0x00},
    {0x33,0x33,0x33,0x1E,0x0C,0x0C,0x1E,0x00},
    {0x7F,0x63,0x31,0x18,0x4C,0x66,0x7F,0x00},
    {0x3C,0x0C,0x0C,0x07,0x0C,0x0C,0x3C,0x00},
    {0x01,0x03,0x06,0x0C,0x18,0x30,0x60,0x00},
    {0x1E,0x0C,0x0C,0x70,0x0C,0x0C,0x1E,0x00},
    {0x08,0x1C,0x36,0x63,0x00,0x00,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF},
    {0x0C,0x0C,0x18,0x00,0x00,0x00,0x00,0x00},
    {0x00,0x00,0x1E,0x30,0x3E,0x33,0x6E,0x00},
    {0x07,0x06,0x06,0x3E,0x66,0x66,0x3B,0x00},
    {0x00,0x00,0x1E,0x33,0x03,0x33,0x1E,0x00},
    {0x38,0x30,0x30,0x3E,0x33,0x33,0x6E,0x00},
    {0x00,0x00,0x1E,0x33,0x3F,0x03,0x1E,0x00},
    {0x1C,0x36,0x06,0x0F,0x06,0x06,0x0F,0x00},
    {0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x1F},
    {0x07,0x06,0x36,0x6E,0x66,0x66,0x67,0x00},
    {0x0C,0x00,0x0E,0x0C,0x0C,0x0C,0x1E,0x00},
    {0x30,0x00,0x30,0x30,0x30,0x33,0x33,0x1E},
    {0x07,0x06,0x66,0x36,0x1E,0x36,0x67,0x00},
    {0x0E,0x0C,0x0C,0x0C,0x0C,0x0C,0x1E,0x00},
    {0x00,0x00,0x33,0x7F,0x7F,0x6B,0x63,0x00},
    {0x00,0x00,0x1F,0x33,0x33,0x33,0x33,0x00},
    {0x00,0x00,0x1E,0x33,0x33,0x33,0x1E,0x00},
    {0x00,0x00,0x3B,0x66,0x66,0x3E,0x06,0x0F},
    {0x00,0x00,0x6E,0x33,0x33,0x3E,0x30,0x78},
    {0x00,0x00,0x3B,0x6E,0x66,0x06,0x0F,0x00},
    {0x00,0x00,0x3E,0x03,0x1E,0x30,0x1F,0x00},
    {0x08,0x0C,0x3E,0x0C,0x0C,0x2C,0x18,0x00},
    {0x00,0x00,0x33,0x33,0x33,0x33,0x6E,0x00},
    {0x00,0x00,0x33,0x33,0x33,0x1E,0x0C,0x00},
    {0x00,0x00,0x63,0x6B,0x7F,0x7F,0x36,0x00},
    {0x00,0x00,0x63,0x36,0x1C,0x36,0x63,0x00},
    {0x00,0x00,0x33,0x33,0x33,0x3E,0x30,0x1F},
    {0x00,0x00,0x3F,0x19,0x0C,0x26,0x3F,0x00},
    {0x38,0x0C,0x0C,0x07,0x0C,0x0C,0x38,0x00},
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00},
    {0x07,0x0C,0x0C,0x38,0x0C,0x0C,0x07,0x00},
    {0x6E,0x3B,0x00,0x00,0x00,0x00,0x00,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
};

static void lcd_backlight_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));

    ledc_channel_config_t channel = {
        .gpio_num = BOARD_LCD_GPIO_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = (1023 * BOARD_LCD_BACKLIGHT_PCT) / 100,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel));
}

static void lcd_fill_rect_fb(int x, int y, int w, int h, uint16_t color)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > BOARD_LCD_H_RES) w = BOARD_LCD_H_RES - x;
    if (y + h > BOARD_LCD_V_RES) h = BOARD_LCD_V_RES - y;
    if (w <= 0 || h <= 0) return;

    for (int row = 0; row < h; row++) {
        uint16_t *line = &s_fb[(y + row) * BOARD_LCD_H_RES + x];
        for (int col = 0; col < w; col++) {
            line[col] = color;
        }
    }
}

/* Fullwidth yuan sign */
/* ¥ 字模（8x8，bit0=最左列）
 * Row0: 0x63 = .██...██   两头展开
 * Row1: 0x22 = .█....█.
 * Row2: 0x14 = ..█..█..
 * Row3: 0x08 = ...█....   V形汇聚
 * Row4: 0x3E = .█████..   第一横
 * Row5: 0x08 = ...█....
 * Row6: 0x3E = .█████..   第二横
 * Row7: 0x08 = ...█....   竖
 */
static const uint8_t s_glyph_yuan[8] = {
    0x63, 0x22, 0x14, 0x08, 0x3E, 0x08, 0x3E, 0x08,
};

#define LCD_GLYPH_W(scale)  ((8 * (scale)) + (scale))

static bool lcd_is_yuan_full(const unsigned char *p)
{
    return p[0] == 0xEF && p[1] == 0xBF && p[2] == 0xA5;
}

static bool lcd_is_yuan_half(const unsigned char *p)
{
    return p[0] == 0xC2 && p[1] == 0xA5;
}

static void lcd_draw_glyph8x8(int x, int y, const uint8_t *glyph, uint16_t color, uint16_t bg, int scale)
{
    for (int row = 0; row < 8; row++) {
        for (int col = 0; col < 8; col++) {
            uint16_t px = (glyph[row] & (1 << col)) ? color : bg;
            lcd_fill_rect_fb(x + col * scale, y + row * scale, scale, scale, px);
        }
    }
}

static const han_glyph_t *lcd_han_find(uint32_t cp)
{
    int lo = 0, hi = HAN_GLYPH_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (s_han_glyphs[mid].cp == cp) return &s_han_glyphs[mid];
        if (s_han_glyphs[mid].cp < cp)  lo = mid + 1;
        else                             hi = mid - 1;
    }
    return NULL;
}

static void lcd_draw_han_glyph(int x, int y, const uint8_t *data, uint16_t color, uint16_t bg)
{
    for (int row = 0; row < HAN_GLYPH_H; row++) {
        uint8_t lo = data[row * 2];
        uint8_t hi = data[row * 2 + 1];
        for (int col = 0; col < 8; col++) {
            uint16_t px = (lo & (1 << col)) ? color : bg;
            lcd_fill_rect_fb(x + col, y + row, 1, 1, px);
        }
        for (int col = 0; col < 8; col++) {
            uint16_t px = (hi & (1 << col)) ? color : bg;
            lcd_fill_rect_fb(x + 8 + col, y + row, 1, 1, px);
        }
    }
}

static void lcd_swap_rgb565_buf(uint16_t *buf, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        uint16_t c = buf[i];
        buf[i] = (c >> 8) | (c << 8);
    }
}

static void lcd_draw_char(int x, int y, char c, uint16_t color, uint16_t bg, int scale)
{
    if (c < 32 || c > 127) c = '?';
    const uint8_t *glyph = s_font8x8[c - 32];
    for (int row = 0; row < 8; row++) {
        for (int col = 0; col < 8; col++) {
            /* Current panel rotation mirrors glyphs horizontally; pre-mirror text only. */
            uint16_t px = (glyph[row] & (1 << col)) ? color : bg;
            lcd_fill_rect_fb(x + col * scale, y + row * scale, scale, scale, px);
        }
    }
}

static void lcd_draw_text(int x, int y, const char *text, uint16_t color, uint16_t bg, int scale)
{
    int cx = x;
    const unsigned char *p = (const unsigned char *)text;

    while (*p) {
        if (lcd_is_yuan_full(p)) {
            lcd_draw_glyph8x8(cx, y, s_glyph_yuan, color, bg, scale);
            p += 3;
            cx += LCD_GLYPH_W(scale);
        } else if (lcd_is_yuan_half(p)) {
            lcd_draw_glyph8x8(cx, y, s_glyph_yuan, color, bg, scale);
            p += 2;
            cx += LCD_GLYPH_W(scale);
        } else if (*p < 0x80) {
            lcd_draw_char(cx, y, (char)*p, color, bg, scale);
            p++;
            cx += LCD_GLYPH_W(scale);
        } else if ((*p & 0xE0) == 0xC0) {
            /* 2字节 UTF-8 */
            p += 2;
        } else if ((*p & 0xF0) == 0xE0) {
            /* 3字节 UTF-8 — 查汉字表 */
            uint32_t cp = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            const han_glyph_t *g = lcd_han_find(cp);
            if (g) {
                /* 汉字固定 16×16；垂直居中对齐到 scale=2 行高 */
                int gy = y + (8 * scale - HAN_GLYPH_H) / 2;
                lcd_fill_rect_fb(cx, y, HAN_GLYPH_ADV, 8 * scale, bg);
                lcd_draw_han_glyph(cx, gy < y ? y : gy, g->data, color, bg);
                cx += HAN_GLYPH_ADV;
            } else {
                /* 未收录：画小方块占位 */
                lcd_fill_rect_fb(cx + 2, y + 2, 8 * scale - 4, 8 * scale - 4, color);
                cx += HAN_GLYPH_ADV;
            }
            p += 3;
        } else if ((*p & 0xF8) == 0xF0) {
            p += 4;
        } else {
            p++;
        }
    }
}

static int lcd_text_width(const char *text, int scale)
{
    int width = 0;
    const unsigned char *p = (const unsigned char *)text;

    while (*p) {
        if (lcd_is_yuan_full(p)) {
            width += LCD_GLYPH_W(scale);
            p += 3;
        } else if (lcd_is_yuan_half(p)) {
            width += LCD_GLYPH_W(scale);
            p += 2;
        } else if (*p < 0x80) {
            width += LCD_GLYPH_W(scale);
            p++;
        } else if ((*p & 0xE0) == 0xC0) {
            p += 2;
        } else if ((*p & 0xF0) == 0xE0) {
            /* 3字节 UTF-8 汉字宽度 */
            uint32_t cp = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            (void)cp;
            width += HAN_GLYPH_ADV;
            p += 3;
        } else if ((*p & 0xF8) == 0xF0) {
            p += 4;
        } else {
            p++;
        }
    }
    return width;
}

static int lcd_pick_text_scale(const char *text, int max_w, int preferred, int min_scale)
{
    for (int scale = preferred; scale >= min_scale; scale--) {
        if (lcd_text_width(text, scale) <= max_w) {
            return scale;
        }
    }
    return min_scale;
}

static void lcd_draw_text_right(int right_x, int y, const char *text, uint16_t color, uint16_t bg, int scale)
{
    int x = right_x - lcd_text_width(text, scale);
    if (x < UI_PAD) {
        x = UI_PAD;
    }
    lcd_draw_text(x, y, text, color, bg, scale);
}

static void lcd_draw_border_rect(int x, int y, int w, int h, uint16_t fill, uint16_t border)
{
    lcd_fill_rect_fb(x, y, w, h, fill);
    lcd_fill_rect_fb(x, y, w, 1, border);
    lcd_fill_rect_fb(x, y + h - 1, w, 1, border);
    lcd_fill_rect_fb(x, y, 1, h, border);
    lcd_fill_rect_fb(x + w - 1, y, 1, h, border);
}

static void lcd_draw_progress_bar(int x, int y, int w, int h, float pct, uint16_t fill, uint16_t bg)
{
    if (pct < 0.0f) {
        pct = 0.0f;
    }
    if (pct > 1.0f) {
        pct = 1.0f;
    }
    lcd_fill_rect_fb(x, y, w, h, bg);
    int fw = (int)(w * pct + 0.5f);
    if (fw > 0) {
        lcd_fill_rect_fb(x, y, fw, h, fill);
    }
}

static void lcd_fmt_tokens(char *buf, size_t len, uint32_t value, bool has_value)
{
    if (!has_value) {
        snprintf(buf, len, "--");
        return;
    }
    if (value >= 10000000) {
        snprintf(buf, len, "%.1fM", value / 1000000.0f);
    } else if (value >= 10000) {
        snprintf(buf, len, "%.1fK", value / 1000.0f);
    } else {
        snprintf(buf, len, "%lu", (unsigned long)value);
    }
}

static void lcd_fmt_money_card(char *buf, size_t len, double amount, const char *currency, bool has_value)
{
    if (!has_value) {
        snprintf(buf, len, "--");
        return;
    }
    /* 卡片宽98px，scale=2每字符18px，可用92px → 最多5字符，格式锁定≤5字符 */
    if (!currency || currency[0] == '\0' || strcmp(currency, "USD") == 0) {
        if (amount >= 10000.0)      snprintf(buf, len, "$%.0fK", amount / 1000.0); /* $12K  */
        else if (amount >= 1000.0)  snprintf(buf, len, "$%.1fK", amount / 1000.0); /* $1.2K */
        else if (amount >= 100.0)   snprintf(buf, len, "$%.0f",  amount);           /* $123  */
        else if (amount >= 10.0)    snprintf(buf, len, "$%.1f",  amount);           /* $12.3 */
        else                        snprintf(buf, len, "$%.2f",  amount);           /* $1.23 */
        return;
    }
    if (strcmp(currency, "CNY") == 0) {
        if (amount >= 10000.0)      snprintf(buf, len, "\xEF\xBF\xA5%.0fK", amount / 1000.0);
        else if (amount >= 1000.0)  snprintf(buf, len, "\xEF\xBF\xA5%.1fK", amount / 1000.0);
        else if (amount >= 100.0)   snprintf(buf, len, "\xEF\xBF\xA5%.0f",  amount);
        else if (amount >= 10.0)    snprintf(buf, len, "\xEF\xBF\xA5%.1f",  amount);
        else                        snprintf(buf, len, "\xEF\xBF\xA5%.2f",  amount);
        return;
    }
    snprintf(buf, len, "%.2f", amount);
}

static void lcd_copy_model_title(char *dst, size_t len, const char *model)
{
    if (!model || !model[0]) {
        snprintf(dst, len, "no model");
        return;
    }
    strncpy(dst, model, len - 1);
    dst[len - 1] = '\0';
    if (strlen(dst) > 22) {
        dst[19] = '.';
        dst[20] = '.';
        dst[21] = '.';
        dst[22] = '\0';
    }
}

static bool lcd_reasonix_fresh(void)
{
    if (!s_reasonix.valid || s_reasonix.updated_ms <= 0) {
        return false;
    }
    int64_t now_ms = (int64_t)(esp_timer_get_time() / 1000);
    return (now_ms - s_reasonix.updated_ms) < (10 * 60 * 1000);
}

static void lcd_draw_header(const char *model_title)
{
    uint16_t dot_color = s_wifi_connected ? COL_OK : COL_WARN;

    lcd_fill_rect_fb(0, 0, BOARD_LCD_H_RES, UI_HEADER_H, COL_HEADER);
    lcd_fill_rect_fb(0, UI_HEADER_H - 1, BOARD_LCD_H_RES, 1, COL_BORDER);
    lcd_fill_rect_fb(UI_PAD, 10, 6, 6, dot_color);
    lcd_draw_text(UI_PAD + 10, 8, "REASONIX", COL_TEXT, COL_HEADER, 1);
    lcd_draw_text_right(BOARD_LCD_H_RES - UI_PAD, 9, model_title, COL_ACCENT, COL_HEADER, 1);
}

static void lcd_draw_footer(const char *ip)
{
    char line[40];
    int y = BOARD_LCD_V_RES - UI_FOOTER_H + 1;

    lcd_fill_rect_fb(0, y - 2, BOARD_LCD_H_RES, 1, COL_BORDER);
    snprintf(line, sizeof(line), "%s", ip);
    lcd_draw_text(UI_PAD, y, line, COL_MUTED, COL_BG, 1);

    if (lcd_reasonix_fresh()) {
        lcd_draw_text_right(BOARD_LCD_H_RES - UI_PAD, y, "已连接", COL_OK, COL_BG, 1);
    } else if (s_wifi_connected) {
        lcd_draw_text_right(BOARD_LCD_H_RES - UI_PAD, y, "同步", COL_WARN, COL_BG, 1);
    } else {
        lcd_draw_text_right(BOARD_LCD_H_RES - UI_PAD, y, "未连", COL_WARN, COL_BG, 1);
    }
}

static void lcd_draw_metric_card(int x, int y, int w, int h,
                                 const char *label, const char *value, uint16_t value_color)
{
    /* scale=2 → 每字 18px，卡片内92px可放5字符，金额格式已保证≤5字符 */
    const int scale = 2;
    const int value_h = 8 * scale;         /* 16px */
    const int value_y = y + h - value_h - 5; /* 靠底对齐，留5px边距 */

    lcd_draw_border_rect(x, y, w, h, COL_CARD, COL_BORDER);
    lcd_draw_text(x + 6, y + 5, label, COL_MUTED, COL_CARD, 1);
    lcd_draw_text_right(x + w - 5, value_y, value, value_color, COL_CARD, scale);
}

static void lcd_flush_region(int x, int y, int w, int h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > BOARD_LCD_H_RES) w = BOARD_LCD_H_RES - x;
    if (y + h > BOARD_LCD_V_RES) h = BOARD_LCD_V_RES - y;
    if (w <= 0 || h <= 0) return;

    static uint16_t *line_buf;
    if (!line_buf) {
        line_buf = heap_caps_malloc(BOARD_LCD_H_RES * sizeof(uint16_t), MALLOC_CAP_DMA);
    }
    if (!line_buf) return;

    for (int row = 0; row < h; row++) {
        uint16_t *src = &s_fb[(y + row) * BOARD_LCD_H_RES + x];
        memcpy(line_buf, src, (size_t)w * sizeof(uint16_t));
        lcd_swap_rgb565_buf(line_buf, (size_t)w);
        esp_lcd_panel_draw_bitmap(s_panel, x, y + row, x + w, y + row + 1, line_buf);
    }
}

static void lcd_flush_full(void)
{
    const size_t px_count = (size_t)BOARD_LCD_H_RES * BOARD_LCD_V_RES;
    static uint16_t *dma_buf;
    if (!dma_buf) {
        dma_buf = heap_caps_malloc(px_count * sizeof(uint16_t), MALLOC_CAP_DMA);
    }
    if (!dma_buf) return;

    memcpy(dma_buf, s_fb, px_count * sizeof(uint16_t));
    lcd_swap_rgb565_buf(dma_buf, px_count);
    esp_lcd_panel_draw_bitmap(s_panel, 0, 0, BOARD_LCD_H_RES, BOARD_LCD_V_RES, dma_buf);
}

static const char *lcd_read_ip(char *buf, size_t len)
{
    if (s_display_ip[0] != '\0' && strcmp(s_display_ip, "0.0.0.0") != 0) {
        strncpy(buf, s_display_ip, len - 1);
        buf[len - 1] = '\0';
        return buf;
    }

    strncpy(buf, "0.0.0.0", len);
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!netif) {
        netif = esp_netif_get_default_netif();
    }
    if (netif) {
        esp_netif_ip_info_t info;
        if (esp_netif_get_ip_info(netif, &info) == ESP_OK && info.ip.addr != 0) {
            snprintf(buf, len, IPSTR, IP2STR(&info.ip));
        }
    }
    return buf;
}

static void lcd_render_zheng_test(void)
{
    const int stroke = 8;
    const int cx = BOARD_LCD_H_RES / 2;
    const int cy = BOARD_LCD_V_RES / 2;
    const int edge = 6;

    lcd_fill_rect_fb(0, 0, BOARD_LCD_H_RES, BOARD_LCD_V_RES, COL_BG);

    /* 四边色条：白上 黄下 绿左 红右(USB) */
    lcd_fill_rect_fb(0, 0, BOARD_LCD_H_RES, edge, COL_PURE_WHITE);
    lcd_fill_rect_fb(0, BOARD_LCD_V_RES - edge, BOARD_LCD_H_RES, edge, COL_PURE_YELLOW);
    lcd_fill_rect_fb(0, 0, edge, BOARD_LCD_V_RES, COL_PURE_GREEN);
    lcd_fill_rect_fb(BOARD_LCD_H_RES - edge, 0, edge, BOARD_LCD_V_RES, COL_PURE_RED);

    /* Large "R" from the fixed ASCII table. */
    lcd_draw_text(cx - 36, cy - 36, "R", COL_PURE_WHITE, COL_BG, 8);

    /* Corner markers keep the screen edges unambiguous. */
    lcd_fill_rect_fb(18, 18, 14, 14, COL_HEADER);
    lcd_fill_rect_fb(BOARD_LCD_H_RES - 34, BOARD_LCD_V_RES - 34, 14, 14, COL_PURE_WHITE);

    lcd_flush_full();
}

static void lcd_render_dashboard(bool has_stats)
{
    char line[48];
    char money[20];
    char tok_in[16];
    char tok_out[16];
    char model_title[24];
    char ip[16];
    const int cards_y = UI_HEADER_H + 4;
    const int panel_y = cards_y + UI_CARD_H + 6;
    const int card_x0 = UI_PAD;
    const int card_x1 = card_x0 + UI_CARD_W + UI_CARD_GAP;
    const int card_x2 = card_x1 + UI_CARD_W + UI_CARD_GAP;
    bool has_balance = has_stats && s_reasonix.balance >= 0.0;

    lcd_read_ip(ip, sizeof(ip));
    strncpy(s_last_ip, ip, sizeof(s_last_ip) - 1);
    lcd_copy_model_title(model_title, sizeof(model_title),
                         has_stats ? s_reasonix.model : "usage monitor");

    lcd_fill_rect_fb(0, 0, BOARD_LCD_H_RES, BOARD_LCD_V_RES, COL_BG);
    lcd_draw_header(model_title);

    lcd_fmt_money_card(money, sizeof(money), s_reasonix.balance, s_reasonix.balance_currency, has_balance);
    lcd_draw_metric_card(card_x0, cards_y, UI_CARD_W, UI_CARD_H, "余额", money, COL_ACCENT_2);

    lcd_fmt_money_card(money, sizeof(money), s_reasonix.session_cost, s_reasonix.cost_currency, has_stats);
    lcd_draw_metric_card(card_x1, cards_y, UI_CARD_W, UI_CARD_H, "会话", money, COL_ACCENT);

    lcd_fmt_money_card(money, sizeof(money), s_reasonix.today_cost, s_reasonix.cost_currency, has_stats);
    lcd_draw_metric_card(card_x2, cards_y, UI_CARD_W, UI_CARD_H, "今日", money, COL_TEXT);

    lcd_draw_border_rect(UI_PAD, panel_y, UI_CONTENT_W, UI_PANEL_H, COL_PANEL, COL_BORDER);

    if (has_stats) {
        lcd_fmt_tokens(tok_in, sizeof(tok_in), s_reasonix.prompt_tokens, true);
        lcd_fmt_tokens(tok_out, sizeof(tok_out), s_reasonix.completion_tokens, true);
        snprintf(line, sizeof(line), "输入 %s", tok_in);
        lcd_draw_text(UI_PAD + 8, panel_y + 8, line, COL_MUTED, COL_PANEL, 1);
        snprintf(line, sizeof(line), "输出 %s", tok_out);
        lcd_draw_text(UI_PAD + 112, panel_y + 8, line, COL_MUTED, COL_PANEL, 1);

        if (s_reasonix.cache_hit_pct >= 0.0f) {
            int cache_pct = (int)(s_reasonix.cache_hit_pct * 100.0f + 0.5f);
            snprintf(line, sizeof(line), "缓存 %d%%", cache_pct);
            lcd_draw_text(UI_PAD + 8, panel_y + 30, line, COL_MUTED, COL_PANEL, 1);
            lcd_draw_progress_bar(UI_PAD + 96, panel_y + 32, UI_CONTENT_W - 104, 8,
                                  s_reasonix.cache_hit_pct, COL_BAR_FILL, COL_BAR_BG);
        } else {
            lcd_draw_text(UI_PAD + 8, panel_y + 30, "缓存 --", COL_MUTED, COL_PANEL, 1);
        }
    } else {
        lcd_draw_text(UI_PAD + 8, panel_y + 14, "等待同步", COL_WARN, COL_PANEL, 1);
        lcd_draw_text(UI_PAD + 8, panel_y + 32, "reasonix_sync.py", COL_MUTED, COL_PANEL, 1);
        lcd_draw_text(UI_PAD + 8, panel_y + 48, "POST /api/usage", COL_MUTED, COL_PANEL, 1);
    }

    lcd_draw_footer(ip);
    lcd_flush_full();
}

static void lcd_render_reasonix(void)
{
    lcd_render_dashboard(true);
}

static void lcd_render_idle(void)
{
    lcd_render_dashboard(false);
}

static void lcd_render_full(void)
{
#if BOARD_LCD_TEST_ZHENG
    xSemaphoreTake(s_fb_lock, portMAX_DELAY);
    lcd_render_zheng_test();
    xSemaphoreGive(s_fb_lock);
    return;
#endif

    xSemaphoreTake(s_fb_lock, portMAX_DELAY);

    if (lcd_reasonix_fresh()) {
        lcd_render_reasonix();
    } else {
        lcd_render_idle();
    }

    xSemaphoreGive(s_fb_lock);
}

static void lcd_task(void *arg)
{
    (void)arg;
    TickType_t last_ip_check = 0;

    while (1) {
        bool need_full = false;
        if (s_dirty) {
            s_dirty = false;
            need_full = true;
        }

        TickType_t now = xTaskGetTickCount();
        if (now - last_ip_check >= pdMS_TO_TICKS(3000)) {
            last_ip_check = now;
            char ip[16];
            lcd_read_ip(ip, sizeof(ip));
            if (strcmp(ip, s_last_ip) != 0) {
                strncpy(s_last_ip, ip, sizeof(s_last_ip) - 1);
                need_full = true;
            }
        }

        if (need_full) {
            lcd_render_full();
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static esp_err_t lcd_apply_rotation(esp_lcd_panel_handle_t panel)
{
    /* gap 在 swap 之后由驱动加到 CASET/RASET；横屏时 y 仅 172，加 offset 34 不越界 */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(panel, 0, 0), TAG, "gap clear failed");

    switch (BOARD_LCD_ROTATION) {
    case 0:
        ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(panel, 34, 0), TAG, "gap failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(panel, false), TAG, "swap failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel, false, false), TAG, "mirror failed");
        break;
    case 1:
        ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(panel, 0, 34), TAG, "gap failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(panel, true), TAG, "swap failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel, true, false), TAG, "mirror failed");
        break;
    case 2:
        ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(panel, 34, 0), TAG, "gap failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(panel, false), TAG, "swap failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel, true, true), TAG, "mirror failed");
        break;
    case 3:
        ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(panel, 0, 34), TAG, "gap failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(panel, true), TAG, "swap failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel, true, false), TAG, "mirror failed");
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

static esp_err_t lcd_display_hw_init(void)
{
    spi_bus_config_t buscfg = {
        .mosi_io_num = BOARD_LCD_GPIO_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = BOARD_LCD_GPIO_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BOARD_LCD_H_RES * BOARD_LCD_V_RES * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO), TAG, "spi init failed");

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = BOARD_LCD_GPIO_DC,
        .cs_gpio_num = BOARD_LCD_GPIO_CS,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(LCD_HOST, &io_config, &io_handle), TAG, "panel io failed");

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = BOARD_LCD_GPIO_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(io_handle, &panel_config, &s_panel), TAG, "panel failed");

    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, true), TAG, "invert failed");
    ESP_RETURN_ON_ERROR(lcd_apply_rotation(s_panel), TAG, "rotation failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "panel on failed");

    lcd_backlight_init();
    ESP_LOGI(TAG, "ST7789 %dx%d rotation=%d", BOARD_LCD_H_RES, BOARD_LCD_V_RES, BOARD_LCD_ROTATION);
    return ESP_OK;
}

void lcd_display_init(void)
{
    s_fb_lock = xSemaphoreCreateMutex();
    s_fb = heap_caps_malloc(BOARD_LCD_H_RES * BOARD_LCD_V_RES * sizeof(uint16_t), MALLOC_CAP_INTERNAL);
    if (!s_fb) {
        ESP_LOGE(TAG, "framebuffer alloc failed");
        return;
    }
    ESP_ERROR_CHECK(lcd_display_hw_init());
    s_dirty = true;
}

void lcd_display_start_task(void)
{
    xTaskCreate(lcd_task, "lcd_ui", 4096, NULL, 5, NULL);
}

void lcd_display_set_wifi_connected(bool connected)
{
    if (s_wifi_connected != connected) {
        s_wifi_connected = connected;
        s_dirty = true;
    }
}

void lcd_display_set_ip(const char *ip)
{
    if (!ip) {
        return;
    }
    if (strncmp(s_display_ip, ip, sizeof(s_display_ip)) != 0) {
        strncpy(s_display_ip, ip, sizeof(s_display_ip) - 1);
        s_display_ip[sizeof(s_display_ip) - 1] = '\0';
        strncpy(s_last_ip, s_display_ip, sizeof(s_last_ip) - 1);
        s_last_ip[sizeof(s_last_ip) - 1] = '\0';
        s_dirty = true;
    }
}

void lcd_display_set_reasonix_stats(const lcd_reasonix_stats_t *stats)
{
    if (!stats) {
        return;
    }
    s_reasonix = *stats;
    s_reasonix.valid = true;
    s_dirty = true;
}

bool lcd_display_get_reasonix_stats(lcd_reasonix_stats_t *out)
{
    if (!out || !s_reasonix.valid) {
        return false;
    }
    *out = s_reasonix;
    return true;
}

void lcd_display_request_refresh(void)
{
    s_dirty = true;
}
