/// @file ble_svc.cpp
///
/// @author UCSIG
/// @date September 14, 2024
#include "main.h"
#include "debug.h"
#include "ble_svc.h"
#include "settings.h"
#include "soft_timer.h"
#include <bluefruit.h>
#include <Adafruit_LittleFS.h>
#include <InternalFileSystem.h>
using namespace Adafruit_LittleFS_Namespace;

#define MODULE_NAME "[BLE ] "

/* --------------------------------- GLOBALS -------------------------------- */
// Ble service objects.
static BLEDis bledis;

// Exposes whether a central receives keyboard reports.
class BLEHidTapDancer : public BLEHidAdafruit {
public:
    bool keyboardEnabled(uint16_t conn_hdl) {
        return (_chr_inputs != NULL && _chr_inputs[0].notifyEnabled(conn_hdl)) ||
               (_chr_boot_keyboard_input != NULL && _chr_boot_keyboard_input->notifyEnabled(conn_hdl));
    }

    // Call after begin().
    void setKeyboardCccdCallback(BLECharacteristic::write_cccd_cb_t cb) {
        if (_chr_inputs != NULL)
            _chr_inputs[0].setCccdWriteCallback(cb);
        if (_chr_boot_keyboard_input != NULL)
            _chr_boot_keyboard_input->setCccdWriteCallback(cb);
    }
};
static BLEHidTapDancer blehid;
static void hid_cccd_cb(uint16_t conn_hdl, BLECharacteristic* chr, uint16_t value);
static BLEDfu bledfu;
static BLEUart bleuart;
static BLEBas blebas;

// Settings object.
static struct settings* settings;

// Pairing handshake: set by the callback task, resolved by the main loop.
static volatile enum pairing_status g_pairing_state = PAIRING_IDLE;

// UART routing. Several centrals can be connected at once, so incoming bytes
// are assembled into lines per connection (in the Bluefruit callback task).
// Pairing prompt blink timing.
#define PAIRING_BLINK_ASK_MS     120
#define PAIRING_BLINK_CONFIRM_MS 60
#define PAIRING_CONFIRM_TOGGLES  8

#define UART_RX_LINE_LEN  128 ///< Longer lines are truncated (the parser takes 64).
#define UART_RX_QUEUE_LEN 8   ///< Complete lines waiting for the main loop.
struct uart_rx_line {
    uint16_t conn_hdl;
    uint16_t len;
    char data[UART_RX_LINE_LEN];
};

// Partial lines per connection; only touched in the callback task.
static struct uart_rx_line g_uart_rx_partial[BLE_MAX_CONNECTION];

// Bumped on disconnect so a partial line of a previous connection with the
// same handle is dropped. g_uart_rx_epoch_seen is only touched in the callback task.
static volatile uint32_t g_uart_rx_epoch[BLE_MAX_CONNECTION];
static uint32_t g_uart_rx_epoch_seen[BLE_MAX_CONNECTION];

// epoch + 1 of the connection that last sent UART data (0: never). A bonded
// central restores its UART subscription on every reconnect even with no app
// running (e.g. a PC that only uses HID), so only connections that sent a
// command count as apps and get pushed messages.
static volatile uint32_t g_uart_client_epoch[BLE_MAX_CONNECTION];
static QueueHandle_t g_uart_rx_queue = NULL;

// Bumped on every connect, disconnect and secured connection, so the main loop
// can tell the apps about the changed connection list.
static volatile uint32_t g_conn_change_count = 0;

// Sender of the line being processed by the main loop, or invalid.
static uint16_t g_uart_reply_conn = BLE_CONN_HANDLE_INVALID;

// Keypress handling.
static hid_keyboard_report_t g_keyboard_report;

/* -------------------------------- FUNCTIONS ------------------------------- */
static void ble_release_key(uint16_t conn_hdl);
static void ble_add_key_to_report(hid_keyboard_report_t* keyboard_report);
static void ble_remove_key_from_report(hid_keyboard_report_t* keyboard_report);

