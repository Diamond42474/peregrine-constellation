#include "unity.h"

#include "crc16.h"
#include "packet.h"

#include <string.h>

void setUp(void) {}

void tearDown(void) {}

static packet_t make_packet(uint8_t src_addr, uint8_t dest_addr, uint8_t id, uint8_t ttl, uint8_t type, const uint8_t *payload, uint8_t payload_length)
{
    packet_t packet;
    memset(&packet, 0, sizeof(packet));

    packet.content.src_addr = src_addr;
    packet.content.dest_addr = dest_addr;
    packet.content.id = id;
    packet.content.ttl = ttl;
    packet.content.type = type;
    packet.content.payload_length = payload_length;

    if (payload_length > 0)
    {
        memcpy(packet.content.payload, payload, payload_length);
    }

    return packet;
}

void test_crc16_ccitt_false_known_answer(void)
{
    const uint8_t check[] = "123456789";

    TEST_ASSERT_EQUAL_UINT16(0x29B1, crc16_ccitt_false(check, sizeof(check) - 1));
    TEST_ASSERT_EQUAL_UINT16(0xFFFF, crc16_ccitt_false((const uint8_t *)"", 0));
}

void test_crc16_ccitt_false_update_incremental(void)
{
    uint16_t crc = 0xFFFF;

    crc = crc16_ccitt_false_update(crc, (const uint8_t *)"12", 2);
    crc = crc16_ccitt_false_update(crc, (const uint8_t *)"3456789", 7);

    TEST_ASSERT_EQUAL_UINT16(0x29B1, crc);
}

void test_calculate_crc_known_vectors(void)
{
    const uint8_t payload_a[] = {0xDE, 0xAD, 0xBE, 0xEF};
    const uint8_t empty[] = {0x00};
    uint8_t payload_b[32];

    for (size_t i = 0; i < sizeof(payload_b); i++)
    {
        payload_b[i] = (uint8_t)i;
    }

    // Header: 01 02 10 51 04, payload: DE AD BE EF
    packet_t a = make_packet(0x01, 0x02, 0x10, 5, 0x01, payload_a, sizeof(payload_a));
    TEST_ASSERT_EQUAL_UINT16(0x33E9, calculate_crc(&a));

    // Header: 00 00 00 00 20, payload: 00 01 ... 1F
    packet_t b = make_packet(0x00, 0x00, 0x00, 0x00, 0x00, payload_b, sizeof(payload_b));
    TEST_ASSERT_EQUAL_UINT16(0xDFC6, calculate_crc(&b));

    // Header: 00 00 00 00 00, no payload
    packet_t c = make_packet(0x00, 0x00, 0x00, 0x00, 0x00, empty, 0);
    TEST_ASSERT_EQUAL_UINT16(0x110C, calculate_crc(&c));

    // Header: FF FF FF FF 20, payload: 00 01 ... 1F
    packet_t d = make_packet(0xFF, 0xFF, 0xFF, 0x0F, 0x0F, payload_b, sizeof(payload_b));
    TEST_ASSERT_EQUAL_UINT16(0xF7AC, calculate_crc(&d));
}

void test_calculate_crc_ignores_crc_field(void)
{
    const uint8_t payload[] = {0xDE, 0xAD, 0xBE, 0xEF};
    packet_t packet = make_packet(0x01, 0x02, 0x10, 5, 0x01, payload, sizeof(payload));

    uint16_t crc = calculate_crc(&packet);

    packet.content.crc = 0xDEAD;
    TEST_ASSERT_EQUAL_UINT16(crc, calculate_crc(&packet));
}

void test_calculate_crc_covers_all_header_fields_and_payload(void)
{
    const uint8_t payload[] = {0x00, 0x11, 0x22, 0x33};
    packet_t base = make_packet(0x01, 0x02, 0x03, 0x04, 0x05, payload, sizeof(payload));
    uint16_t base_crc = calculate_crc(&base);
    packet_t modified;

    modified = base;
    modified.content.src_addr ^= 0x01;
    TEST_ASSERT_NOT_EQUAL_UINT16(base_crc, calculate_crc(&modified));

    modified = base;
    modified.content.dest_addr ^= 0x01;
    TEST_ASSERT_NOT_EQUAL_UINT16(base_crc, calculate_crc(&modified));

    modified = base;
    modified.content.id ^= 0x01;
    TEST_ASSERT_NOT_EQUAL_UINT16(base_crc, calculate_crc(&modified));

    modified = base;
    modified.content.ttl ^= 0x01;
    TEST_ASSERT_NOT_EQUAL_UINT16(base_crc, calculate_crc(&modified));

    modified = base;
    modified.content.type ^= 0x01;
    TEST_ASSERT_NOT_EQUAL_UINT16(base_crc, calculate_crc(&modified));

    modified = base;
    modified.content.payload[0] ^= 0x01;
    TEST_ASSERT_NOT_EQUAL_UINT16(base_crc, calculate_crc(&modified));
}

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_crc16_ccitt_false_known_answer);
    RUN_TEST(test_crc16_ccitt_false_update_incremental);
    RUN_TEST(test_calculate_crc_known_vectors);
    RUN_TEST(test_calculate_crc_ignores_crc_field);
    RUN_TEST(test_calculate_crc_covers_all_header_fields_and_payload);

    return UNITY_END();
}