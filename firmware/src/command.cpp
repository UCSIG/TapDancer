/// @file command.cpp
///
/// Binary command interface over BLE UART (and USB serial for debugging).
/// The frame format is defined in proto.h; payloads are documented per opcode
/// in PROTOCOL.md. Every request gets one response with a status byte.
///
/// @author UCSIG
/// @date September 19, 2024
#include <Arduino.h>
#include "main.h"
#include "command.h"
#include "debug.h"
#include "ble_svc.h"
#include "settings.h"
#include "proto.h"
#include <Adafruit_LittleFS.h>
#include <InternalFileSystem.h>
using namespace Adafruit_LittleFS_Namespace;

#define MODULE_NAME "[CMD ] "

/* ---------------------------------- TYPES --------------------------------- */
/// Deferred operations, as bit flags so several can be pending at once.
/// Handlers only request them; the main loop runs them while no button is
/// held, so a slow flash write never delays a key press. Operations that end
/// in a reset or power off run after their response has been sent.
enum cmd_task_flags {
    CMD_TASK_FLUSH = 1 << 0,         ///< Write the saved settings to flash.
    CMD_TASK_RESTART_ADV = 1 << 1,   ///< Restart advertising with @ref g_adv_timeout_s.
    CMD_TASK_RESET = 1 << 2,         ///< Write the saved settings to flash and reset.
    CMD_TASK_FACTORY_RESET = 1 << 3, ///< Wipe settings and bonds and reset.
    CMD_TASK_POWER_OFF = 1 << 4,     ///< Turn the device off.
};

/// Handles the payload of one request; may append response data to @p w.
/// @return a @ref proto_status; on failure the appended data is discarded.
typedef uint8_t (*cmd_handler_t)(struct proto_reader* r, struct proto_writer* w);

/* --------------------------------- GLOBALS -------------------------------- */
// Settings object.
static struct settings* settings;

// One config entry of GET_CFGS / PUSH_CFGS (see PROTOCOL.md).
#define CMD_CFG_ENTRY_LEN                                                                                              \
    (1 + 1 + 4 + 1 + (MAX_CONFIG_NAME_LEN - 1) + BUTTON_NUM * (2 + 2 + CLICK_NUM * PROTO_KEY_REPORT_LEN))
// The largest frame: GET_CFGS response with every config in use.
#define CMD_TX_BUF_LEN (PROTO_HEADER_LEN + 1 + 5 + CONFIG_NUM * CMD_CFG_ENTRY_LEN)
static uint8_t g_tx_buf[CMD_TX_BUF_LEN];

// USB serial frames.
static struct proto_rx g_serial_rx;

// Pending deferred operations (@ref cmd_task_flags). Commands are parsed in
// the main loop, so no locking is needed.
static uint8_t g_pending_tasks = 0;
static uint16_t g_adv_timeout_s = 0;

// Multi-app sync: after config changes, the configurations are pushed to the
// other connected apps once no further change came in for this long.
#define CMD_SYNC_DELAY_MS 300
struct cmd_sync {
    bool pending;       ///< Changes not yet pushed.
    uint16_t skip_conn; ///< Sender of the changes, or invalid to push to everyone.
    uint32_t due_ms;    ///< millis() at which to push.
};
static struct cmd_sync g_sync = {.pending = false, .skip_conn = BLE_CONN_HANDLE_INVALID, .due_ms = 0};

// Connection list sync.
#define CMD_CONS_SYNC_DELAY_MS 1000
struct cmd_cons_sync {
    uint32_t seen_count; ///< ble_connection_change_count() already handled.
    bool pending;        ///< Changes not yet pushed.
    uint32_t due_ms;     ///< millis() at which to push.
};
static struct cmd_cons_sync g_cons_sync = {.seen_count = 0, .pending = false, .due_ms = 0};

// Connection pushed messages skip (the app that made the synced changes).
static uint16_t g_send_skip_conn = BLE_CONN_HANDLE_INVALID;

