/// @file hci_reason.h
///
/// Readable text for BLE HCI status codes, e.g. the reason of a disconnect.
#ifndef H_HCI_REASON
#define H_HCI_REASON

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// @return a short description of HCI status @p code, "unknown" if not listed.
const char* hci_reason_str(uint8_t code);

#ifdef __cplusplus
}
#endif

#endif // H_HCI_REASON
