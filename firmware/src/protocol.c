#include "protocol.h"
#include "tusb.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define RX_BUFFER_SIZE  256
#define TX_BUFFER_SIZE  320

static char rx_line[RX_BUFFER_SIZE];
static uint16_t rx_index = 0;
bool protocol_stream_active = false;
static uint32_t last_stream_time_ms = 0;
static uint32_t last_fault_ms;

// Отправка строки в виртуальный COM-порт
static void cdc_send_string(const char *str) {
    if (!tud_cdc_connected()) return;
    uint32_t len = (uint32_t)strlen(str);
    tud_cdc_write(str, len);
    tud_cdc_write_flush();
}

void protocol_init(void) {
    rx_index = 0;
    protocol_stream_active = false;
    last_stream_time_ms = 0;
}

// Разбираем все три точки до изменения действующей настройки.
static bool parse_points(const char *s, uint8_t points[3]) {
    for (int i = 0; i < 3; i++) {
        if (*s < '0' || *s > '9') return false;
        char *end;
        unsigned long value = strtoul(s, &end, 10);
        if (value > 100 || (i && value < points[i-1])) return false;
        points[i] = (uint8_t)value;
        if (i == 2) return *end == '\0';
        if (*end != ',') return false;
        s = end + 1;
    }
    return false;
}

