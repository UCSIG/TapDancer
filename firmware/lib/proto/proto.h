/// @file proto.h
///
/// Binary command protocol between the TapDancer and the app (BLE UART).
///
/// Frame: | op:u8 | seq:u8 | len:u16 LE | payload[len] |
///   - Requests use opcodes below 0x40, pushes 0x40-0x7F.
///   - A response has the request's op | @ref PROTO_RESPONSE and seq, and its
///     payload starts with a @ref proto_status byte.
///   - Pushes have seq 0.
///
/// The app mirrors these definitions in app/lib/utils/ble_command.dart.
/// See PROTOCOL.md for the payload of every opcode.
#ifndef H_PROTO
#define H_PROTO

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Bump on incompatible changes; reported by @ref PROTO_OP_GET_INFO.
#define PROTO_VERSION             1

#define PROTO_HEADER_LEN          4
#define PROTO_MAX_REQUEST_PAYLOAD 64
#define PROTO_MAX_REQUEST_FRAME   (PROTO_HEADER_LEN + PROTO_MAX_REQUEST_PAYLOAD)

/// A partial frame is dropped after this much silence, to resync after garbage.
#define PROTO_RX_TIMEOUT_MS       1000

/// Set in the op of a response.
#define PROTO_RESPONSE            0x80

enum proto_op {
    // Device.
    PROTO_OP_BLINK = 0x01,
    PROTO_OP_AUTO_OFF_REFRESH = 0x02,
    PROTO_OP_DELETE_BONDS = 0x03,
    PROTO_OP_TURN_OFF = 0x04,
    PROTO_OP_SAVE = 0x05,
    PROTO_OP_LOAD = 0x06,
    PROTO_OP_RESET = 0x07,
    PROTO_OP_FACTORY_RESET = 0x08,
    PROTO_OP_START_ADV = 0x09,

    // Settings: on success, the other apps get @ref PROTO_OP_PUSH_CFGS.
    PROTO_OP_SET_CFG_IDX = 0x10,
    PROTO_OP_SET_MAX_CONS = 0x11,
    PROTO_OP_SET_TX_POWER = 0x12,
    PROTO_OP_SET_AUTO_OFF = 0x13,
    PROTO_OP_SET_NAME = 0x14,
    PROTO_OP_SET_BTN_TIME = 0x15,
    PROTO_OP_SET_KEYS = 0x16,
    PROTO_OP_DELETE_CFG = 0x17,

    // Getters.
    PROTO_OP_GET_INFO = 0x20,
    PROTO_OP_GET_CFGS = 0x21,
    PROTO_OP_GET_BONDS = 0x22,
    PROTO_OP_GET_CONS = 0x23,

    // Pushes.
    PROTO_OP_PUSH_KEY_CLICK = 0x40,
    PROTO_OP_PUSH_KEY_PRESS = 0x41,
    PROTO_OP_PUSH_CFG_IDX = 0x42,
    PROTO_OP_PUSH_CFGS = 0x43,
    PROTO_OP_PUSH_CONS = 0x44,
};

/// @return true for the settings opcodes.
#define PROTO_OP_IS_SETTING(op) (((op) & 0xF0) == 0x10)

/// First payload byte of every response.
enum proto_status {
    PROTO_OK = 0,
    PROTO_ERR_LEN = 1,        ///< Payload too short or too long.
    PROTO_ERR_RANGE = 2,      ///< A value is out of range.
    PROTO_ERR_UNKNOWN_OP = 3, ///< Opcode not supported.
    PROTO_ERR_FAILED = 4,     ///< Valid request, but the device could not do it.
};

/// Flags byte of the setters: also store the change as the saved state.
#define PROTO_FLAG_COMMIT          (1 << 0)
/// Flags byte of SAVE: also write the saved state to flash.
#define PROTO_FLAG_FLASH           (1 << 0)
/// Flags byte of GET_CFGS: revert to the saved state before replying.
#define PROTO_FLAG_REVERT          (1 << 0)