/* -------------------------------- CALLBACKS ------------------------------- */
static void ble_connect_cb(uint16_t conn_handle);
static void ble_disconnect_cb(uint16_t conn_handle, uint8_t reason);
static bool ble_pair_passkey_cb(uint16_t conn_hdl, uint8_t const passkey[6], bool match_request);
static void ble_pair_passkey_req_cb(uint16_t conn_hdl, uint8_t passkey[6]);
static void ble_pair_complete_cb(uint16_t conn_hdl, uint8_t auth_status);
static void ble_secured_conn_cb(uint16_t conn_hdl);
static void ble_stop_advertising_cb(void);
static void uart_notify_cb(uint16_t conn_hdl, bool enabled);
static void uart_rx_cb(uint16_t conn_hdl);

void ble_init(const char* ble_name, struct settings* settings_in) {
    // Store pointer to main settings locally.
    settings = settings_in;

    // General ble initializations.
    Bluefruit.autoConnLed(false);

    // Event length (1.25 ms units) is the radio time reserved per connection and connection interval (11.25 ms).
    Bluefruit.configPrphConn(247, BLE_EVENT_LENGTH, BLE_HVN_QUEUE_SIZE, BLE_GATTC_WRITE_CMD_TX_QUEUE_SIZE_DEFAULT);
    Bluefruit.setTxPower(settings->ble_config.tx_power); // Check bluefruit.h for supported values
    if (!Bluefruit.begin(DEFAULT_BLE_MAX_CONNECTIONS, 0)) {
        LOGE(MODULE_NAME, "Bluefruit.begin() failed!");
    }

    // Peripheral stuff.
    /* Set connection interval (min, max) to your perferred value.
    * @note: It is already set by BLEHidAdafruit::begin() to 11.25ms - 15ms
    * min = 9*1.25=11.25 ms, max = 12*1.25= 15 ms 
    */
    /* Bluefruit.Periph.setConnInterval(9, 12); */
    Bluefruit.Periph.setConnSupervisionTimeoutMS(BLE_SUPERVISION_TIMEOUT_MS);
    Bluefruit.Periph.setConnectCallback(ble_connect_cb);
    Bluefruit.Periph.setDisconnectCallback(ble_disconnect_cb);

    // Configure and Start Device Information Service
    bledis.setModel(BLE_NAME);
    bledis.setManufacturer(BLE_DEVICE_MANUFACTURER);
    bledis.setSoftwareRev(SOFTWARE_VERSION);
    bledis.setHardwareRev(HARDWARE_REVISION);
    bledis.begin();

    /* Start BLE HID
    *  @note: Apple requires BLE device must have min connection interval >= 20m
    * ( The smaller the connection interval the faster we could send data).
    * However for HID and MIDI device, Apple could accept min connection interval 
    * up to 11.25 ms. Therefore BLEHidAdafruit::begin() will try to set the min and max
    * connection interval to 11.25  ms and 15 ms respectively for best performance.
    */

    // Important security stuff.
    blehid.setPermission(SECMODE_ENC_WITH_MITM, SECMODE_ENC_WITH_MITM);
    Bluefruit.Security.setIOCaps(true, true, false);
    Bluefruit.Security.setPairPasskeyCallback(&ble_pair_passkey_cb);
    Bluefruit.Security.setPairPasskeyRequestCallback(&ble_pair_passkey_req_cb);
    Bluefruit.Security.setPairCompleteCallback(&ble_pair_complete_cb);
    Bluefruit.Security.setSecuredCallback(&ble_secured_conn_cb);

    // Find out when the central enables notifications on these characteristics.
    bleuart.setNotifyCallback(uart_notify_cb);

    // Assemble incoming UART data per connection (see uart_rx_cb).
    g_uart_rx_queue = xQueueCreate(UART_RX_QUEUE_LEN, sizeof(struct uart_rx_line));
    bleuart.setRxCallback(uart_rx_cb);

    // Start BLE HID service.
    blehid.begin();
    blehid.setKeyboardCccdCallback(hid_cccd_cb);

    // Set up ble ota updates.
    bledfu.begin();

    // Configure and Start BLE Uart Service
    bleuart.begin();

    // Start BLE Battery Service
    blebas.begin();

    // Set up and start advertising.
    ble_start_advertising(ble_name);
}

static void uart_notify_cb(uint16_t conn_hdl, bool enabled) {
    LOGD(MODULE_NAME, "[%lu] UART notifications %s", conn_hdl, enabled ? "enabled" : "disabled");
}

