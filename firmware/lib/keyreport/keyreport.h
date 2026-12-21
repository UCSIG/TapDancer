/// @file keyreport.h
///
/// Combine the keys of several held buttons into one HID keyboard report.
#ifndef H_KEYREPORT
#define H_KEYREPORT

#include <stdbool.h>
#include <stdint.h>

#if __has_include(<class/hid/hid.h>)
#include <class/hid/hid.h>
#else
/// Host build: same layout as TinyUSB's boot keyboard report.
typedef struct {
    uint8_t modifier;
    uint8_t reserved;
    uint8_t keycode[6];
} hid_keyboard_report_t;
#endif

#ifdef __cplusplus
extern "C" {
#endif

/// Marker in keycode[5]: the report holds a consumer usage in keycode[0..1].
#define KEYREPORT_CONSUMER_MARKER 0xFF

/// Add the modifiers and keys of @p keys to @p report. Keys go into free
/// slots; when all six are taken, the rest are dropped.
void keyreport_add(hid_keyboard_report_t* report, const hid_keyboard_report_t* keys);

/// Remove one occurrence of each key of @p keys and its modifiers from
/// @p report. The remaining keys are kept packed at the front.
void keyreport_remove(hid_keyboard_report_t* report, const hid_keyboard_report_t* keys);

/// @return true if neither a modifier nor a key is set.
bool keyreport_is_empty(const hid_keyboard_report_t* report);

/// @return true if @p report holds a consumer usage (media key).
bool keyreport_is_consumer(const hid_keyboard_report_t* report);

/// Consumer usage code stored in a consumer @p report.
uint16_t keyreport_consumer_usage(const hid_keyboard_report_t* report);

#ifdef __cplusplus
}
#endif

#endif // H_KEYREPORT