/* -------------------------------- FUNCTIONS ------------------------------- */
static void cmd_request_task(enum cmd_task_flags task);
static void cmd_request_sync(void);

/// Append the settings block of GET_CFGS / PUSH_CFGS.
static void cmd_put_configurations(struct proto_writer* w);

/// Append the connection list of GET_CONS / PUSH_CONS; ME marks @p self.
static void cmd_put_connections(struct proto_writer* w, uint16_t self);

/// Send a push frame with a short @p payload to all apps.
static void cmd_push(uint8_t op, const uint8_t* payload, size_t len);

/// Send a finished frame: to the sender of the request being processed, or
/// to all subscribed apps for pushes.
static void cmd_send_chunked(const uint8_t* buf, size_t len);

/// Send a frame in MTU-sized chunks to one connection.
static void cmd_send_chunked_to(uint16_t conn_hdl, const uint8_t* buf, size_t len);

/// Log a frame: op name and size, plus a hex dump at trace level.
static void cmd_log_frame(const char* dir, const uint8_t* frame, size_t len);

/* ---------------------------- HANDLER HELPERS ----------------------------- */
/// @return true if @p flags sets no bits outside @p allowed.
static bool cmd_flags_valid(uint8_t flags, uint8_t allowed) {
    return (flags & (uint8_t)~allowed) == 0;
}

/// Finish a setter: store the change as the saved state if requested.
static uint8_t cmd_setter_done(uint8_t flags) {
    if (flags & PROTO_FLAG_COMMIT) {
        settings_commit();
    }
    return PROTO_OK;
}

/* --------------------------------- DEVICE --------------------------------- */
static uint8_t cmd_blink(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    display_device_blink();
    return PROTO_OK;
}

static uint8_t cmd_auto_off_refresh(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    refresh_autooff_timer();
    return PROTO_OK;
}

static uint8_t cmd_delete_bonds(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    LOGD(MODULE_NAME, "Deleting bonding information");
    ble_clear_bonds();
    return PROTO_OK;
}

static uint8_t cmd_turn_off(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    cmd_request_task(CMD_TASK_POWER_OFF);
    return PROTO_OK;
}

static uint8_t cmd_save(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (!cmd_flags_valid(flags, PROTO_FLAG_FLASH)) {
        return PROTO_ERR_RANGE;
    }
    settings_commit();
    if (flags & PROTO_FLAG_FLASH) {
        cmd_request_task(CMD_TASK_FLUSH);
    }
    return PROTO_OK;
}

static uint8_t cmd_load(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    settings_revert();
    // Saved settings may use other click timings.
    init_button_behaviour();
    return PROTO_OK;
}

static uint8_t cmd_reset(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (!cmd_flags_valid(flags, PROTO_FLAG_COMMIT)) {
        return PROTO_ERR_RANGE;
    }
    cmd_setter_done(flags);
    cmd_request_task(CMD_TASK_RESET);
    return PROTO_OK;
}

static uint8_t cmd_factory_reset(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    cmd_request_task(CMD_TASK_FACTORY_RESET);
    return PROTO_OK;
}

