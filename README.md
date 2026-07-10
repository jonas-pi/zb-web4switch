# Reasonix Usage Monitor (ESP32-C6 LCD)

ESP32-C6 firmware for **Waveshare ESP32-C6-LCD-1.47** that shows Reasonix API usage on the onboard ST7789 display.

- WiFi STA connects on boot
- IP is printed to serial: `===== ESP32 IP: x.x.x.x =====`
- `POST /api/usage` receives stats from `reasonix_sync.py`
- LCD shows WiFi/IP while waiting, then usage after sync

## Hardware

Waveshare ESP32-C6-LCD-1.47 (ST7789 172×320, USB on the right).

## WiFi / Zigbee RF

ESP32-C6 shares one 2.4 GHz radio between WiFi and 802.15.4 (Zigbee). This firmware is
**WiFi-only**: IEEE 802.15.4 and Zigbee are disabled in `sdkconfig.defaults`, Zigbee
partitions are removed, and the coexistence stack is turned off so WiFi owns the radio.

If you need Zigbee again, use a separate firmware build — do not run both stacks together
on this board without careful coexistence tuning.

## Configure WiFi

Edit `main/board_config.h`:

```c
#define BOARD_WIFI_SSID          "your-ssid"
#define BOARD_WIFI_PASS          "your-password"
```

## Build and Flash

```powershell
. C:\Users\picha\esp-idf\export.ps1
cd C:\Users\picha\Projects\zb-web4switch
idf.py -p COM6 build flash monitor
```

Read the IP from serial output:

```
===== ESP32 IP: 192.168.x.x =====
```

## Sync Reasonix Usage

```powershell
python reasonix_sync.py --esp-ip 192.168.x.x --interval 5
```

## LCD Parameters (verified)

```c
#define BOARD_LCD_ROTATION       3
#define BOARD_LCD_H_RES          320
#define BOARD_LCD_V_RES          172
#define BOARD_LCD_BACKLIGHT_PCT  20
```

ST7789 init order:

```c
esp_lcd_panel_invert_color(panel, true);
esp_lcd_panel_set_gap(panel, 0, 34);
esp_lcd_panel_swap_xy(panel, true);
esp_lcd_panel_mirror(panel, true, false);
```

Use `LCD_RGB_ELEMENT_ORDER_RGB` and swap RGB565 bytes before flush.

## API

| Endpoint | Method | Description |
|----------|--------|-------------|
| `/api/usage` | POST | Push usage JSON from PC |
| `/api/usage` | GET | Read last synced stats + device IP |

POST body example:

```json
{
  "balance": 44.55,
  "balanceCurrency": "CNY",
  "sessionCost": 0.003564,
  "todayCost": 0.05,
  "promptTokens": 1093,
  "completionTokens": 19,
  "cacheHitPct": 0.8,
  "model": "claude-haiku-4-5"
}
```
