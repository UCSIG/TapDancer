/// @file ble_reason.h
///
/// Readable text for BLE status codes in the log.
#ifndef H_BLE_REASON
#define H_BLE_REASON

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// @return a short description of HCI status @p code (e.g. a disconnect reason), "unknown" if not listed.
const char* ble_hci_reason_str(uint8_t code);

/// @return a short description of pairing status @p code (BLE_GAP_SEC_STATUS_*), "unknown" if not listed.
const char* ble_pairing_status_str(uint8_t code);

#ifdef __cplusplus
}
#endif

#endif // H_BLE_REASON
