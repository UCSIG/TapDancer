/// @file keyreport.c
#include "keyreport.h"

#define KEY_SLOTS 6

_Static_assert(sizeof(hid_keyboard_report_t) == 8, "boot keyboard report is 8 bytes");

void keyreport_add(hid_keyboard_report_t* report, const hid_keyboard_report_t* keys) {
    report->modifier |= keys->modifier;

    int slot = 0;
    for (int k = 0; k < KEY_SLOTS; k++) {
        if (keys->keycode[k] == 0) {
            continue;
        }
        while (slot < KEY_SLOTS && report->keycode[slot] != 0) {
            slot++;
        }
        if (slot == KEY_SLOTS) {
            return;
        }
        report->keycode[slot] = keys->keycode[k];
    }
}

void keyreport_remove(hid_keyboard_report_t* report, const hid_keyboard_report_t* keys) {
    report->modifier &= (uint8_t)~keys->modifier;

    for (int k = 0; k < KEY_SLOTS; k++) {
        if (keys->keycode[k] == 0) {
            continue;
        }
        for (int slot = 0; slot < KEY_SLOTS; slot++) {
            if (report->keycode[slot] == keys->keycode[k]) {
                report->keycode[slot] = 0;
                break;
            }
        }
    }

    // Close the gaps so the remaining keys stay at the front.
    int packed = 0;
    for (int slot = 0; slot < KEY_SLOTS; slot++) {
        if (report->keycode[slot] != 0) {
            report->keycode[packed++] = report->keycode[slot];
        }
    }
    while (packed < KEY_SLOTS) {
        report->keycode[packed++] = 0;
    }
}

bool keyreport_is_empty(const hid_keyboard_report_t* report) {
    if (report->modifier != 0) {
        return false;
    }
    for (int slot = 0; slot < KEY_SLOTS; slot++) {
        if (report->keycode[slot] != 0) {
            return false;
        }
    }
    return true;
}

bool keyreport_is_consumer(const hid_keyboard_report_t* report) {
    return report->keycode[5] == KEYREPORT_CONSUMER_MARKER;
}

uint16_t keyreport_consumer_usage(const hid_keyboard_report_t* report) {
    return (uint16_t)((report->keycode[0] << 8) | report->keycode[1]);
}
