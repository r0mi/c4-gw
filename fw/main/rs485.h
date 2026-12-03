#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "driver/uart.h"

#define MB_RTU_MAX 256

typedef struct {
    uart_port_t port;
    int tx_pin;
    int rx_pin;
    int rts_pin; /* drives DE and /RE of the MAX3485 */
} rs485_cfg_t;

esp_err_t rs485_init(const rs485_cfg_t *cfg, int baud);

/* Wait up to first_byte_timeout for a frame to start, then collect bytes until
 * the line has been idle for more than one inter-frame gap. Returns length. */
int rs485_read_frame(uart_port_t port, uint8_t *buf, size_t max, TickType_t first_byte_timeout);

esp_err_t rs485_write_frame(uart_port_t port, const uint8_t *buf, size_t len);

uint16_t mb_crc16(const uint8_t *buf, size_t len);
bool mb_crc_ok(const uint8_t *frame, size_t len);
void mb_crc_append(uint8_t *frame, size_t len_without_crc); /* writes 2 bytes */
