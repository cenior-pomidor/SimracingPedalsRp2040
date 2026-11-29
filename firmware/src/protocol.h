#ifndef _PROTOCOL_H_
#define _PROTOCOL_H_

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "filter.h"

#ifdef __cplusplus
extern "C" {
#endif

// Apply ADC rate and restart its sample timing. Implemented by main.
bool pedal_set_sample_rate(uint8_t index);

// Инициализация модуля протокола
void protocol_init(void);

// Периодическая обработка команд CDC и потоковая отправка телеметрии
void protocol_task(int32_t unfiltered_raw, int32_t filtered_raw, uint16_t current_force, bool adc_ok,
                   pedal_config_t *cfg, pedal_filter_t *flt);

// Флаг активной потоковой передачи данных
extern bool protocol_stream_active;

#ifdef __cplusplus
}
#endif

#endif /* _PROTOCOL_H_ */
