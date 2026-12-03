#include "gateway.h"
#include <string.h>
#include "rs485.h"
#include "driver/gpio.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "gw";

gw_stats_t gw_stats;

typedef struct {
    gw_src_t src;
    const uint8_t *req;
    size_t req_len;
    uint8_t *rsp;
    size_t rsp_max;
    size_t rsp_len;
    SemaphoreHandle_t done;
} txn_t;

static QueueHandle_t q_panel, q_tcp;
static SemaphoreHandle_t work; /* counts queued transactions across both queues */

/* ---- bypass relay -------------------------------------------------------
 * Relay OFF (also during reset/boot/crash, held by the 10k base pull-down):
 * panel and unit share one bus and talk directly; the ESP32 must stay silent.
 * Relay ON: the segments are separate and the ESP32 relays. */
static volatile bool relaying;
static volatile int64_t bypass_since_us;
/* Mode changes are serialised with BOTH transmit paths: a mode change takes unit_tx then
 * panel_tx (always this order); each transmitter holds its own mutex for the whole frame
 * including uart_wait_tx_done and re-checks `relaying` while holding it. So when the relay
 * contacts move, neither MAX3483 can be driving its segment. */
static SemaphoreHandle_t unit_tx, panel_tx;
#define MODE_LOCK_BUDGET_US 400000   /* both locks share one deadline (longest frame + reply ~300 ms) */
static bool drivers_detached;          /* DE/RE pins taken from the UARTs and held low */

/* Force both MAX3483/SN75HVD12 drivers off, whatever their UART or owning task is doing:
 * route each DE+/RE pin to a plain GPIO output at 0 (level first, then switch the matrix,
 * so the pin never goes high in between; R2/R7 pull these low as well). */
static void force_drivers_off(void)
{
    gpio_set_level(GW_UNIT_RTS, 0);
    gpio_set_level(GW_PANEL_RTS, 0);
    esp_rom_gpio_connect_out_signal(GW_UNIT_RTS, SIG_GPIO_OUT_IDX, false, false);
    esp_rom_gpio_connect_out_signal(GW_PANEL_RTS, SIG_GPIO_OUT_IDX, false, false);
    drivers_detached = true;
}

/* Hand DE/RE back to the UARTs (hardware RS-485 mode drives them again). */
static void reattach_drivers(void)
{
    if (drivers_detached) {
        uart_set_pin(GW_UNIT_UART, GW_UNIT_TX, GW_UNIT_RX, GW_UNIT_RTS, UART_PIN_NO_CHANGE);
        uart_set_pin(GW_PANEL_UART, GW_PANEL_TX, GW_PANEL_RX, GW_PANEL_RTS, UART_PIN_NO_CHANGE);
        drivers_detached = false;
    }
}

/* ---- liveness: each critical task stamps its loop; the supervisor only feeds the
 * external watchdog (TPS3828 on GPIO13) while every stamp is fresh. A stalled task
 * therefore drops the relay (software) and resets the ESP32 (hardware, <= 2.4 s). */
enum { HB_BUS, HB_PANEL, HB_COUNT };
static volatile int64_t heartbeat_us[HB_COUNT];
#define HB_STALE_US  1500000   /* worst-case loop period is well under 1 s */
static inline void beat(int i) { heartbeat_us[i] = esp_timer_get_time(); }
static volatile int64_t next_try_us;   /* earliest time to (re)enter gateway mode */
static bool wdi_armed;
static int wdi_level;
static bool all_alive(void);

/* Toggle the TPS3828 input, but only while every critical task is alive. */
static void feed_watchdog(void)
{
    if (wdi_armed && all_alive()) {
        wdi_level ^= 1;
        gpio_set_level(GW_WDI_GPIO, wdi_level);
    }
}
#define FAIL_LIMIT        20        /* consecutive failed panel transactions -> bypass */
#define REENGAGE_AFTER_S  60
#define RELAY_SETTLE_MS   20        /* G5V-2 operate/release time is a few ms */

bool gateway_relaying(void) { return relaying; }