static uint8_t cmd_start_adv(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    uint16_t timeout_s = proto_get_u16(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    g_adv_timeout_s = timeout_s;
    cmd_request_task(CMD_TASK_RESTART_ADV);
    return PROTO_OK;
}

/* -------------------------------- SETTINGS -------------------------------- */
static uint8_t cmd_set_cfg_idx(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    uint8_t cfg = proto_get_u8(r);
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (cfg >= CONFIG_NUM || !cmd_flags_valid(flags, PROTO_FLAG_COMMIT)) {
        return PROTO_ERR_RANGE;
    }

    settings->config_cur = cfg;
    set_current_config(cfg);
    // The new config may switch between direct and click mode.
    init_button_behaviour();
    return cmd_setter_done(flags);
}

static uint8_t cmd_set_max_cons(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    uint8_t max_connections = proto_get_u8(r);
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (max_connections < 1 || max_connections > BLE_MAX_CONNECTIONS_LIMIT ||
        !cmd_flags_valid(flags, PROTO_FLAG_COMMIT)) {
        return PROTO_ERR_RANGE;
    }

    settings->ble_config.max_connections = max_connections;
    return cmd_setter_done(flags);
}

static uint8_t cmd_set_tx_power(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    int8_t tx_power = proto_get_i8(r);
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    // Rejects unsupported dBm levels, leaving radio and settings unchanged.
    if (!cmd_flags_valid(flags, PROTO_FLAG_COMMIT) || !ble_set_tx_power(tx_power)) {
        return PROTO_ERR_RANGE;
    }

    settings->ble_config.tx_power = tx_power;
    return cmd_setter_done(flags);
}

static uint8_t cmd_set_auto_off(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    uint8_t cfg = proto_get_u8(r);
    uint32_t time_autooff_s = proto_get_u32(r);
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (cfg >= CONFIG_NUM || time_autooff_s > TIME_AUTOOFF_MAX_S || !cmd_flags_valid(flags, PROTO_FLAG_COMMIT)) {
        return PROTO_ERR_RANGE;
    }

    settings->configs[cfg].time_autooff_s = time_autooff_s;
    settings->configs[cfg].in_use = 1;
    return cmd_setter_done(flags);
}

static uint8_t cmd_set_name(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    char name[MAX_CONFIG_NAME_LEN];
    uint8_t cfg = proto_get_u8(r);
    proto_get_str(r, name, sizeof(name));
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (cfg >= CONFIG_NUM || !cmd_flags_valid(flags, PROTO_FLAG_COMMIT)) {
        return PROTO_ERR_RANGE;
    }

    strncpy(settings->configs[cfg].config_name, name, MAX_CONFIG_NAME_LEN);
    settings->configs[cfg].in_use = 1;
    return cmd_setter_done(flags);
}

static uint8_t cmd_set_btn_time(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    uint8_t cfg = proto_get_u8(r);
    uint8_t btn = proto_get_u8(r);
    uint16_t double_click_ms = proto_get_u16(r);
    uint16_t long_click_ms = proto_get_u16(r);
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (cfg >= CONFIG_NUM || btn >= BUTTON_NUM || double_click_ms > BUTTON_TIMING_MAX_MS ||
        long_click_ms > BUTTON_TIMING_MAX_MS || !cmd_flags_valid(flags, PROTO_FLAG_COMMIT)) {
        return PROTO_ERR_RANGE;
    }

    struct button_config* button = &settings->configs[cfg].button_configs[btn];
    button->timing_double_click_ms = double_click_ms;
    button->timing_long_click_ms = long_click_ms;
    settings->configs[cfg].in_use = 1;
    if (cfg == get_current_config()) {
        init_button_behaviour();
    }
    return cmd_setter_done(flags);
}

static uint8_t cmd_set_keys(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    uint8_t report[PROTO_KEY_REPORT_LEN];
    uint8_t cfg = proto_get_u8(r);
    uint8_t btn = proto_get_u8(r);
    uint8_t click = proto_get_u8(r);
    proto_get_bytes(r, report, sizeof(report));
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (cfg >= CONFIG_NUM || btn >= BUTTON_NUM || click >= CLICK_NUM || !cmd_flags_valid(flags, PROTO_FLAG_COMMIT)) {
        return PROTO_ERR_RANGE;
    }

    hid_keyboard_report_t* keys = &settings->configs[cfg].button_configs[btn].keycodes[click];
    keys->modifier = report[0];
    memcpy(keys->keycode, &report[1], sizeof(keys->keycode));
    settings->configs[cfg].in_use = 1;
    return cmd_setter_done(flags);
}

static uint8_t cmd_delete_cfg(struct proto_reader* r, struct proto_writer* w) {
    (void)w;
    uint8_t cfg = proto_get_u8(r);
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (cfg >= CONFIG_NUM || !cmd_flags_valid(flags, PROTO_FLAG_COMMIT)) {
        return PROTO_ERR_RANGE;
    }

    settings_reset_config(cfg);
    return cmd_setter_done(flags);
}

/* --------------------------------- GETTERS -------------------------------- */
static uint8_t cmd_get_info(struct proto_reader* r, struct proto_writer* w) {
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    proto_put_u8(w, PROTO_VERSION);
    proto_put_str(w, getMcuUniqueID(), UINT8_MAX);
    proto_put_str(w, getBootloaderVersion(), UINT8_MAX);
    proto_put_str(w, SOFTWARE_VERSION, UINT8_MAX);
    proto_put_str(w, HARDWARE_REVISION, UINT8_MAX);
    return PROTO_OK;
}

static uint8_t cmd_get_cfgs(struct proto_reader* r, struct proto_writer* w) {
    uint8_t flags = proto_get_u8(r);
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    if (!cmd_flags_valid(flags, PROTO_FLAG_REVERT)) {
        return PROTO_ERR_RANGE;
    }

    if (flags & PROTO_FLAG_REVERT) {
        settings_revert();
        init_button_behaviour();
    }
    cmd_put_configurations(w);
    return PROTO_OK;
}

static uint8_t cmd_get_bonds(struct proto_reader* r, struct proto_writer* w) {
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }

    size_t count_pos = w->len;
    uint8_t count = 0;
    proto_put_u8(w, 0);

    File dir(BOND_DIR_PRPH, FILE_O_READ, InternalFS);
    File file(InternalFS);
    while ((file = dir.openNextFile(FILE_O_READ))) {
        if (!file.isDirectory() && ble_bdata_skip_field(&file)) {
            int len = file.read();
            if (len > 0 && count < UINT8_MAX) {
                char devname[64] = {0};
                if (len > (int)sizeof(devname) - 1) {
                    len = sizeof(devname) - 1;
                }
                file.read(devname, len);
                proto_put_str(w, devname, sizeof(devname));
                proto_put_str(w, file.name(), UINT8_MAX);
                count++;
            }
        }
        file.close();
    }
    file.close();
    dir.close();

    if (!w->overflow) {
        w->buf[count_pos] = count;
    }
    return PROTO_OK;
}

