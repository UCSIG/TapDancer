/// @file ble_svc.cpp
///
/// @author UCSIG
/// @date September 14, 2024
#ifndef H_BLE_SVC
#define H_BLE_SVC

#include <bluefruit.h>
#include <stdbool.h>
#include <Adafruit_LittleFS.h>
#include "settings.h"

using namespace Adafruit_LittleFS_Namespace;

enum pairing_status {
    PAIRING_REQUEST,
    PAIRING_CONFIRMED,
    PAIRING_TIMEOUT,
    PAIRING_IDLE
};

// Initialization.
void ble_init(const char* ble_name, struct settings* settings_in);

// BLE connections.
void ble_disconnect_all(void);
void ble_clear_bonds(void);
/// Run the pairing confirmation prompt (leds, button). Non-blocking; call
/// every loop. @return true while the prompt owns the leds and buttons.
bool ble_pairing_process(void);
uint8_t ble_get_connected(void);
bool ble_is_connected(uint16_t conn_hdl);

/// Counter bumped on every connect, disconnect and secured connection.
uint32_t ble_connection_change_count(void);
uint8_t ble_get_address(uint8_t mac[6]);
uint16_t ble_get_max_mtu(void);
void ble_get_connection_info(uint16_t conn_handle, char central_name[64], ble_gap_addr_t* central_addr, bool* bonded);

// Ble advertising.
void ble_start_advertising(const char* ble_name);
void ble_restart_advertising(uint16_t timeout);
int8_t ble_get_tx_power(void);
bool ble_set_tx_power(int8_t power);

// BLE HID.
void ble_send_keyclick(hid_keyboard_report_t* keyboard_report);
void ble_send_keypress(hid_keyboard_report_t* keyboard_report, bool pressed);
void ble_release_key_all(void);
bool ble_keyboard_report_empty(hid_keyboard_report_t* keyboard_report);
bool ble_keyboard_report_is_consumer_key(hid_keyboard_report_t* keyboard_report);

// BLE BAS Battery.
void ble_notify_battery(uint8_t battery_level);

// BLE UART. Commands from several centrals are handled one line at a time;
// replies go to the sender of the line being processed.

/// Feed every complete received line (incl. its '\n') to @p digest. While a
/// line is digested, @ref ble_uart_reply_conn returns its sender.
void ble_uart_process(void (*digest)(char));

/// Sender of the command being processed, or BLE_CONN_HANDLE_INVALID when
/// none is (e.g. pushed events or USB serial commands).
uint16_t ble_uart_reply_conn(void);

/// @return true if @p conn_hdl is connected and receives keyboard reports.
bool ble_hid_enabled(uint16_t conn_hdl);

/// @return true if @p conn_hdl is connected and subscribed to UART notifications.
bool ble_uart_subscribed(uint16_t conn_hdl);

/// @return true if @p conn_hdl is subscribed and has sent a command during
/// this connection, i.e. an app is running there. Bonded centrals restore their
/// subscription on reconnect even without an app (e.g. a PC only using HID).
bool ble_uart_is_client(uint16_t conn_hdl);

/// Fill @p conn_hdls with up to @p max connections for which
/// @ref ble_uart_is_client holds. @return the number of handles written.
uint8_t ble_uart_clients(uint16_t* conn_hdls, uint8_t max);

/// Negotiated ATT MTU of @p conn_hdl, or 0 if not connected.
uint16_t ble_uart_mtu(uint16_t conn_hdl);

/// Send @p content to one connection. @return bytes accepted (0 on failure).
size_t ble_uart_write(uint16_t conn_hdl, const uint8_t* content, size_t len);

/* ------------------------------- UTILITIES+ ------------------------------- */
// Debug.
void ble_print_connected_devices(void);

/// Log interval, latency, MTU, data length and PHY of every connection.
void ble_print_link_params(void);
void ble_print_bond_list(void);

bool ble_bdata_skip_field(File* file);

#endif // H_BLE_SVC