void gateway_bypass(void)
{
    if (!relaying) {
        return;
    }
    /* Normal case: wait (one shared 400 ms deadline) until neither side has a frame in flight.
     * Timeout case (a task stalled while holding its lock): never reconnect blindly. Take the
     * DE/RE pins away from the UARTs and hold them low first, so both drivers are provably
     * off before the contacts close. */
    int64_t deadline = esp_timer_get_time() + MODE_LOCK_BUDGET_US;
    bool got_unit = xSemaphoreTake(unit_tx, pdMS_TO_TICKS(MODE_LOCK_BUDGET_US / 1000)) == pdTRUE;
    int64_t left_ms = (deadline - esp_timer_get_time()) / 1000;
    bool got_panel = xSemaphoreTake(panel_tx, pdMS_TO_TICKS(left_ms > 0 ? left_ms : 0)) == pdTRUE;
    relaying = false;                  /* no transmitter starts a new frame from here on */
    if (!(got_unit && got_panel)) {
        force_drivers_off();
    }
    gpio_set_level(GW_RELAY_GPIO, 0);  /* segments reconnect only now, with both drivers off */
    bypass_since_us = esp_timer_get_time();
    next_try_us = bypass_since_us + REENGAGE_AFTER_S * 1000000LL;
    gw_stats.bypass_events++;
    if (got_panel) xSemaphoreGive(panel_tx);
    if (got_unit) xSemaphoreGive(unit_tx);
    ESP_LOGW(TAG, "bypass: panel connected directly to the unit%s",
             (got_unit && got_panel) ? "" : " (lock timeout: drivers forced off first)");
}

/* Wait for a quiet gap on the shared bus (the panel just finished a poll), then switch. */
static bool engage(void)
{
    uint8_t junk[64];
    int64_t deadline = esp_timer_get_time() + 3000000;
    bool quiet = false, saw_traffic = false;
    while (esp_timer_get_time() < deadline) {
        esp_task_wdt_reset();
        feed_watchdog();             /* listening can take up to 3 s; WDI timeout is >= 1.12 s */
        int n = uart_read_bytes(GW_UNIT_UART, junk, sizeof(junk), pdMS_TO_TICKS(150));
        if (n > 0) {
            saw_traffic = true;
            continue;
        }
        quiet = true;                /* a full 150 ms with no byte on the shared bus */
        break;
    }
    if (!quiet) {
        ESP_LOGW(TAG, "no quiet gap on the bus within 3 s: staying in bypass");
        next_try_us = esp_timer_get_time() + 5000000;
        return false;
    }
    xSemaphoreTake(unit_tx, portMAX_DELAY);       /* bypassed: nobody transmits, so these are free */
    xSemaphoreTake(panel_tx, portMAX_DELAY);       /* (a task still stuck on one -> TWDT/U3 reset) */
    gpio_set_level(GW_RELAY_GPIO, 1);              /* separate the segments first ... */
    vTaskDelay(pdMS_TO_TICKS(RELAY_SETTLE_MS));
    reattach_drivers();                            /* ... then give DE/RE back to the UARTs */
    uart_flush_input(GW_UNIT_UART);    /* unit UART is idle in bypass: nobody else is reading it */
    /* NOT the panel UART: the panel task is almost always blocked in uart_read_bytes() on it,
     * holding the driver's RX mutex; flushing from here would wait on that mutex forever
     * (the higher-priority panel task re-takes it every time). The panel task flushes its
     * own UART when it sees the switch into gateway mode. */
    relaying = true;
    xSemaphoreGive(panel_tx);
    xSemaphoreGive(unit_tx);
    ESP_LOGI(TAG, "gateway mode: relay energised%s", saw_traffic ? "" : " (no bus traffic seen)");
    return true;
}

static bool all_alive(void)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < HB_COUNT; i++) {
        if (now - heartbeat_us[i] > HB_STALE_US) {
            return false;
        }
    }
    return true;
}