static uint8_t cmd_get_cons(struct proto_reader* r, struct proto_writer* w) {
    if (!proto_reader_done(r)) {
        return PROTO_ERR_LEN;
    }
    cmd_put_connections(w, ble_uart_reply_conn());
    return PROTO_OK;
}

/* -------------------------------- DISPATCH -------------------------------- */
static const struct {
    uint8_t op;
    cmd_handler_t handler;
} g_handlers[] = {
    {PROTO_OP_BLINK, cmd_blink},
    {PROTO_OP_AUTO_OFF_REFRESH, cmd_auto_off_refresh},
    {PROTO_OP_DELETE_BONDS, cmd_delete_bonds},
    {PROTO_OP_TURN_OFF, cmd_turn_off},
    {PROTO_OP_SAVE, cmd_save},
    {PROTO_OP_LOAD, cmd_load},
    {PROTO_OP_RESET, cmd_reset},
    {PROTO_OP_FACTORY_RESET, cmd_factory_reset},
    {PROTO_OP_START_ADV, cmd_start_adv},
    {PROTO_OP_SET_CFG_IDX, cmd_set_cfg_idx},
    {PROTO_OP_SET_MAX_CONS, cmd_set_max_cons},
    {PROTO_OP_SET_TX_POWER, cmd_set_tx_power},
    {PROTO_OP_SET_AUTO_OFF, cmd_set_auto_off},
    {PROTO_OP_SET_NAME, cmd_set_name},
    {PROTO_OP_SET_BTN_TIME, cmd_set_btn_time},
    {PROTO_OP_SET_KEYS, cmd_set_keys},
    {PROTO_OP_DELETE_CFG, cmd_delete_cfg},
    {PROTO_OP_GET_INFO, cmd_get_info},
    {PROTO_OP_GET_CFGS, cmd_get_cfgs},
    {PROTO_OP_GET_BONDS, cmd_get_bonds},
    {PROTO_OP_GET_CONS, cmd_get_cons},
};