static void parse_command(char *cmd, bool adc_ok, int32_t filtered_raw,
                          uint16_t current_force, pedal_config_t *cfg, pedal_filter_t *flt) {
    char tx_buf[TX_BUFFER_SIZE];

    size_t len = strlen(cmd);
    while (len > 0 && (cmd[len - 1] == '\r' || cmd[len - 1] == '\n' || cmd[len - 1] == ' ')) {
        cmd[--len] = '\0';
    }
    if (len == 0) return;

    // CMD:PING
    if (strcmp(cmd, "CMD:PING") == 0) {
        cdc_send_string("RSP:PONG:SimPedal:v1.3\r\n");
    }
    else if (!adc_ok && (strcmp(cmd, "CMD:GET_RAW") == 0 || strcmp(cmd, "CMD:GET_FORCE") == 0 ||
                        strcmp(cmd, "CMD:CAL_MIN") == 0 || strcmp(cmd, "CMD:CAL_MAX") == 0)) {
        cdc_send_string("RSP:ERR:ADC_OFFLINE\r\n");
    }
    // CMD:GET_RAW
    else if (strcmp(cmd, "CMD:GET_RAW") == 0) {
        snprintf(tx_buf, sizeof(tx_buf), "RSP:RAW:%ld\r\n", (long)filtered_raw);
        cdc_send_string(tx_buf);
    }
    // CMD:GET_FORCE
    else if (strcmp(cmd, "CMD:GET_FORCE") == 0) {
        snprintf(tx_buf, sizeof(tx_buf), "RSP:FORCE:%u\r\n", (unsigned int)current_force);
        cdc_send_string(tx_buf);
    }
    // CMD:GET_CONFIG
    else if (strcmp(cmd, "CMD:GET_CONFIG") == 0) {
        snprintf(tx_buf, sizeof(tx_buf),
                 "RSP:CONFIG:{\"cal_min\":%ld,\"cal_max\":%ld,\"deadzone\":%u,"
                 "\"filter_size\":%u,\"filter_type\":%u,\"spike_filter\":%u,"
                 "\"curve_type\":%u,\"inverted\":%u,\"sample_rate\":%u,\"sample_rate_control\":1,\"version\":%u,"
                 "\"curve_points\":[%u,%u,%u],\"adc_ok\":%u}\r\n",
                 (long)cfg->cal_min,
                 (long)cfg->cal_max,
                 (unsigned int)cfg->deadzone,
                 (unsigned int)cfg->filter_size,
                 (unsigned int)cfg->filter_type,
                 (unsigned int)cfg->spike_filter,
                 (unsigned int)cfg->curve_type,
                 (unsigned int)cfg->inverted,
                 pedal_sample_rates[cfg->sample_rate_index], (unsigned int)cfg->version, cfg->curve_points[0], cfg->curve_points[1],
                 cfg->curve_points[2], adc_ok ? 1u : 0u);
        cdc_send_string(tx_buf);
    }
    // CMD:CAL_MIN (калибровка минимума по сглаженному значению)
    else if (strcmp(cmd, "CMD:CAL_MIN") == 0) {
        cfg->cal_min = filtered_raw;
        snprintf(tx_buf, sizeof(tx_buf), "RSP:OK:CAL_MIN:%ld\r\n", (long)cfg->cal_min);
        cdc_send_string(tx_buf);
    }
    // CMD:CAL_MAX (калибровка максимума по сглаженному значению)
    else if (strcmp(cmd, "CMD:CAL_MAX") == 0) {
        cfg->cal_max = filtered_raw;
        snprintf(tx_buf, sizeof(tx_buf), "RSP:OK:CAL_MAX:%ld\r\n", (long)cfg->cal_max);
        cdc_send_string(tx_buf);
    }
    // CMD:RESET_CAL
    else if (strcmp(cmd, "CMD:RESET_CAL") == 0) {
        cfg->cal_min = 0;
        cfg->cal_max = 500000;
        cdc_send_string("RSP:OK:RESET\r\n");
    }
    // CMD:SET_DEADZONE:<value> (0..10000)
    else if (strncmp(cmd, "CMD:SET_DEADZONE:", 17) == 0) {
        int dz = atoi(cmd + 17);
        if (dz < 0) dz = 0;
        if (dz > 10000) dz = 10000;
        cfg->deadzone = (uint16_t)dz;
        snprintf(tx_buf, sizeof(tx_buf), "RSP:OK:DEADZONE:%u\r\n", cfg->deadzone);
        cdc_send_string(tx_buf);
    }
    // CMD:SET_FILTER:<value> (1..32)
    else if (strncmp(cmd, "CMD:SET_FILTER:", 15) == 0) {
        int fl = atoi(cmd + 15);
        if (fl < 1) fl = 1;
        if (fl > FILTER_MAX_SIZE) fl = FILTER_MAX_SIZE;
        cfg->filter_size = (uint8_t)fl;
        filter_configure(flt, cfg->filter_type, cfg->filter_size, cfg->spike_filter);
        snprintf(tx_buf, sizeof(tx_buf), "RSP:OK:FILTER:%u\r\n", cfg->filter_size);
        cdc_send_string(tx_buf);
    }
    // CMD:SET_FILTER_TYPE:<value> (0..5)
    else if (strncmp(cmd, "CMD:SET_FILTER_TYPE:", 20) == 0) {
        int ft = atoi(cmd + 20);
        if (ft < 0) ft = 0;
        if (ft >= FILTER_TYPE_COUNT) ft = FILTER_TYPE_SMA;
        cfg->filter_type = (uint8_t)ft;
        filter_configure(flt, cfg->filter_type, cfg->filter_size, cfg->spike_filter);
        snprintf(tx_buf, sizeof(tx_buf), "RSP:OK:FILTER_TYPE:%u\r\n", cfg->filter_type);
        cdc_send_string(tx_buf);
    }
    // CMD:SET_SPIKE_FILTER:<0|1>
    else if (strncmp(cmd, "CMD:SET_SPIKE_FILTER:", 21) == 0) {
        int sf = atoi(cmd + 21);
        cfg->spike_filter = (sf != 0) ? 1 : 0;
        filter_configure(flt, cfg->filter_type, cfg->filter_size, cfg->spike_filter);
        snprintf(tx_buf, sizeof(tx_buf), "RSP:OK:SPIKE_FILTER:%u\r\n", cfg->spike_filter);
        cdc_send_string(tx_buf);
    }
    // CMD:SET_CURVE:<режим>[,<выход25>,<выход50>,<выход75>].
    // Сначала проверяем профиль целиком. Старые клиенты передают только режим.
    else if (strncmp(cmd, "CMD:SET_CURVE:", 14) == 0) {
        const char *args = cmd + 14;
        if (args[0] < '0' || args[0] > '0' + CURVE_CUSTOM ||
            (args[1] != '\0' && args[1] != ',')) {
            cdc_send_string("RSP:ERR:CURVE\r\n");
            return;
        }
        if (args[1] == ',') {
            uint8_t points[3];
            if (!parse_points(args + 2, points)) {
                cdc_send_string("RSP:ERR:CURVE_POINTS\r\n");
                return;
            }
            memcpy(cfg->curve_points, points, sizeof(points));
        }
        cfg->curve_type = (uint8_t)(args[0] - '0');
        snprintf(tx_buf, sizeof(tx_buf), "RSP:OK:CURVE:%s\r\n", args);
        cdc_send_string(tx_buf);
    }
    // CMD:SET_INVERT:<value> (0 или 1)
    else if (strncmp(cmd, "CMD:SET_INVERT:", 15) == 0) {
        int inv = atoi(cmd + 15);
        cfg->inverted = (inv != 0) ? 1 : 0;
        snprintf(tx_buf, sizeof(tx_buf), "RSP:OK:INVERT:%u\r\n", cfg->inverted);
        cdc_send_string(tx_buf);
    }
    else if (strncmp(cmd, "CMD:SET_SAMPLE_RATE:", 20) == 0) {
        const char *arg = cmd + 20;
        char *end;
        unsigned long rate = strtoul(arg, &end, 10);
        unsigned index = 0;
        while (index < 7 && pedal_sample_rates[index] != rate) index++;
        if (*arg < '0' || *arg > '9' || *end || index == 7) {
            cdc_send_string("RSP:ERR:SAMPLE_RATE\r\n");
        } else if (!pedal_set_sample_rate((uint8_t)index)) {
            cdc_send_string("RSP:ERR:ADC_OFFLINE\r\n");
        } else {
            cfg->sample_rate_index = (uint8_t)index;
            snprintf(tx_buf, sizeof(tx_buf), "RSP:OK:SAMPLE_RATE:%lu\r\n", rate);
            cdc_send_string(tx_buf);
        }
    }
    // CMD:SAVE
    else if (strcmp(cmd, "CMD:SAVE") == 0) {
        if (config_save(cfg)) {
            cdc_send_string("RSP:OK:SAVED\r\n");
        } else {
            cdc_send_string("RSP:ERR:SAVE_FAILED\r\n");
        }
    }
    // CMD:LOAD
    else if (strcmp(cmd, "CMD:LOAD") == 0) {
        pedal_config_t loaded;
        if (config_load(&loaded) && (loaded.sample_rate_index == cfg->sample_rate_index ||
                pedal_set_sample_rate(loaded.sample_rate_index))) {
            *cfg = loaded;
            filter_configure(flt, cfg->filter_type, cfg->filter_size, cfg->spike_filter);
            cdc_send_string("RSP:OK:LOADED\r\n");
        } else {
            cdc_send_string("RSP:ERR:LOAD_FAILED\r\n");
        }
    }
    // CMD:STREAM_ON
    else if (strcmp(cmd, "CMD:STREAM_ON") == 0) {
        protocol_stream_active = true;
        last_fault_ms = to_ms_since_boot(get_absolute_time()) - 500;
    }
    // CMD:STREAM_OFF
    else if (strcmp(cmd, "CMD:STREAM_OFF") == 0) {
        protocol_stream_active = false;
    }
    else {
        snprintf(tx_buf, sizeof(tx_buf), "RSP:ERR:UNKNOWN_CMD\r\n");
        cdc_send_string(tx_buf);
    }

}