/// Runs in the Bluefruit callback task right after one write of @p conn_hdl
/// was put into the shared RX FIFO, so everything in the FIFO is from it.
static void uart_rx_cb(uint16_t conn_hdl) {
    if (conn_hdl >= BLE_MAX_CONNECTION || g_uart_rx_queue == NULL) {
        while (bleuart.available()) {
            bleuart.read();
        }
        return;
    }

    struct uart_rx_line* line = &g_uart_rx_partial[conn_hdl];
    uint32_t epoch = g_uart_rx_epoch[conn_hdl];
    if (g_uart_rx_epoch_seen[conn_hdl] != epoch) {
        g_uart_rx_epoch_seen[conn_hdl] = epoch;
        line->len = 0;
    }

    // Becoming an app client changes the connection list.
    if (g_uart_client_epoch[conn_hdl] != epoch + 1) {
        g_conn_change_count++;
    }
    g_uart_client_epoch[conn_hdl] = epoch + 1;

    while (bleuart.available()) {
        char ch = (char)bleuart.read();
        if (ch == '\n') {
            line->conn_hdl = conn_hdl;
            if (xQueueSend(g_uart_rx_queue, line, 0) != pdTRUE) {
                LOGW(MODULE_NAME, "[%u] UART RX queue full, command dropped", conn_hdl);
            }
            line->len = 0;
        } else if (line->len < UART_RX_LINE_LEN) {
            line->data[line->len++] = ch;
        }
    }
}

void ble_connect_cb(uint16_t conn_handle) {
    Bluefruit.Advertising.stop();

    BLEConnection* connection = Bluefruit.Connection(conn_handle);
    if (connection == NULL) {
        LOGW(MODULE_NAME, "[%lu] Connect callback with no connection object", conn_handle);
        return;
    }

    char central_name[64] = {0};
    connection->getPeerName(central_name, sizeof(central_name));
    // Supervision timeout: 10 ms unit.
    connection->requestConnectionParameter(9, 2, BLE_SUPERVISION_TIMEOUT_MS / 10);

    LOGI(MODULE_NAME, "[%lu] Connected to %s", conn_handle, central_name);
    g_conn_change_count++;
    if (ble_get_connected() < settings->ble_config.max_connections) {
        ble_restart_advertising(0);
    }
}

// Keyboard reports enabled/disabled changes the connection list.
static void hid_cccd_cb(uint16_t conn_hdl, BLECharacteristic* chr, uint16_t value) {
    (void)conn_hdl;
    (void)chr;
    (void)value;
    g_conn_change_count++;
}

void ble_restart_advertising(uint16_t timeout) {
    LOGD(MODULE_NAME, "Restarting advertising with %us timeout", timeout);

    Bluefruit.Advertising.start(timeout);
}

void ble_disconnect_cb(uint16_t conn_handle, uint8_t reason) {
    LOGI(MODULE_NAME, "[%lu] Disconnected, reason = 0x%02X", conn_handle, reason);

    // Drop any partial UART line of this connection.
    if (conn_handle < BLE_MAX_CONNECTION) {
        g_uart_rx_epoch[conn_handle]++;
    }
    g_conn_change_count++;

    ble_restart_advertising(0);
}

bool ble_pair_passkey_cb(uint16_t conn_hdl, uint8_t const passkey[6], bool match_request) {
    g_pairing_state = PAIRING_REQUEST;
    LOGD(MODULE_NAME, "[%lu] Pair passkey callback", conn_hdl);

    LOGND(MODULE_NAME, "Passkey: ");
    for (int key = 0; key < 6; key++) {
        LOGND("", "%u", passkey[key]);
    }
    LOGD("", "");
    LOGD(MODULE_NAME, "Match request: %u", match_request);

    // This deferred callback task waits while ble_pairing_process() in the main
    // loop asks the user and sets PAIRING_CONFIRMED or PAIRING_TIMEOUT. The main
    // loop keeps feeding the watchdog, so a hang there still resets the device.
    while (g_pairing_state == PAIRING_REQUEST) {
        delay(100);
    }

    LOGD(MODULE_NAME,
         "Pair passkey callback done - pairing %s",
         (g_pairing_state == PAIRING_CONFIRMED) ? "confirmed" : "timeout");

    // If set to true, the paring process is finished.
    return (g_pairing_state == PAIRING_CONFIRMED);
}