static cmd_handler_t cmd_find_handler(uint8_t op) {
    for (size_t i = 0; i < sizeof(g_handlers) / sizeof(g_handlers[0]); i++) {
        if (g_handlers[i].op == op) {
            return g_handlers[i].handler;
        }
    }
    return NULL;
}

void cmd_init(struct settings* settings_in) {
    settings = settings_in;
    proto_rx_reset(&g_serial_rx);
}

void cmd_handle_frame(const uint8_t* frame, size_t len) {
    struct proto_header header;
    if (!proto_parse_header(frame, len, &header) || header.len != len - PROTO_HEADER_LEN) {
        LOGW(MODULE_NAME, "Malformed frame of %u B dropped", (unsigned)len);
        return;
    }
    cmd_log_frame("<-", frame, len);

    struct proto_reader r;
    proto_reader_init(&r, frame + PROTO_HEADER_LEN, header.len);

    struct proto_writer w;
    proto_begin(&w, g_tx_buf, sizeof(g_tx_buf), header.op | PROTO_RESPONSE, header.seq);
    proto_put_u8(&w, PROTO_OK);
    const size_t status_pos = w.len - 1;

    // Responses and pushes are never requests.
    cmd_handler_t handler = (header.op & 0xC0) ? NULL : cmd_find_handler(header.op);
    uint8_t status = handler ? handler(&r, &w) : PROTO_ERR_UNKNOWN_OP;
    if (status == PROTO_OK && w.overflow) {
        LOGE(MODULE_NAME, "%s: response too long", proto_op_name(header.op));
        status = PROTO_ERR_FAILED;
    }
    if (status != PROTO_OK) {
        // Drop any partial response data.
        w.len = status_pos + 1;
        w.overflow = false;
        LOGW(MODULE_NAME, "%s (0x%02X) failed: status %u", proto_op_name(header.op), header.op, status);
    }
    g_tx_buf[status_pos] = status;

    size_t frame_len = proto_finish(&w);
    cmd_send_chunked(g_tx_buf, frame_len);
    cmd_log_frame("->", g_tx_buf, frame_len);

    // A config change: let the other connected apps know (see cmd_process_sync).
    if (status == PROTO_OK && PROTO_OP_IS_SETTING(header.op)) {
        cmd_request_sync();
    }
}

void cmd_digest(uint8_t byte) {
    switch (proto_rx_push(&g_serial_rx, byte, millis())) {
        case PROTO_RX_FRAME:
            cmd_handle_frame(g_serial_rx.buf, g_serial_rx.len);
            break;
        case PROTO_RX_OVERSIZE:
            LOGW(MODULE_NAME, "Serial frame too long, dropped");
            break;
        default:
            break;
    }
}

/* --------------------------- DEFERRED OPERATIONS -------------------------- */
static void cmd_request_task(enum cmd_task_flags task) {
    g_pending_tasks |= task;
}

bool cmd_task_pending(void) {
    return g_pending_tasks != 0;
}

bool cmd_process_task(void) {
    uint8_t tasks = g_pending_tasks;
    g_pending_tasks = 0;

    if (tasks & CMD_TASK_FLUSH) {
        settings_flush();
    }
    if (tasks & CMD_TASK_RESTART_ADV) {
        ble_restart_advertising(g_adv_timeout_s);
    }
    if (tasks & CMD_TASK_FACTORY_RESET) {
        LOGD(MODULE_NAME, "Factory-resetting device");
        // Let the response go out first.
        delay(200);
        settings_factory_reset();
        delay(20);
        NVIC_SystemReset();
    }
    if (tasks & CMD_TASK_RESET) {
        LOGD(MODULE_NAME, "Resetting device");
        settings_flush();
        delay(200);
        NVIC_SystemReset();
    }
    if (tasks & CMD_TASK_POWER_OFF) {
        LOGD(MODULE_NAME, "Turning off");
        delay(200);
        power_off();
    }
    return tasks != 0;
}

