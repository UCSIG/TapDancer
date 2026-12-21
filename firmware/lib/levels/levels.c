/// @file levels.c
#include "levels.h"

// Upper ADC bound (exclusive) of each config index, measured on the PCB.
static const uint16_t config_adc_thresholds[LEVELS_CONFIG_COUNT] =
    {306, 880, 1347, 1711, 2018, 2292, 2529, 2724, 2896, 3056, 3200, 3321, 3431, 3536, 3631, 4096};

uint8_t levels_config_from_adc(uint32_t reading) {
    for (uint8_t i = 0; i < LEVELS_CONFIG_COUNT; i++) {
        if (reading < config_adc_thresholds[i]) {
            return i;
        }
    }
    return 0;
}

uint8_t levels_battery_percent(float voltage_mv, float empty_mv, float full_mv) {
    if (voltage_mv <= empty_mv) {
        return 0;
    }
    if (voltage_mv >= full_mv) {
        return 100;
    }
    return (uint8_t)(100.0f * (voltage_mv - empty_mv) / (full_mv - empty_mv));
}
