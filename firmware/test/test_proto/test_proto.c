#include "proto.h"
#include <string.h>
#include <unity.h>

static uint8_t buf[64];
static struct proto_writer w;
static struct proto_reader r;
static struct proto_rx rx;

void setUp(void) {
    memset(buf, 0xAA, sizeof(buf));
    proto_rx_reset(&rx);
}
void tearDown(void) {}

/* --------------------------------- WRITER --------------------------------- */
static void test_set_keys_frame_matches_spec(void) {
    // SET_KEYS cfg 3, button 1, long press, Shift+A, commit.
    const uint8_t report[PROTO_KEY_REPORT_LEN] = {0x02, 0x04, 0, 0, 0, 0, 0};
    proto_begin(&w, buf, sizeof(buf), PROTO_OP_SET_KEYS, 7);
    proto_put_u8(&w, 3);
    proto_put_u8(&w, 1);
    proto_put_u8(&w, 3);
    proto_put_bytes(&w, report, sizeof(report));
    proto_put_u8(&w, PROTO_FLAG_COMMIT);

    const uint8_t expected[] = {0x16, 0x07, 0x0B, 0x00, 0x03, 0x01, 0x03, 0x02, 0x04, 0, 0, 0, 0, 0, 0x01};
    TEST_ASSERT_EQUAL(sizeof(expected), proto_finish(&w));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, buf, sizeof(expected));
}

static void test_integers_are_little_endian(void) {
    proto_begin(&w, buf, sizeof(buf), PROTO_OP_SET_AUTO_OFF, 1);
    proto_put_u16(&w, 0x1234);
    proto_put_u32(&w, 0xDEADBEEF);
    proto_put_i8(&w, -4);

    const uint8_t expected[] = {0x34, 0x12, 0xEF, 0xBE, 0xAD, 0xDE, 0xFC};
    TEST_ASSERT_EQUAL(PROTO_HEADER_LEN + sizeof(expected), proto_finish(&w));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, buf + PROTO_HEADER_LEN, sizeof(expected));
}

static void test_string_is_length_prefixed_and_truncated(void) {
    proto_begin(&w, buf, sizeof(buf), PROTO_OP_SET_NAME, 1);
    proto_put_str(&w, "Gig", 31);
    proto_put_str(&w, "abcdef", 4);

    const uint8_t expected[] = {3, 'G', 'i', 'g', 4, 'a', 'b', 'c', 'd'};
    proto_finish(&w);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, buf + PROTO_HEADER_LEN, sizeof(expected));
}

static void test_overflow_fails_the_frame(void) {
    proto_begin(&w, buf, 8, PROTO_OP_GET_CFGS | PROTO_RESPONSE, 1);
    proto_put_u32(&w, 1);
    TEST_ASSERT_EQUAL(8, proto_finish(&w));
    proto_put_u8(&w, 1);
    TEST_ASSERT_TRUE(w.overflow);
    TEST_ASSERT_EQUAL(0, proto_finish(&w));
    TEST_ASSERT_EQUAL_HEX8(0xAA, buf[8]);
}

/* --------------------------------- READER --------------------------------- */
static void test_reader_round_trip(void) {
    proto_begin(&w, buf, sizeof(buf), PROTO_OP_SET_BTN_TIME, 9);
    proto_put_u8(&w, 15);
    proto_put_i8(&w, -40);
    proto_put_u16(&w, 60000);
    proto_put_u32(&w, 4294967);
    proto_put_str(&w, "Set 1", 31);
    size_t len = proto_finish(&w);

    struct proto_header h;
    TEST_ASSERT_TRUE(proto_parse_header(buf, len, &h));
    TEST_ASSERT_EQUAL_HEX8(PROTO_OP_SET_BTN_TIME, h.op);
    TEST_ASSERT_EQUAL(9, h.seq);
    TEST_ASSERT_EQUAL(len - PROTO_HEADER_LEN, h.len);

    char name[32];
    proto_reader_init(&r, buf + PROTO_HEADER_LEN, h.len);
    TEST_ASSERT_EQUAL(15, proto_get_u8(&r));
    TEST_ASSERT_EQUAL(-40, proto_get_i8(&r));
    TEST_ASSERT_EQUAL(60000, proto_get_u16(&r));
    TEST_ASSERT_EQUAL(4294967, proto_get_u32(&r));
    proto_get_str(&r, name, sizeof(name));
    TEST_ASSERT_EQUAL_STRING("Set 1", name);
    TEST_ASSERT_TRUE(proto_reader_done(&r));
}

static void test_reader_detects_short_payload(void) {
    const uint8_t payload[] = {1, 2, 3};
    proto_reader_init(&r, payload, sizeof(payload));
    proto_get_u16(&r);
    TEST_ASSERT_EQUAL(0, proto_get_u16(&r));
    TEST_ASSERT_FALSE(proto_reader_done(&r));
}