/// Bits of a connection entry's flags (GET_CONS, PUSH_CONS).
#define PROTO_CON_BONDED           (1 << 0)
#define PROTO_CON_HID              (1 << 1)
#define PROTO_CON_APP              (1 << 2)
#define PROTO_CON_ME               (1 << 3)

/// Size of a key report on the wire: modifier, keycode[6].
#define PROTO_KEY_REPORT_LEN       7

/// @return a short name of @p op for logs, "?" if unknown.
const char* proto_op_name(uint8_t op);

/* --------------------------------- HEADER --------------------------------- */
struct proto_header {
    uint8_t op;
    uint8_t seq;
    uint16_t len;
};

/// Read the header of @p frame. @return false if it is shorter than the header.
bool proto_parse_header(const uint8_t* frame, size_t len, struct proto_header* header);

/* --------------------------------- WRITER --------------------------------- */
/// Builds a frame into a caller buffer. Writes past the end set @ref overflow
/// and are dropped, so a whole frame can be checked once in @ref proto_finish.
struct proto_writer {
    uint8_t* buf;
    size_t cap;
    size_t len;
    bool overflow;
};

/// Start a frame in @p buf with an empty payload.
void proto_begin(struct proto_writer* w, uint8_t* buf, size_t cap, uint8_t op, uint8_t seq);

/// Patch the payload length into the header. @return the frame length, or 0 on overflow.
size_t proto_finish(struct proto_writer* w);

void proto_put_u8(struct proto_writer* w, uint8_t value);
void proto_put_i8(struct proto_writer* w, int8_t value);
void proto_put_u16(struct proto_writer* w, uint16_t value);
void proto_put_u32(struct proto_writer* w, uint32_t value);
void proto_put_bytes(struct proto_writer* w, const void* data, size_t len);

/// Put a string as len:u8 + bytes (no terminator), at most @p max_len bytes of it.
void proto_put_str(struct proto_writer* w, const char* str, size_t max_len);

/* --------------------------------- READER --------------------------------- */
/// Reads a payload. Reads past the end return 0 and set @ref error.
struct proto_reader {
    const uint8_t* buf;
    size_t len;
    size_t pos;
    bool error;
};

void proto_reader_init(struct proto_reader* r, const uint8_t* payload, size_t len);

uint8_t proto_get_u8(struct proto_reader* r);
int8_t proto_get_i8(struct proto_reader* r);
uint16_t proto_get_u16(struct proto_reader* r);
uint32_t proto_get_u32(struct proto_reader* r);
void proto_get_bytes(struct proto_reader* r, void* out, size_t len);

/// Read a len:u8 + bytes string into @p out, NUL-terminated.
/// Sets @ref error if it does not fit into @p out_size.
void proto_get_str(struct proto_reader* r, char* out, size_t out_size);

/// @return true if every read succeeded and the whole payload was consumed.
bool proto_reader_done(const struct proto_reader* r);

/* -------------------------------- ASSEMBLER ------------------------------- */
/// Reassembles request frames from a byte stream (split BLE writes, serial).
struct proto_rx {
    uint8_t buf[PROTO_MAX_REQUEST_FRAME];
    size_t len;
    size_t skip;  ///< Bytes of an oversized frame still to drop.
    bool done;    ///< buf holds a complete frame; the next byte starts a new one.
    uint32_t last_ms;
};

enum proto_rx_result {
    PROTO_RX_BUSY,     ///< Frame not complete yet.
    PROTO_RX_FRAME,    ///< rx->buf holds a complete frame of rx->len bytes.
    PROTO_RX_OVERSIZE, ///< Frame too long; it is being dropped.
};

void proto_rx_reset(struct proto_rx* rx);

/// Feed one byte received at @p now_ms.
enum proto_rx_result proto_rx_push(struct proto_rx* rx, uint8_t byte, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif // H_PROTO