void ble_pair_passkey_req_cb(uint16_t conn_hdl, uint8_t passkey[6]) {
    LOGD(MODULE_NAME, "[%lu] Pair passkey request callback", conn_hdl);
    LOGND(MODULE_NAME, "Passkey: ");
    for (int key = 0; key < 6; key++) {
        LOGND("", "%02X", passkey[key]);
    }
    LOGD("", "");
}

void ble_pair_complete_cb(uint16_t conn_hdl, uint8_t auth_status) {
    LOGD(MODULE_NAME, "[%lu] Pairing complete callback", conn_hdl);
    LOGD(MODULE_NAME, "Authentication status: %u", auth_status);
}

void ble_secured_conn_cb(uint16_t conn_hdl) {
    LOGD(MODULE_NAME, "[%lu] Secured connestion callback", conn_hdl);

    // Bonding status changed.
    g_conn_change_count++;
}

void ble_stop_advertising_cb(void) {
    LOGD(MODULE_NAME, "Stop advertising callback");
}

uint8_t ble_get_connected(void) {
    return Bluefruit.connected();
}

bool ble_is_connected(uint16_t conn_hdl) {
    return Bluefruit.connected(conn_hdl);
}

uint32_t ble_connection_change_count(void) {
    return g_conn_change_count;
}

uint8_t ble_get_address(uint8_t mac[6]) {
    return Bluefruit.getAddr(mac);
}

int8_t ble_get_tx_power(void) {
    return Bluefruit.getTxPower();
}

bool ble_set_tx_power(int8_t power) {
    // Store the value. In this Bluefruit fork setTxPower() only caches it and
    // validates against the SoftDevice's supported levels; it does not push it
    // to the radio. We therefore also apply it to any live connection and
    // re-apply it to advertising (start() reads the stored value).
    if (!Bluefruit.setTxPower(power)) {
        LOGW(MODULE_NAME, "Rejected TX power: %d dBm (unsupported level)", power);
        return false;
    }

    // Apply immediately to every active connection.
    for (uint16_t conn_hdl = 0; conn_hdl < BLE_MAX_CONNECTION; conn_hdl++) {
        if (ble_is_connected(conn_hdl)) {
            Bluefruit.Connection(conn_hdl)->setTxPower(power);
        }
    }

    // Re-apply to advertising if it is currently running.
    if (Bluefruit.Advertising.isRunning()) {
        Bluefruit.Advertising.stop();
        Bluefruit.Advertising.start(0);
    }

    return true;
}

uint16_t ble_get_max_mtu(void) {
    return Bluefruit.getMaxMtu(BLE_GAP_ROLE_PERIPH);
}

void ble_start_advertising(const char* ble_name) {
    // There is enough room for the dev name in the advertising packet
    Bluefruit.setName(ble_name);
    Bluefruit.Advertising.addName();

    // Advertising packet (max 31 bytes, name can get chopped of).
    Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
    Bluefruit.Advertising.addAppearance(BLE_APPEARANCE_HID_KEYBOARD);

    // Get notified when advertising stops.
    Bluefruit.Advertising.setStopCallback(ble_stop_advertising_cb);

    // Include BLE HID service
    Bluefruit.Advertising.addService(blehid);

    // For recommended advertising interval
    // https : //developer.apple.com/library/content/qa/qa1931/_index.html
    Bluefruit.Advertising.restartOnDisconnect(false);
    Bluefruit.Advertising.setInterval(32, 32); // fast: 20ms, slow: 20ms, in unit of 0.625 ms
    Bluefruit.Advertising.setFastTimeout(BLE_FAST_ADVERTISING_TIMEOUT_S);
    Bluefruit.Advertising.start(0); // 0 = Don't stop advertising after n seconds
}