/* ---------------------------- MULTI-APP SYNC ----------------------------- */
static void cmd_request_sync(void) {
    uint16_t sender = ble_uart_reply_conn();
    // Changes from several senders: tell everyone.
    if (g_sync.pending && g_sync.skip_conn != sender) {
        sender = BLE_CONN_HANDLE_INVALID;
    }
    g_sync.pending = true;
    g_sync.skip_conn = sender;
    g_sync.due_ms = millis() + CMD_SYNC_DELAY_MS;
}

void cmd_process_sync(void) {
    uint32_t now = millis();

    // Config changes.
    if (g_sync.pending && (int32_t)(now - g_sync.due_ms) >= 0) {
        g_sync.pending = false;

        // The sender already knows its own changes.
        struct proto_writer w;
        proto_begin(&w, g_tx_buf, sizeof(g_tx_buf), PROTO_OP_PUSH_CFGS, 0);
        cmd_put_configurations(&w);
        size_t len = proto_finish(&w);
        if (len > 0) {
            g_send_skip_conn = g_sync.skip_conn;
            cmd_send_chunked(g_tx_buf, len);
            g_send_skip_conn = BLE_CONN_HANDLE_INVALID;
            cmd_log_frame("->", g_tx_buf, len);
        }
    }

    // Connection list changes.
    uint32_t change_count = ble_connection_change_count();
    if (change_count != g_cons_sync.seen_count) {
        g_cons_sync.seen_count = change_count;
        g_cons_sync.pending = true;
        g_cons_sync.due_ms = now + CMD_CONS_SYNC_DELAY_MS;
    }
    if (g_cons_sync.pending && (int32_t)(now - g_cons_sync.due_ms) >= 0) {
        g_cons_sync.pending = false;

        // Each app gets its own list so ME marks itself.
        uint16_t conns[BLE_MAX_CONNECTION];
        uint8_t count = ble_uart_clients(conns, BLE_MAX_CONNECTION);
        for (uint8_t i = 0; i < count; i++) {
            struct proto_writer w;
            proto_begin(&w, g_tx_buf, sizeof(g_tx_buf), PROTO_OP_PUSH_CONS, 0);
            cmd_put_connections(&w, conns[i]);
            size_t len = proto_finish(&w);
            if (len > 0) {
                cmd_send_chunked_to(conns[i], g_tx_buf, len);
                cmd_log_frame("->", g_tx_buf, len);
            }
        }
    }
}

/* ------------------------------ PAYLOAD BLOCKS ---------------------------- */
/// Timings are u16 on the wire; settings from older firmware may hold more.
static uint16_t cmd_clamp_u16(uint32_t value) {
    return value > UINT16_MAX ? UINT16_MAX : (uint16_t)value;
}

static void cmd_put_configurations(struct proto_writer* w) {
    proto_put_u8(w, settings->version);
    proto_put_u8(w, settings->config_cur);
    proto_put_u8(w, settings->ble_config.max_connections);
    proto_put_i8(w, settings->ble_config.tx_power);

    // Only configs in use (plus the active one so its data is never stale);
    // the app rebuilds the unused slots as defaults.
    size_t count_pos = w->len;
    uint8_t count = 0;
    proto_put_u8(w, 0);

    for (uint8_t cfg = 0; cfg < CONFIG_NUM; cfg++) {
        const struct user_config* config = &settings->configs[cfg];
        if (!config->in_use && cfg != settings->config_cur) {
            continue;
        }
        count++;

        proto_put_u8(w, cfg);
        proto_put_u8(w, config->in_use);
        proto_put_u32(w, config->time_autooff_s);
        proto_put_str(w, config->config_name, MAX_CONFIG_NAME_LEN - 1);
        for (uint8_t btn = 0; btn < BUTTON_NUM; btn++) {
            const struct button_config* button = &config->button_configs[btn];
            proto_put_u16(w, cmd_clamp_u16(button->timing_double_click_ms));
            proto_put_u16(w, cmd_clamp_u16(button->timing_long_click_ms));
            for (uint8_t click = 0; click < CLICK_NUM; click++) {
                proto_put_u8(w, button->keycodes[click].modifier);
                proto_put_bytes(w, button->keycodes[click].keycode, sizeof(button->keycodes[click].keycode));
            }
        }
    }

    if (!w->overflow) {
        w->buf[count_pos] = count;
    }
}

