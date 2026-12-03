#include "rs485.h"
#include "esp_check.h"

/* 3.5 characters at 19200 baud 8E1 (11 bits) is 2.0 ms; 3 ticks at 1 kHz
 * gives 2-3 ms of silence before a frame is considered complete. */
#define FRAME_GAP_TICKS pdMS_TO_TICKS(3)

static const char *TAG = "rs485";

esp_err_t rs485_init(const rs485_cfg_t *cfg, int baud)
{
    const uart_config_t uc = {
        .baud_rate = baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_EVEN,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(uart_driver_install(cfg->port, 1024, 0, 0, NULL, 0), TAG, "install");
    ESP_RETURN_ON_ERROR(uart_param_config(cfg->port, &uc), TAG, "param");
    ESP_RETURN_ON_ERROR(uart_set_pin(cfg->port, cfg->tx_pin, cfg->rx_pin, cfg->rts_pin,
                                     UART_PIN_NO_CHANGE), TAG, "pins");
    /* Hardware drives RTS (DE + /RE) high only while bytes are shifting out. */
    ESP_RETURN_ON_ERROR(uart_set_mode(cfg->port, UART_MODE_RS485_HALF_DUPLEX), TAG, "mode");
    ESP_RETURN_ON_ERROR(uart_set_rx_timeout(cfg->port, 3), TAG, "rx tout");
    return ESP_OK;
}

int rs485_read_frame(uart_port_t port, uint8_t *buf, size_t max, TickType_t first_byte_timeout)
{
    int n = uart_read_bytes(port, buf, 1, first_byte_timeout);
    if (n <= 0) {
        return 0;
    }
    while ((size_t)n < max) {
        int r = uart_read_bytes(port, buf + n, max - n, FRAME_GAP_TICKS);
        if (r <= 0) {
            break;
        }
        n += r;
    }
    if ((size_t)n >= max) {
        /* Oversized frame: drain the rest so it doesn't corrupt the next one. */
        uint8_t junk[32];
        while (uart_read_bytes(port, junk, sizeof(junk), FRAME_GAP_TICKS) > 0) {
        }
    }
    return n;
}

esp_err_t rs485_write_frame(uart_port_t port, const uint8_t *buf, size_t len)
{
    if (uart_write_bytes(port, buf, len) != (int)len) {
        return ESP_FAIL;
    }
    return uart_wait_tx_done(port, pdMS_TO_TICKS(250));
}

uint16_t mb_crc16(const uint8_t *buf, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
        }
    }
    return crc;
}

bool mb_crc_ok(const uint8_t *frame, size_t len)
{
    if (len < 4) {
        return false;
    }
    uint16_t crc = mb_crc16(frame, len - 2);
    return frame[len - 2] == (crc & 0xFF) && frame[len - 1] == (crc >> 8);
}

void mb_crc_append(uint8_t *frame, size_t len)
{
    uint16_t crc = mb_crc16(frame, len);
    frame[len] = crc & 0xFF;
    frame[len + 1] = crc >> 8;
}