void ble_disconnect_all(void) {
    for (uint16_t conn_hdl = 0; conn_hdl < BLE_MAX_CONNECTION; conn_hdl++) {
        if (ble_is_connected(conn_hdl)) {
            Bluefruit.disconnect(conn_hdl);
        }
    }

    soft_timer_t timer_disconnect;
    timer_set_relative_ms(&timer_disconnect, 2000);
    while (ble_get_connected() != 0) {
        watchdog_feed();
        if (timer_is_expired(&timer_disconnect)) {
            LOGW(MODULE_NAME, "Disconnection timeout!");
            break;
        }
        yield();
    }
}

void ble_clear_bonds(void) {
    Bluefruit.Periph.clearBonds();
}

static void ble_add_key_to_report(hid_keyboard_report_t* keyboard_report) {
    // Set modifier bits.
    g_keyboard_report.modifier |= keyboard_report->modifier;

    // Add to global keycodes.
    int input_idx = 0;
    for (int i = 0; i < 6; i++) {
        if (g_keyboard_report.keycode[i] == 0) {
            g_keyboard_report.keycode[i] = keyboard_report->keycode[input_idx];
            input_idx++;
        }
    }
}

static void ble_remove_key_from_report(hid_keyboard_report_t* keyboard_report) {
    // Clear modifier bits.
    g_keyboard_report.modifier &= ~keyboard_report->modifier;

    // Remove from global keycodes.1
    int input_idx = 0;
    for (int i = 0; i < 6; i++) {
        if (g_keyboard_report.keycode[i] == keyboard_report->keycode[input_idx]) {
            g_keyboard_report.keycode[i] = 0;
            input_idx++;
        }
    }

    // It isn't ideal to have zeros as gaps in the array.
    // Remove them here.
    uint8_t keycode_temp[6] = {0};
    int keycode_temp_idx = 0;
    for (int i = 0; i < 6; i++) {
        // Copy non-zero values to temp array.
        if (g_keyboard_report.keycode[i] != 0) {
            keycode_temp[keycode_temp_idx] = g_keyboard_report.keycode[i];
            keycode_temp_idx++;
        }
    }

    // Copy back to the original array
    for (int i = 0; i < 6; i++) {
        g_keyboard_report.keycode[i] = keycode_temp[i];
    }
}

void ble_send_keyclick(hid_keyboard_report_t* keyboard_report) {
    ble_send_keypress(keyboard_report, true);
    delay(20);

    // Release key.
    for (int i = 0; i < BLE_REPEAT_KEY_RELEASE; i++) {
        ble_send_keypress(keyboard_report, false);
    }
}

void ble_send_keypress(hid_keyboard_report_t* keyboard_report, bool pressed) {
    // Add keys to keyboard report.
    if (pressed) {
        ble_add_key_to_report(keyboard_report);
    } else {
        ble_remove_key_from_report(keyboard_report);
    }

    // Send keyboard report.
    bool consumer_key = ble_keyboard_report_is_consumer_key(keyboard_report);
    uint16_t usage_code = (g_keyboard_report.keycode[0] << 8) | g_keyboard_report.keycode[1];
    for (uint16_t conn_hdl = 0; conn_hdl < BLE_MAX_CONNECTION; conn_hdl++) {
        if (!ble_is_connected(conn_hdl)) {
            continue;
        }
        if (consumer_key) {
            blehid.consumerReport(conn_hdl, usage_code);
        } else {
            blehid.keyboardReport(conn_hdl, g_keyboard_report.modifier, g_keyboard_report.keycode);
        }
    }

    if (consumer_key) {
        LOGT(MODULE_NAME, "Consumer Key: %04X", usage_code);

    } else {
        LOGNT(MODULE_NAME, "Keys: mod.: 0x%02X, keys: ", g_keyboard_report.modifier);
        for (int i = 0; i < 6; i++) {
            LOGNT("", "%02X", g_keyboard_report.keycode[i]);
        }
        LOGT("", "");
    }
}

static void ble_release_key(uint16_t conn_hdl) {
    blehid.keyRelease(conn_hdl);
}

void ble_release_key_all(void) {
    LOGT(MODULE_NAME, "Releasing all keys");
    varclr(&g_keyboard_report);

    for (uint16_t conn_hdl = 0; conn_hdl < BLE_MAX_CONNECTION; conn_hdl++) {
        if (!ble_is_connected(conn_hdl)) {
            continue;
        }
        ble_release_key(conn_hdl);
    }
}

