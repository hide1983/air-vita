/*
 * AirVita Pad - the board's log, sent to the Mac over the USB network card
 * (UDP broadcast to port 47822): the USB plug has no room left for a serial
 * port next to the network card and the controller.
 * On the Mac: nc -ul 47822   (2-journal-carte.command does it)
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include "netlog.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "avnet.h"
#include "dhcp_server.h"

#define NETLOG_BUFFER  12288   /* kept until the Mac has its address */
#define NETLOG_PAYLOAD 1200

static StreamBufferHandle_t s_buf;
static SemaphoreHandle_t s_write_lock;
static vprintf_like_t s_uart;

static int netlog_vprintf(const char *fmt, va_list ap)
{
    char line[256];
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);
    if (n > (int) sizeof(line) - 1) n = sizeof(line) - 1;
    if (n > 0 && s_buf && xSemaphoreTake(s_write_lock, pdMS_TO_TICKS(5)) == pdTRUE) {
        xStreamBufferSend(s_buf, line, n, 0);   /* full: dropped */
        xSemaphoreGive(s_write_lock);
    }
    return s_uart ? s_uart(fmt, ap) : n;
}

static void netlog_task(void *arg)
{
    (void) arg;
    static uint8_t frame[AVNET_HDR_LEN + NETLOG_PAYLOAD];
    static const uint8_t broadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    for (;;) {
        if (!avnet_usb_up() || !avdhcp_mac_has_address()) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        size_t n = xStreamBufferReceive(s_buf, frame + AVNET_HDR_LEN, NETLOG_PAYLOAD, pdMS_TO_TICKS(500));
        if (!n) continue;
        uint16_t len = avnet_build_udp(frame, broadcast, avnet_usb_mac, avnet_board_ip, AVNET_LOG_PORT,
                                       0xFFFFFFFF, AVNET_LOG_PORT, NULL, (uint16_t) n);
        avnet_send_usb(frame, len);
        vTaskDelay(pdMS_TO_TICKS(20));          /* gather a few lines per packet */
    }
}

void netlog_init(void)
{
    s_buf = xStreamBufferCreate(NETLOG_BUFFER, 1);
    s_write_lock = xSemaphoreCreateMutex();
    s_uart = esp_log_set_vprintf(netlog_vprintf);
    xTaskCreate(netlog_task, "netlog", 3072, NULL, 3, NULL);
}
