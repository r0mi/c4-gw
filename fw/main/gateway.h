#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* Pin assignment matches the c4gw rev A PCB */
#define GW_UNIT_UART   UART_NUM_1   /* J1 side: the ESP32 is the only master here */
#define GW_UNIT_TX     26
#define GW_UNIT_RX     25
#define GW_UNIT_RTS    27
#define GW_PANEL_UART  UART_NUM_2   /* J2 side: the ESP32 answers the C4 PLUS panel */
#define GW_PANEL_TX    17
#define GW_PANEL_RX    16
#define GW_PANEL_RTS   4
#define GW_RELAY_GPIO  18          /* bypass relay: high = gateway mode, low = panel direct */
#define GW_WDI_GPIO    13          /* rev E: TPS3828 watchdog input; must toggle < 1.12 s or the ESP32 is reset */

typedef enum { GW_SRC_PANEL = 0, GW_SRC_TCP = 1 } gw_src_t;

typedef struct {
    uint32_t panel_req, panel_bad_crc, panel_late, panel_no_reply;
    uint32_t tcp_req, tcp_retry, tcp_no_reply;   /* tcp_no_reply: still unanswered after retries */
    uint32_t unit_ok, unit_timeout, unit_bad;
    uint32_t max_panel_latency_ms, max_unit_reply_ms;
    uint32_t bypass_events;    /* times the gateway fell back to bypass */
} gw_stats_t;

extern gw_stats_t gw_stats;

esp_err_t gateway_start(void);

/* true while the relay is energised and the ESP32 relays panel <-> unit */
bool gateway_relaying(void);

/* Drop to bypass (panel wired straight to the unit). Safe to call from any task,
 * e.g. right before an OTA restart. */
void gateway_bypass(void);

/* Run one RTU request (address + PDU + CRC) against the C4 and wait for the
 * result. Panel requests jump the queue. Returns the reply length, 0 if none. */
size_t gateway_transact(gw_src_t src, const uint8_t *req, size_t req_len,
                        uint8_t *rsp, size_t rsp_max);