bool ble_keyboard_report_empty(hid_keyboard_report_t* keyboard_report) {
    bool keyboard_report_empty = true;

    // Check if the modifier is zero.
    if (keyboard_report->modifier != 0) {
        keyboard_report_empty = false;
    }

    // Check if the keycodes are all zero.
    for (int i = 0; i < 6; i++) {
        if (keyboard_report->keycode[i] != 0) {
            keyboard_report_empty = false;
        }
    }

    return keyboard_report_empty;
}

bool ble_keyboard_report_is_consumer_key(hid_keyboard_report_t* keyboard_report) {
    return (keyboard_report->keycode[5] == KEYCODE_CONSUMER_KEY);
}

bool ble_pairing_process(void) {
    enum phase { IDLE, ASK, CONFIRMED };
    static enum phase phase = IDLE;
    static bool released = false;
    static bool toggle = false;
    static uint8_t confirm_toggles = 0;
    static soft_timer_t timer_timeout;
    static soft_timer_t timer_blink;

    if (phase == IDLE) {
        if (g_pairing_state != PAIRING_REQUEST) {
            return false;
        }
        LOGI(MODULE_NAME, "Handling pairing request.");
        phase = ASK;
        released = false;
        toggle = true;
        timer_set_relative_s(&timer_timeout, BLE_PAIRING_CONFIRMATION_TIMEOUT_S);
        timer_set_relative_ms(&timer_blink, 0);
    }

    if (phase == ASK) {
        if (timer_is_expired(&timer_timeout)) {
            g_pairing_state = PAIRING_TIMEOUT;
            leds_enable(false);
            phase = IDLE;
            return false;
        }

        // A press only counts once all buttons were released.
        if (!released && !any_button_pressed()) {
            released = true;
        } else if (released && any_button_pressed()) {
            g_pairing_state = PAIRING_CONFIRMED;
            phase = CONFIRMED;
            confirm_toggles = 0;
            toggle = true;
            leds_enable(false);
            timer_set_relative_ms(&timer_blink, PAIRING_BLINK_ASK_MS);
            return true;
        }

        if (timer_is_expired(&timer_blink)) {
            leds_enable(toggle);
            toggle = !toggle;
            timer_set_relative_ms(&timer_blink, PAIRING_BLINK_ASK_MS);
        }
        return true;
    }

    // Confirmed: fast blink, then done.
    if (timer_is_expired(&timer_blink)) {
        if (confirm_toggles >= PAIRING_CONFIRM_TOGGLES) {
            leds_enable(false);
            phase = IDLE;
            return false;
        }
        leds_enable(toggle);
        toggle = !toggle;
        confirm_toggles++;
        timer_set_relative_ms(&timer_blink, PAIRING_BLINK_CONFIRM_MS);
    }
    return true;
}

bool ble_bdata_skip_field(File* file) {
    int len = file->read();
    VERIFY(len > 0);

    file->seek(len + file->position());
    return true;
}

void ble_notify_battery(uint8_t battery_level) {
    // blebas.notify(level) only reaches the most recent connection.
    for (uint16_t conn_hdl = 0; conn_hdl < BLE_MAX_CONNECTION; conn_hdl++) {
        if (ble_is_connected(conn_hdl)) {
            blebas.notify(conn_hdl, battery_level);
        }
    }
}

void ble_uart_process(void (*digest)(char)) {
    if (g_uart_rx_queue == NULL) {
        return;
    }
    struct uart_rx_line line;
    while (xQueueReceive(g_uart_rx_queue, &line, 0) == pdTRUE) {
        g_uart_reply_conn = line.conn_hdl;
        for (uint16_t i = 0; i < line.len; i++) {
            digest(line.data[i]);
        }
        digest('\n');
        g_uart_reply_conn = BLE_CONN_HANDLE_INVALID;
    }
}

uint16_t ble_uart_reply_conn(void) {
    return g_uart_reply_conn;
}

bool ble_hid_enabled(uint16_t conn_hdl) {
    return conn_hdl < BLE_MAX_CONNECTION && ble_is_connected(conn_hdl) && blehid.keyboardEnabled(conn_hdl);
}