static void supervisor_task(void *arg)
{
    esp_task_wdt_add(NULL);
    gpio_reset_pin(GW_WDI_GPIO);
    gpio_set_direction(GW_WDI_GPIO, GPIO_MODE_OUTPUT);   /* driving WDI arms the TPS3828 */
    wdi_armed = true;
    bool starved = false;
    vTaskDelay(pdMS_TO_TICKS(300));                      /* let the tasks stamp once */
    for (;;) {
        esp_task_wdt_reset();
        if (all_alive()) {
            feed_watchdog();
            if (!relaying && esp_timer_get_time() >= next_try_us) {
                engage();                                /* sets next_try_us itself on failure */
            }
        } else if (!starved) {
            starved = true;                              /* stop feeding: hardware reset follows */
            ESP_LOGE(TAG, "task stalled: bypass now, external watchdog will reset the ESP32");
            gateway_bypass();
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

static void run_on_unit(txn_t *t)
{
    const uint8_t addr = t->req[0];
    uint8_t buf[MB_RTU_MAX];

    uart_flush_input(GW_UNIT_UART); /* discard anything late from a previous request */
    int64_t t0 = esp_timer_get_time();
    if (rs485_write_frame(GW_UNIT_UART, t->req, t->req_len) != ESP_OK) {
        t->rsp_len = 0;
        return;
    }
    if (addr == 0) { /* broadcast: no reply, just give the C4 time to process */
        vTaskDelay(pdMS_TO_TICKS(20));
        t->rsp_len = 0;
        return;
    }
    int n = rs485_read_frame(GW_UNIT_UART, buf, sizeof(buf),
                             pdMS_TO_TICKS(CONFIG_C4GW_UNIT_TIMEOUT_MS));
    uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);

    if (n == 0) {
        gw_stats.unit_timeout++;
        t->rsp_len = 0;
    } else if (n < 5 || !mb_crc_ok(buf, n) || buf[0] != addr || (buf[1] & 0x7F) != t->req[1]
               || (size_t)n > t->rsp_max) {
        gw_stats.unit_bad++;
        t->rsp_len = 0;
    } else {
        gw_stats.unit_ok++;
        if (ms > gw_stats.max_unit_reply_ms) {
            gw_stats.max_unit_reply_ms = ms;
        }
        memcpy(t->rsp, buf, n);
        t->rsp_len = n;
    }
#if CONFIG_C4GW_LOG_FRAMES
    ESP_LOGI(TAG, "%s req %u B, rsp %u B, %lu ms", t->src == GW_SRC_PANEL ? "PANEL" : "TCP  ",
             (unsigned)t->req_len, (unsigned)t->rsp_len, (unsigned long)ms);
    ESP_LOG_BUFFER_HEX_LEVEL(TAG, t->req, t->req_len, ESP_LOG_INFO);
    if (t->rsp_len) {
        ESP_LOG_BUFFER_HEX_LEVEL(TAG, t->rsp, t->rsp_len, ESP_LOG_INFO);
    }
#endif
}

/* The only task that ever touches the unit-side UART. */
static void bus_task(void *arg)
{
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        beat(HB_BUS);
        if (xSemaphoreTake(work, pdMS_TO_TICKS(500)) != pdTRUE) {   /* heartbeat at least every ~0.8 s */
            continue;
        }
        txn_t *t = NULL;
        if (xQueueReceive(q_panel, &t, 0) != pdTRUE && xQueueReceive(q_tcp, &t, 0) != pdTRUE) {
            continue;
        }
        static int fails;
        bool fall_back = false;
        xSemaphoreTake(unit_tx, portMAX_DELAY);
        if (!relaying) {
            t->rsp_len = 0;              /* bypassed: the ESP32 must not drive the shared bus */
        } else {
            run_on_unit(t);              /* write + wait_tx_done + read, all under the lock */
            if (t->src == GW_SRC_PANEL) {
                fails = t->rsp_len ? 0 : fails + 1;
                fall_back = fails >= FAIL_LIMIT;
            }
        }
        xSemaphoreGive(unit_tx);
        xSemaphoreGive(t->done);
        if (fall_back) {
            fails = 0;
            gateway_bypass();            /* unit unreachable through us: hand the panel back */
        }
    }
}

size_t gateway_transact(gw_src_t src, const uint8_t *req, size_t req_len,
                        uint8_t *rsp, size_t rsp_max)
{
    StaticSemaphore_t sem_buf;
    txn_t t = {
        .src = src, .req = req, .req_len = req_len,
        .rsp = rsp, .rsp_max = rsp_max, .rsp_len = 0,
        .done = xSemaphoreCreateBinaryStatic(&sem_buf),
    };
    txn_t *p = &t;
    QueueHandle_t q = (src == GW_SRC_PANEL) ? q_panel : q_tcp;
    if (xQueueSend(q, &p, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return 0;
    }
    xSemaphoreGive(work);
    /* Wait for completion unconditionally: the bus task finishes every
     * transaction within the unit timeout, and t lives on this stack. */
    xSemaphoreTake(t.done, portMAX_DELAY);
    return t.rsp_len;
}

/* Receives requests from the C4 PLUS panel and relays them verbatim. */
static void panel_task(void *arg)
{
    uint8_t req[MB_RTU_MAX], rsp[MB_RTU_MAX];
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        beat(HB_PANEL);
        static bool was_relaying;
        if (relaying && !was_relaying) {
            uart_flush_input(GW_PANEL_UART);   /* owner flushes: drop bytes from the bypass period */
        }
        was_relaying = relaying;
        int n = rs485_read_frame(GW_PANEL_UART, req, sizeof(req), pdMS_TO_TICKS(500));
        if (n == 0) {
            continue;
        }
        if (!relaying) {
            continue;                    /* bypass: panel talks to the unit directly */
        }
        if (!mb_crc_ok(req, n)) {
            gw_stats.panel_bad_crc++;
            continue;
        }
        gw_stats.panel_req++;
        int64_t t0 = esp_timer_get_time();
        size_t r = gateway_transact(GW_SRC_PANEL, req, n, rsp, sizeof(rsp));
        uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        if (ms > gw_stats.max_panel_latency_ms) {
            gw_stats.max_panel_latency_ms = ms;
        }
        if (r == 0) {
            gw_stats.panel_no_reply++; /* stay silent; the panel retries */
        } else if (ms > CONFIG_C4GW_PANEL_DEADLINE_MS) {
            gw_stats.panel_late++;     /* too late: replying now could collide */
        } else {
            xSemaphoreTake(panel_tx, portMAX_DELAY);
            if (relaying) {            /* still separated from the unit: safe to answer */
                rs485_write_frame(GW_PANEL_UART, rsp, r);
            }
            xSemaphoreGive(panel_tx);
        }
    }
}

static void shutdown_to_bypass(void)
{
    gpio_set_level(GW_RELAY_GPIO, 0);
}

esp_err_t gateway_start(void)
{
    /* relay off first: the panel keeps talking to the unit while we boot */
    gpio_reset_pin(GW_RELAY_GPIO);
    gpio_set_direction(GW_RELAY_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(GW_RELAY_GPIO, 0);
    esp_register_shutdown_handler(shutdown_to_bypass);
    for (int i = 0; i < HB_COUNT; i++) {
        beat(i);
    }

    const rs485_cfg_t unit = { GW_UNIT_UART, GW_UNIT_TX, GW_UNIT_RX, GW_UNIT_RTS };
    const rs485_cfg_t panel = { GW_PANEL_UART, GW_PANEL_TX, GW_PANEL_RX, GW_PANEL_RTS };
    ESP_ERROR_CHECK(rs485_init(&unit, CONFIG_C4GW_BAUD));
    ESP_ERROR_CHECK(rs485_init(&panel, CONFIG_C4GW_BAUD));

    unit_tx = xSemaphoreCreateMutex();
    panel_tx = xSemaphoreCreateMutex();
    if (!unit_tx || !panel_tx) {
        return ESP_ERR_NO_MEM;
    }
    q_panel = xQueueCreate(2, sizeof(txn_t *));
    q_tcp = xQueueCreate(8, sizeof(txn_t *));
    work = xSemaphoreCreateCounting(16, 0);
    if (!q_panel || !q_tcp || !work) {
        return ESP_ERR_NO_MEM;
    }
    /* Highest priority on the bus, the panel just below it, TCP/Wi-Fi lower. */
    xTaskCreatePinnedToCore(bus_task, "bus", 4096, NULL, 12, NULL, 1);
    xTaskCreatePinnedToCore(panel_task, "panel", 4096, NULL, 11, NULL, 1);
    xTaskCreatePinnedToCore(supervisor_task, "gwsup", 3072, NULL, 10, NULL, 1);
    ESP_LOGI(TAG, "unit UART%d tx%d rx%d rts%d, panel UART%d tx%d rx%d rts%d, %d 8E1",
             GW_UNIT_UART, GW_UNIT_TX, GW_UNIT_RX, GW_UNIT_RTS,
             GW_PANEL_UART, GW_PANEL_TX, GW_PANEL_RX, GW_PANEL_RTS, CONFIG_C4GW_BAUD);
    return ESP_OK;
}