void protocol_task(int32_t unfiltered_raw, int32_t filtered_raw, uint16_t current_force, bool adc_ok,
                   pedal_config_t *cfg, pedal_filter_t *flt) {
    // 1. Обработка входящих команд CDC
    while (tud_cdc_available()) {
        char ch = (char)tud_cdc_read_char();
        if (ch == '\n' || ch == '\r') {
            if (rx_index > 0) {
                rx_line[rx_index] = '\0';
                parse_command(rx_line, adc_ok, filtered_raw, current_force, cfg, flt);
                rx_index = 0;
            }
        } else {
            if (rx_index < RX_BUFFER_SIZE - 1) {
                rx_line[rx_index++] = ch;
            } else {
                rx_index = 0;
            }
        }
    }

    // 2. Потоковая передача телеметрии ~100 Гц: DAT:<filtered_raw>,<force>,<unfiltered_raw>
    if (protocol_stream_active && tud_cdc_connected()) {
        uint32_t now_ms = to_ms_since_boot(get_absolute_time());
        if (!adc_ok) {
            if (now_ms - last_fault_ms >= 500) {
                cdc_send_string("STA:ADC:OFFLINE\r\n");
                last_fault_ms = now_ms;
            }
            return;
        }
        if (now_ms - last_stream_time_ms >= 10) {
            last_stream_time_ms = now_ms;
            char stream_buf[80];
            int n = snprintf(stream_buf, sizeof(stream_buf), "DAT:%ld,%u,%ld\r\n",
                             (long)filtered_raw, (unsigned int)current_force, (long)unfiltered_raw);
            if (n > 0 && tud_cdc_write_available() >= (uint32_t)n) {
                tud_cdc_write(stream_buf, (uint32_t)n);
                tud_cdc_write_flush();
            }
        }
    }
}