static void cmd_put_connections(struct proto_writer* w, uint16_t self) {
    size_t count_pos = w->len;
    uint8_t count = 0;
    proto_put_u8(w, 0);

    for (uint16_t con = 0; con < BLE_MAX_CONNECTION; con++) {
        if (!ble_is_connected(con)) {
            continue;
        }

        char central_name[64] = {0};
        ble_gap_addr_t central_addr;
        bool bonded = false;
        ble_get_connection_info(con, central_name, &central_addr, &bonded);

        uint8_t flags = 0;
        flags |= bonded ? PROTO_CON_BONDED : 0;
        flags |= ble_hid_enabled(con) ? PROTO_CON_HID : 0;
        flags |= ble_uart_is_client(con) ? PROTO_CON_APP : 0;
        flags |= (con == self) ? PROTO_CON_ME : 0;

        proto_put_u8(w, (uint8_t)con);
        proto_put_u8(w, flags);
        proto_put_bytes(w, central_addr.addr, sizeof(central_addr.addr));
        proto_put_str(w, central_name, sizeof(central_name));
        count++;
    }

    if (!w->overflow) {
        w->buf[count_pos] = count;
    }
}

/* ---------------------------------- PUSHES -------------------------------- */
static void cmd_push(uint8_t op, const uint8_t* payload, size_t len) {
    uint8_t frame[PROTO_HEADER_LEN + 2];
    struct proto_writer w;
    proto_begin(&w, frame, sizeof(frame), op, 0);
    proto_put_bytes(&w, payload, len);
    size_t frame_len = proto_finish(&w);
    if (frame_len > 0) {
        cmd_send_chunked(frame, frame_len);
        cmd_log_frame("->", frame, frame_len);
    }
}

void cmd_send_keyclick(enum buttons button, enum click_type click) {
    const uint8_t payload[] = {(uint8_t)button, (uint8_t)click};
    cmd_push(PROTO_OP_PUSH_KEY_CLICK, payload, sizeof(payload));
}

void cmd_send_keypress(enum buttons button, bool pressed) {
    const uint8_t payload[] = {(uint8_t)button, (uint8_t)(pressed ? 1 : 0)};
    cmd_push(PROTO_OP_PUSH_KEY_PRESS, payload, sizeof(payload));
}

void cmd_send_config(uint8_t config) {
    cmd_push(PROTO_OP_PUSH_CFG_IDX, &config, 1);
}

/* ---------------------------------- SENDING ------------------------------- */
static void cmd_send_chunked(const uint8_t* buf, size_t len) {
    // A reply goes to the sender of the command being processed only;
    // pushed messages go to every connected app (except g_send_skip_conn).
    uint16_t reply_conn = ble_uart_reply_conn();
    if (reply_conn != BLE_CONN_HANDLE_INVALID) {
        if (ble_uart_subscribed(reply_conn)) {
            cmd_send_chunked_to(reply_conn, buf, len);
        }
        return;
    }

    uint16_t conns[BLE_MAX_CONNECTION];
    uint8_t count = ble_uart_clients(conns, BLE_MAX_CONNECTION);
    for (uint8_t i = 0; i < count; i++) {
        if (conns[i] != g_send_skip_conn) {
            cmd_send_chunked_to(conns[i], buf, len);
        }
    }
}

