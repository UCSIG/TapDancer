#include "crc.h"
#include <string.h>
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static crc_t crc_of(const void* data, size_t len) {
    return crc_finalize(crc_update(crc_init(), data, len));
}

static void test_check_value(void) {
    // CRC-16/ARC check value from the CRC catalogue.
    const char* check = "123456789";
    TEST_ASSERT_EQUAL_HEX16(0xBB3D, crc_of(check, strlen(check)));
}

static void test_incremental_matches_one_shot(void) {
    const char* data = "TapDancer settings";
    crc_t crc = crc_init();
    crc = crc_update(crc, data, 5);
    crc = crc_update(crc, data + 5, strlen(data) - 5);
    TEST_ASSERT_EQUAL_HEX16(crc_of(data, strlen(data)), crc_finalize(crc));
}

static void test_detects_single_bit_flip(void) {
    uint8_t data[64];
    for (size_t i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)i;
    }
    crc_t good = crc_of(data, sizeof(data));
    data[17] ^= 0x10;
    TEST_ASSERT_NOT_EQUAL(good, crc_of(data, sizeof(data)));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_check_value);
    RUN_TEST(test_incremental_matches_one_shot);
    RUN_TEST(test_detects_single_bit_flip);
    return UNITY_END();
}
