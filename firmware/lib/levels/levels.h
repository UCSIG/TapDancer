/// @file levels.h
///
/// Convert analog readings into config indices and battery levels.
#ifndef H_LEVELS
#define H_LEVELS

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Number of configs the jumper resistor ladder can select.
#define LEVELS_CONFIG_COUNT 16

/// Config index (0..15) selected by the jumpers, from a 12-bit ADC reading of
/// the resistor ladder. Readings past the last threshold map to 0.
uint8_t levels_config_from_adc(uint32_t reading);

/// Battery level in percent, linear between @p empty_mv and @p full_mv and
/// clamped to 0..100.
uint8_t levels_battery_percent(float voltage_mv, float empty_mv, float full_mv);

#ifdef __cplusplus
}
#endif

#endif // H_LEVELS
