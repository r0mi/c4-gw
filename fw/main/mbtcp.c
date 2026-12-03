/* Modbus TCP server that turns each request into an RTU transaction on the C4. */
#include <string.h>
#include "gateway.h"
#include "rs485.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#define MAX_CLIENTS 3
#define EXC_GATEWAY_TARGET_FAILED 0x0B
/* The C4 leaves about 0.5 % of requests unanswered at random, from the panel and from TCP
 * alike (unit_timeout vs unit_ok in /status; real silences, not late replies). The panel
 * retries on its own; a Modbus TCP client such as the HA integration fails its whole poll and
 * marks every entity unavailable. So retry here before answering 0x0B. Each attempt is queued
 * again, so panel requests still go first in between. Writes are safe to repeat: function 6
 * and 16 set absolute values. */
#define TCP_RETRIES 2

static const char *TAG = "mbtcp";
static volatile int clients;

static int recv_all(int s, uint8_t *b, int n)
{
    int got = 0;
    while (got < n) {
        int r = recv(s, b + got, n - got, 0);
        if (r <= 0) {
            return -1;
        }
        got += r;
    }
    return got;
}

static int send_all(int s, const uint8_t *b, int n)
{
    int sent = 0;
    while (sent < n) {
        int r = send(s, b + sent, n - sent, 0);
        if (r <= 0) {
            return -1;
        }
        sent += r;
    }
    return sent;
}

static void client_task(void *arg)
{
    int s = (int)(intptr_t)arg;
    uint8_t hdr[7], rtu[MB_RTU_MAX], rsp[MB_RTU_MAX], out[7 + MB_RTU_MAX];

    for (;;) {
        if (recv_all(s, hdr, 7) < 0) {
            break;
        }
        uint16_t tid = (hdr[0] << 8) | hdr[1];
        uint16_t pid = (hdr[2] << 8) | hdr[3];
        uint16_t len = (hdr[4] << 8) | hdr[5]; /* unit id + PDU */
        uint8_t uid = hdr[6];
        if (pid != 0 || len < 2 || len > 254) {
            ESP_LOGW(TAG, "bad MBAP header, closing");
            break;
        }
        /* RTU frame = unit id + PDU + CRC */
        rtu[0] = uid;
        if (recv_all(s, rtu + 1, len - 1) < 0) {
            break;
        }
        mb_crc_append(rtu, len);
        gw_stats.tcp_req++;

        size_t r = 0;
        for (int attempt = 0; attempt <= TCP_RETRIES && gateway_relaying(); attempt++) {
            if (attempt > 0) {
                gw_stats.tcp_retry++;
            }
            r = gateway_transact(GW_SRC_TCP, rtu, len + 2, rsp, sizeof(rsp));
            if (r >= 5 || uid == 0) {
                break; /* answered (an exception reply counts), or a broadcast: never retried */
            }
        }
        if (uid == 0) {
            continue; /* broadcast: no reply */
        }
        size_t pdu_len;
        if (r >= 5) {
            pdu_len = r - 3; /* strip address and CRC */
            memcpy(out + 7, rsp + 1, pdu_len);
        } else {
            gw_stats.tcp_no_reply++;
            out[7] = rtu[1] | 0x80;
            out[8] = EXC_GATEWAY_TARGET_FAILED;
            pdu_len = 2;
        }
        out[0] = tid >> 8;
        out[1] = tid & 0xFF;
        out[2] = 0;
        out[3] = 0;
        out[4] = (pdu_len + 1) >> 8;
        out[5] = (pdu_len + 1) & 0xFF;
        out[6] = uid;
        if (send_all(s, out, 7 + pdu_len) < 0) {
            break;
        }
    }
    shutdown(s, SHUT_RDWR);
    close(s);
    clients--;
    vTaskDelete(NULL);
}

static void server_task(void *arg)
{
    int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {
        .sin_family = AF_INET,
        .sin_port = htons(CONFIG_C4GW_MBTCP_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 2) != 0) {
        ESP_LOGE(TAG, "bind/listen failed");
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "listening on port %d", CONFIG_C4GW_MBTCP_PORT);
    for (;;) {
        int s = accept(ls, NULL, NULL);
        if (s < 0) {
            continue;
        }
        if (clients >= MAX_CLIENTS) {
            close(s);
            continue;
        }
        /* Detect half-open connections (e.g. HA host rebooted) within ~2 min */
        int ka = 1, idle = 60, intvl = 10, cnt = 6;
        setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, &ka, sizeof(ka));
        setsockopt(s, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
        setsockopt(s, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
        setsockopt(s, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        clients++;
        if (xTaskCreate(client_task, "mbtcp_cli", 5120, (void *)(intptr_t)s, 5, NULL) != pdPASS) {
            clients--;
            close(s);
        }
    }
}

void mbtcp_start(void)
{
    xTaskCreate(server_task, "mbtcp", 3072, NULL, 5, NULL);
}