static void cmd_send_chunked_to(uint16_t conn_hdl, const uint8_t* buf, size_t len) {
    uint16_t mtu = ble_uart_mtu(conn_hdl);
    if (mtu <= 3) {
        // Guard against an underflow/zero packet size, which would make the send
        // loop spin forever (write of 0 bytes "succeeds" without advancing).
        LOGE(MODULE_NAME, "Invalid MTU %u, aborting chunked send", mtu);
        return;
    }
    size_t max_mtu_packet_size = (size_t)(mtu - 3);
    uint32_t send_start_ms = millis();
    size_t total_send_len = len;
    size_t packet_send_len = 0;

    size_t cur_send_byte = 0;
    uint32_t packet_count = 0;
    uint32_t total_resend_count = 0;
    bool sent_successfully = true;
    while (cur_send_byte < total_send_len) {
        // Large replies over slow links can take longer than the watchdog timeout.
        watchdog_feed();

        if ((total_send_len - cur_send_byte) < max_mtu_packet_size) {
            packet_send_len = total_send_len - cur_send_byte;
        } else {
            packet_send_len = max_mtu_packet_size;
        }

        // Sometimes, when multiple clients are connected to the TapDancer, one must resend packets.
        bool packet_sent = false;
        uint32_t packet_resend_count = 0;
        while (!packet_sent) {
            size_t send_len = ble_uart_write(conn_hdl, buf + cur_send_byte, packet_send_len);
            if (send_len != packet_send_len) {
                LOGT(MODULE_NAME, "%d/%d/%d/%d", cur_send_byte, total_send_len, packet_send_len, max_mtu_packet_size);
                LOGE(MODULE_NAME,
                     "Error sending packet %lu (%lu/%lu): %d/%d B, resending count: %lu",
                     packet_count,
                     send_len,
                     packet_send_len,
                     cur_send_byte,
                     total_send_len,
                     packet_resend_count);
                packet_resend_count++;
                total_resend_count++;
                delay(PACKET_RESEND_DELAY_MS);

                if (packet_resend_count > PACKET_RESEND_COUNT) {
                    LOGE(MODULE_NAME, "Packet resend count exceeded!");
                    sent_successfully = false;
                    break;
                }
            } else {
                packet_sent = true;
            }
        }
        if (!sent_successfully) {
            // The rest would be garbage to the app without this packet.
            break;
        }

        packet_count++;
        cur_send_byte += packet_send_len;
    }

    LOGT(MODULE_NAME, "Sending %d B in %lu packets with max %d B each", len, packet_count, max_mtu_packet_size);
    if (total_resend_count > 0) {
        LOGW(MODULE_NAME,
             "[%u] Resent %lu / %lu packets, %lu B took %lu ms. Links:",
             conn_hdl,
             total_resend_count,
             packet_count,
             (uint32_t)len,
             millis() - send_start_ms);
        ble_print_link_params();
    }

    if (!sent_successfully) {
        LOGE(MODULE_NAME, "[%u] Sending failed!", conn_hdl);
    }
}

static void cmd_log_frame(const char* dir, const uint8_t* frame, size_t len) {
    (void)dir;
    (void)frame;
    (void)len;
#if CONFIG_LOG_LEVEL >= LOG_DEBUG
    struct proto_header header;
    if (!proto_parse_header(frame, len, &header)) {
        return;
    }
    LOGD(MODULE_NAME, "%s %s%s seq %u, %u B", dir, proto_op_name(header.op),
         (header.op & PROTO_RESPONSE) ? " rsp" : "", header.seq, (unsigned)len);
#endif
#if CONFIG_LOG_LEVEL >= LOG_TRACE
    for (size_t i = 0; i < len; i++) {
        LOGNT("", "%02X ", frame[i]);
    }
    LOGT("", "");
#endif
}
