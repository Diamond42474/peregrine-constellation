#include "unity.h"

#include "decoding/byte_assembler.h"
#include "encoding/bit_stuffer.h"
#include "c-logger.h"
#include <stdbool.h>

extern void mock_decoder_reset(void);
extern void mock_decoder_set_byte_processor(void (*processor)(unsigned char));
extern void mock_decoder_set_bit_processor(void (*processor)(bool));
extern void mock_decoder_set_packet_processor(void (*processor)(packet_t *));

static byte_assembler_handle_t byte_assembler_handle;
static decoder_handle_t decoder_handle;
static unsigned char last_processed_byte = 0;

static void _test_byte_processor(unsigned char byte)
{
    last_processed_byte = byte;
}

void setUp(void)
{
    mock_decoder_reset();
    mock_decoder_set_byte_processor(_test_byte_processor);
}

void tearDown(void)
{
    byte_assembler_reset(&byte_assembler_handle);
}

static void _send_byte_as_bits(byte_assembler_handle_t *handle, decoder_handle_t *ctx, unsigned char byte)
{
    for (int i = 0; i < 8; i++)
    {
        bool bit = (byte >> (7 - i)) & 0x01; // MSB first
        byte_assembler_process_bit(handle, ctx, bit);
    }
}

static bit_stuffer_t stuffed_bits;

static void _send_stuffed_bytes(byte_assembler_handle_t *handle, decoder_handle_t *ctx,
                               const unsigned char *bytes, size_t count)
{
    for (size_t b = 0; b < count; b++)
    {
        for (int i = 7; i >= 0; i--)
        {
            bool output = false;
            bool consumed = false;
            bit_stuffer_process(&stuffed_bits, (bytes[b] >> i) & 0x01, &output, &consumed);
            byte_assembler_process_bit(handle, ctx, output);
        }
    }
}

void test_preamble_detection(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);

    byte_assembler_set_preamble(&byte_assembler_handle, 0x7E);

    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, 0x7E);

    TEST_ASSERT_TRUE(byte_assembler_handle.preamble_found);
    TEST_ASSERT_EQUAL_HEX8(0x7E, byte_assembler_handle.preamble_buffer);
}

void test_preamble_correction(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);

    byte_assembler_set_preamble(&byte_assembler_handle, 0x7E);

    // Random bits to offset any bit alignment
    for (int i = 0; i < 13; i++)
    {
        byte_assembler_process_bit(&byte_assembler_handle, &decoder_handle, 1);
    }

    TEST_ASSERT_FALSE(byte_assembler_handle.preamble_found);

    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, 0x7E);
    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, 0xCD);

    // Check for bit alignment
    TEST_ASSERT_EQUAL_HEX8(0xCD, last_processed_byte);
}

void test_byte_assembler_reset(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);

    byte_assembler_set_preamble(&byte_assembler_handle, 0x7E);

    // First detect preamble to set some internal state
    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, 0x7E);

    TEST_ASSERT_TRUE(byte_assembler_handle.preamble_found);

    byte_assembler_reset(&byte_assembler_handle);

    TEST_ASSERT_FALSE(byte_assembler_handle.preamble_found);
    TEST_ASSERT_EQUAL_HEX8(0, byte_assembler_handle.preamble_buffer);
    TEST_ASSERT_EQUAL_HEX8(0, byte_assembler_handle.current_byte);
    TEST_ASSERT_EQUAL_INT(0, byte_assembler_handle.bits_collected);
    TEST_ASSERT_EQUAL_INT(BYTE_ASSEMBLER_WAITING_FOR_PREAMBLE, byte_assembler_handle.state);
}

void test_msb_first_preamble_detection(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);

    byte_assembler_set_preamble(&byte_assembler_handle, 0x7E);

    LOG_ERROR("Sending over thing");
    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, 0x7E);

    TEST_ASSERT_TRUE(byte_assembler_handle.preamble_found);
    TEST_ASSERT_EQUAL_HEX8(0x7E, byte_assembler_handle.preamble_buffer);
}

void test_7e_bit_stuffed_packet(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);
    byte_assembler_set_preamble(&byte_assembler_handle, 0x7E);

    bit_stuffer_init(&stuffed_bits);
    // The 0x7E flag ends in a 0 and is un-stuffed, so the packet stuffer
    // starts with that bit as its last bit.
    stuffed_bits.initialized = true;
    stuffed_bits.last_bit = false;
    stuffed_bits.consecutive_count = 1;

    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, 0x7E);

    // Starts with six zero bits (0x01), which the old zero-run bug in the
    // bit stuffer/unstuffer mangled.
    const unsigned char packet[] = {0x01, 0x02, 0x00, 0xA1, 0x07, 0x4C, 0x84,
                                   0x4B, 0x4D, 0x37, 0x44, 0x45, 0x4A, 0x30};
    _send_stuffed_bytes(&byte_assembler_handle, &decoder_handle, packet, sizeof(packet));

    TEST_ASSERT_EQUAL_HEX8(0x30, last_processed_byte);
}

int main(void)
{
    UNITY_BEGIN();

    log_init(LOG_LEVEL_INFO);

    RUN_TEST(test_preamble_detection);
    RUN_TEST(test_preamble_correction);
    RUN_TEST(test_byte_assembler_reset);
    RUN_TEST(test_msb_first_preamble_detection);
    RUN_TEST(test_7e_bit_stuffed_packet);

    return UNITY_END();
}