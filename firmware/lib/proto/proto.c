/// @file proto.c
#include "proto.h"
#include <string.h>

const char* proto_op_name(uint8_t op) {
    switch (op & (uint8_t)~PROTO_RESPONSE) {
        case PROTO_OP_BLINK: return "BLINK";
        case PROTO_OP_AUTO_OFF_REFRESH: return "AUTO_OFF_REFRESH";
        case PROTO_OP_DELETE_BONDS: return "DELETE_BONDS";
        case PROTO_OP_TURN_OFF: return "TURN_OFF";
        case PROTO_OP_SAVE: return "SAVE";
        case PROTO_OP_LOAD: return "LOAD";
        case PROTO_OP_RESET: return "RESET";
        case PROTO_OP_FACTORY_RESET: return "FACTORY_RESET";
        case PROTO_OP_START_ADV: return "START_ADV";
        case PROTO_OP_SET_CFG_IDX: return "SET_CFG_IDX";
        case PROTO_OP_SET_MAX_CONS: return "SET_MAX_CONS";
        case PROTO_OP_SET_TX_POWER: return "SET_TX_POWER";
        case PROTO_OP_SET_AUTO_OFF: return "SET_AUTO_OFF";
        case PROTO_OP_SET_NAME: return "SET_NAME";
        case PROTO_OP_SET_BTN_TIME: return "SET_BTN_TIME";
        case PROTO_OP_SET_KEYS: return "SET_KEYS";
        case PROTO_OP_DELETE_CFG: return "DELETE_CFG";
        case PROTO_OP_GET_INFO: return "GET_INFO";
        case PROTO_OP_GET_CFGS: return "GET_CFGS";
        case PROTO_OP_GET_BONDS: return "GET_BONDS";
        case PROTO_OP_GET_CONS: return "GET_CONS";
        case PROTO_OP_PUSH_KEY_CLICK: return "PUSH_KEY_CLICK";
        case PROTO_OP_PUSH_KEY_PRESS: return "PUSH_KEY_PRESS";
        case PROTO_OP_PUSH_CFG_IDX: return "PUSH_CFG_IDX";
        case PROTO_OP_PUSH_CFGS: return "PUSH_CFGS";
        case PROTO_OP_PUSH_CONS: return "PUSH_CONS";
        default: return "?";
    }
}

/* --------------------------------- HEADER --------------------------------- */
bool proto_parse_header(const uint8_t* frame, size_t len, struct proto_header* header) {
    if (len < PROTO_HEADER_LEN) {
        return false;
    }
    header->op = frame[0];
    header->seq = frame[1];
    header->len = (uint16_t)(frame[2] | (frame[3] << 8));
    return true;
}

/* --------------------------------- WRITER --------------------------------- */
void proto_begin(struct proto_writer* w, uint8_t* buf, size_t cap, uint8_t op, uint8_t seq) {
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->overflow = false;
    proto_put_u8(w, op);
    proto_put_u8(w, seq);
    proto_put_u16(w, 0);
}

size_t proto_finish(struct proto_writer* w) {
    if (w->overflow || w->len < PROTO_HEADER_LEN || w->len - PROTO_HEADER_LEN > UINT16_MAX) {
        return 0;
    }
    size_t payload_len = w->len - PROTO_HEADER_LEN;
    w->buf[2] = (uint8_t)payload_len;
    w->buf[3] = (uint8_t)(payload_len >> 8);
    return w->len;
}

void proto_put_bytes(struct proto_writer* w, const void* data, size_t len) {
    if (w->overflow || len > w->cap - w->len) {
        w->overflow = true;
        return;
    }
    memcpy(w->buf + w->len, data, len);
    w->len += len;
}

void proto_put_u8(struct proto_writer* w, uint8_t value) {
    proto_put_bytes(w, &value, 1);
}

void proto_put_i8(struct proto_writer* w, int8_t value) {
    proto_put_u8(w, (uint8_t)value);
}

void proto_put_u16(struct proto_writer* w, uint16_t value) {
    uint8_t le[2] = {(uint8_t)value, (uint8_t)(value >> 8)};
    proto_put_bytes(w, le, sizeof(le));
}

void proto_put_u32(struct proto_writer* w, uint32_t value) {
    uint8_t le[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    proto_put_bytes(w, le, sizeof(le));
}

void proto_put_str(struct proto_writer* w, const char* str, size_t max_len) {
    size_t len = 0;
    while (len < max_len && len < UINT8_MAX && str[len] != '\0') {
        len++;
    }
    proto_put_u8(w, (uint8_t)len);
    proto_put_bytes(w, str, len);
}

/* --------------------------------- READER --------------------------------- */
void proto_reader_init(struct proto_reader* r, const uint8_t* payload, size_t len) {
    r->buf = payload;
    r->len = len;
    r->pos = 0;
    r->error = false;
}

void proto_get_bytes(struct proto_reader* r, void* out, size_t len) {
    if (r->error || len > r->len - r->pos) {
        r->error = true;
        memset(out, 0, len);
        return;
    }
    memcpy(out, r->buf + r->pos, len);
    r->pos += len;
}

uint8_t proto_get_u8(struct proto_reader* r) {
    uint8_t value;
    proto_get_bytes(r, &value, 1);
    return value;
}

int8_t proto_get_i8(struct proto_reader* r) {
    return (int8_t)proto_get_u8(r);
}

uint16_t proto_get_u16(struct proto_reader* r) {
    uint8_t le[2];
    proto_get_bytes(r, le, sizeof(le));
    return (uint16_t)(le[0] | (le[1] << 8));
}

uint32_t proto_get_u32(struct proto_reader* r) {
    uint8_t le[4];
    proto_get_bytes(r, le, sizeof(le));
    return (uint32_t)le[0] | ((uint32_t)le[1] << 8) | ((uint32_t)le[2] << 16) | ((uint32_t)le[3] << 24);
}

void proto_get_str(struct proto_reader* r, char* out, size_t out_size) {
    size_t len = proto_get_u8(r);
    if (out_size == 0 || len >= out_size) {
        r->error = true;
        if (out_size > 0) {
            out[0] = '\0';
        }
        return;
    }
    proto_get_bytes(r, out, len);
    out[r->error ? 0 : len] = '\0';
}

bool proto_reader_done(const struct proto_reader* r) {
    return !r->error && r->pos == r->len;
}

/* -------------------------------- ASSEMBLER ------------------------------- */
void proto_rx_reset(struct proto_rx* rx) {
    rx->len = 0;
    rx->skip = 0;
    rx->done = false;
}

enum proto_rx_result proto_rx_push(struct proto_rx* rx, uint8_t byte, uint32_t now_ms) {
    bool partial = rx->len > 0 || rx->skip > 0;
    if (rx->done || (partial && now_ms - rx->last_ms > PROTO_RX_TIMEOUT_MS)) {
        proto_rx_reset(rx);
    }
    rx->last_ms = now_ms;

    if (rx->skip > 0) {
        rx->skip--;
        return PROTO_RX_BUSY;
    }

    rx->buf[rx->len++] = byte;
    if (rx->len < PROTO_HEADER_LEN) {
        return PROTO_RX_BUSY;
    }

    struct proto_header header;
    proto_parse_header(rx->buf, rx->len, &header);
    size_t total = PROTO_HEADER_LEN + (size_t)header.len;
    if (total > sizeof(rx->buf)) {
        rx->skip = total - rx->len;
        rx->len = 0;
        return PROTO_RX_OVERSIZE;
    }
    if (rx->len == total) {
        rx->done = true;
        return PROTO_RX_FRAME;
    }
    return PROTO_RX_BUSY;
}
