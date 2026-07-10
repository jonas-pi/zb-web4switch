#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool valid;
    int64_t updated_ms;
    double balance;
    char balance_currency[8];
    double session_cost;
    double today_cost;
    char cost_currency[8];
    uint32_t prompt_tokens;
    uint32_t completion_tokens;
    float cache_hit_pct; /* <0 = unknown */
    char model[28];
} lcd_reasonix_stats_t;

void lcd_display_init(void);
void lcd_display_start_task(void);
void lcd_display_set_reasonix_stats(const lcd_reasonix_stats_t *stats);
bool lcd_display_get_reasonix_stats(lcd_reasonix_stats_t *out);
void lcd_display_set_wifi_connected(bool connected);
void lcd_display_set_ip(const char *ip);
void lcd_display_request_refresh(void);
