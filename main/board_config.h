#pragma once

/* Waveshare ESP32-C6-LCD-1.47 (ST7789 172x320) */

/* 横屏时帧缓冲须为 320x172（短边 172 对齐 gap，避免 swap 后越界花屏）
 * 0 = 竖屏 USB 朝下  172x320
 * 1 = 横屏 USB 朝左  320x172
 * 2 = 竖屏 USB 朝上  172x320
 * 3 = 横屏 USB 朝右  320x172  (LVGL ROTATION_270)
 */
#define BOARD_LCD_ROTATION       3

#if (BOARD_LCD_ROTATION == 0) || (BOARD_LCD_ROTATION == 2)
#define BOARD_LCD_H_RES          172
#define BOARD_LCD_V_RES          320
#else
#define BOARD_LCD_H_RES          320
#define BOARD_LCD_V_RES          172
#endif

#define BOARD_LCD_BACKLIGHT_PCT  20
#define BOARD_LCD_TEST_ZHENG     0

#define BOARD_LCD_GPIO_MOSI      6
#define BOARD_LCD_GPIO_SCLK      7
#define BOARD_LCD_GPIO_CS        14
#define BOARD_LCD_GPIO_DC        15
#define BOARD_LCD_GPIO_RST       21
#define BOARD_LCD_GPIO_BL        22

#define BOARD_RGB_GPIO           8
#define BOARD_BOOT_GPIO          9

#define BOARD_WIFI_SSID          "9"
#define BOARD_WIFI_PASS          "11111112"