bool ble_uart_subscribed(uint16_t conn_hdl) {
    return conn_hdl < BLE_MAX_CONNECTION && ble_is_connected(conn_hdl) && bleuart.notifyEnabled(conn_hdl);
}

bool ble_uart_is_client(uint16_t conn_hdl) {
    return ble_uart_subscribed(conn_hdl) && g_uart_client_epoch[conn_hdl] == g_uart_rx_epoch[conn_hdl] + 1;
}

uint8_t ble_uart_clients(uint16_t* conn_hdls, uint8_t max) {
    uint8_t count = 0;
    for (uint16_t conn_hdl = 0; conn_hdl < BLE_MAX_CONNECTION && count < max; conn_hdl++) {
        if (ble_uart_is_client(conn_hdl)) {
            conn_hdls[count++] = conn_hdl;
        }
    }
    return count;
}

uint16_t ble_uart_mtu(uint16_t conn_hdl) {
    BLEConnection* connection = Bluefruit.Connection(conn_hdl);
    return connection ? connection->getMtu() : 0;
}

size_t ble_uart_write(uint16_t conn_hdl, const uint8_t* content, size_t len) {
    return bleuart.write(conn_hdl, content, len);
}

void ble_print_connected_devices(void) {
    LOGI(MODULE_NAME, "Connected devices:");
    char central_name[64] = {0};
    for (uint16_t conn_hdl = 0; conn_hdl < BLE_MAX_CONNECTION; conn_hdl++) {
        if (!ble_is_connected(conn_hdl)) {
            continue;
        }
        Bluefruit.Connection(conn_hdl)->getPeerName(central_name, sizeof(central_name));
        LOGI(MODULE_NAME, "  [%u] %s", conn_hdl, central_name);
    }
}

void ble_print_link_params(void) {
    for (uint16_t conn_hdl = 0; conn_hdl < BLE_MAX_CONNECTION; conn_hdl++) {
        if (!ble_is_connected(conn_hdl)) {
            continue;
        }
        BLEConnection* c = Bluefruit.Connection(conn_hdl);
        uint16_t interval = c->getConnectionInterval(); // 1.25 ms units
        LOGW(MODULE_NAME,
             "  [%u] interval %u.%02u ms, latency %u, MTU %u, data length %u, PHY %u, UART %s%s",
             conn_hdl,
             (interval * 125) / 100,
             (interval * 125) % 100,
             c->getSlaveLatency(),
             c->getMtu(),
             c->getDataLength(),
             c->getPHY(),
             ble_uart_subscribed(conn_hdl) ? "subscribed" : "no",
             ble_uart_is_client(conn_hdl) ? ", app" : "");
    }
}

void ble_print_bond_list(void) {
    char const* dpath = BOND_DIR_PRPH;

    File dir(dpath, FILE_O_READ, InternalFS);
    File file(InternalFS);

    uint8_t device_count = 0;
    LOGI(MODULE_NAME, "Bonded devices:");
    while ((file = dir.openNextFile(FILE_O_READ))) {
        if (!file.isDirectory() && ble_bdata_skip_field(&file)) {
            int len = file.read();
            if (len > 0) {
                // Fixed buffer instead of a VLA sized by an untrusted file byte.
                // Clamp the read and always null-terminate before printing with %s.
                char devname[64] = {0};
                if (len > (int)sizeof(devname) - 1) {
                    len = sizeof(devname) - 1;
                }
                file.read(devname, len);
                devname[len] = '\0';

                LOGI(MODULE_NAME, "  [%d] %s: %s (%lu bytes)", device_count++, devname, file.name(), file.size());
            }
        }
        file.close();
    }
    file.close();
    dir.close();
}

void ble_get_connection_info(uint16_t conn_handle, char central_name[64], ble_gap_addr_t* central_addr, bool* bonded) {
    BLEConnection* connection = Bluefruit.Connection(conn_handle);
    if (connection == NULL) {
        central_name[0] = '\0';
        memset(central_addr, 0, sizeof(*central_addr));
        *bonded = false;
        return;
    }
    connection->getPeerName(central_name, 64);
    *central_addr = connection->getPeerAddr();
    *bonded = connection->bonded();
}