static void test_reader_detects_trailing_bytes(void) {
    const uint8_t payload[] = {1, 2};
    proto_reader_init(&r, payload, sizeof(payload));
    proto_get_u8(&r);
    TEST_ASSERT_FALSE(proto_reader_done(&r));
}

static void test_reader_rejects_too_long_string(void) {
    const uint8_t payload[] = {4, 'a', 'b', 'c', 'd'};
    char out[4];
    proto_reader_init(&r, payload, sizeof(payload));
    proto_get_str(&r, out, sizeof(out));
    TEST_ASSERT_TRUE(r.error);
    TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_header_needs_four_bytes(void) {
    struct proto_header h;
    TEST_ASSERT_FALSE(proto_parse_header(buf, 3, &h));
}

/* -------------------------------- ASSEMBLER ------------------------------- */
static enum proto_rx_result feed(const uint8_t* data, size_t len, uint32_t now_ms) {
    enum proto_rx_result result = PROTO_RX_BUSY;
    for (size_t i = 0; i < len; i++) {
        result = proto_rx_push(&rx, data[i], now_ms);
    }
    return result;
}

static void test_rx_reassembles_split_frame(void) {
    const uint8_t frame[] = {PROTO_OP_SET_CFG_IDX, 5, 2, 0, 4, 1};
    TEST_ASSERT_EQUAL(PROTO_RX_BUSY, feed(frame, 3, 0));
    TEST_ASSERT_EQUAL(PROTO_RX_FRAME, feed(frame + 3, 3, 10));
    TEST_ASSERT_EQUAL(sizeof(frame), rx.len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(frame, rx.buf, sizeof(frame));
}

static void test_rx_back_to_back_frames(void) {
    const uint8_t frames[] = {PROTO_OP_BLINK, 1, 0, 0, PROTO_OP_GET_INFO, 2, 0, 0};
    TEST_ASSERT_EQUAL(PROTO_RX_FRAME, feed(frames, 4, 0));
    TEST_ASSERT_EQUAL(PROTO_RX_FRAME, feed(frames + 4, 4, 0));
    TEST_ASSERT_EQUAL_HEX8(PROTO_OP_GET_INFO, rx.buf[0]);
}

static void test_rx_drops_oversized_frame(void) {
    uint8_t big[PROTO_HEADER_LEN + PROTO_MAX_REQUEST_PAYLOAD + 1] = {PROTO_OP_SET_NAME, 1, PROTO_MAX_REQUEST_PAYLOAD + 1, 0};
    TEST_ASSERT_EQUAL(PROTO_RX_OVERSIZE, feed(big, PROTO_HEADER_LEN, 0));
    TEST_ASSERT_EQUAL(PROTO_RX_BUSY, feed(big + PROTO_HEADER_LEN, sizeof(big) - PROTO_HEADER_LEN, 0));

    const uint8_t next[] = {PROTO_OP_BLINK, 2, 0, 0};
    TEST_ASSERT_EQUAL(PROTO_RX_FRAME, feed(next, sizeof(next), 0));
}

static void test_rx_timeout_drops_partial_frame(void) {
    const uint8_t garbage[] = {0x16, 0x01};
    const uint8_t frame[] = {PROTO_OP_BLINK, 3, 0, 0};
    feed(garbage, sizeof(garbage), 0);
    TEST_ASSERT_EQUAL(PROTO_RX_FRAME, feed(frame, sizeof(frame), PROTO_RX_TIMEOUT_MS + 1));
    TEST_ASSERT_EQUAL(3, rx.buf[1]);
}

static void test_op_names(void) {
    TEST_ASSERT_EQUAL_STRING("SET_KEYS", proto_op_name(PROTO_OP_SET_KEYS));
    TEST_ASSERT_EQUAL_STRING("SET_KEYS", proto_op_name(PROTO_OP_SET_KEYS | PROTO_RESPONSE));
    TEST_ASSERT_EQUAL_STRING("?", proto_op_name(0x3F));
    TEST_ASSERT_TRUE(PROTO_OP_IS_SETTING(PROTO_OP_DELETE_CFG));
    TEST_ASSERT_FALSE(PROTO_OP_IS_SETTING(PROTO_OP_GET_INFO));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_set_keys_frame_matches_spec);
    RUN_TEST(test_integers_are_little_endian);
    RUN_TEST(test_string_is_length_prefixed_and_truncated);
    RUN_TEST(test_overflow_fails_the_frame);
    RUN_TEST(test_reader_round_trip);
    RUN_TEST(test_reader_detects_short_payload);
    RUN_TEST(test_reader_detects_trailing_bytes);
    RUN_TEST(test_reader_rejects_too_long_string);
    RUN_TEST(test_header_needs_four_bytes);
    RUN_TEST(test_rx_reassembles_split_frame);
    RUN_TEST(test_rx_back_to_back_frames);
    RUN_TEST(test_rx_drops_oversized_frame);
    RUN_TEST(test_rx_timeout_drops_partial_frame);
    RUN_TEST(test_op_names);
    return UNITY_END();
}
