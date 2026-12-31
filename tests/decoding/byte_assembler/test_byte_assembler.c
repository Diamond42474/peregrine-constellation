#include "unity.h"

#include "decoding/byte_assembler.h"
#include "encoding/bit_stuffer.h"
#include "c-logger.h"
#include "interface/pconfig.h"
#include <stdbool.h>

extern void mock_decoder_reset(void);
extern void mock_decoder_set_byte_processor(void (*processor)(unsigned char));
extern void mock_decoder_set_bit_processor(void (*processor)(bool));
extern void mock_decoder_set_packet_processor(void (*processor)(packet_t *));

static byte_assembler_handle_t byte_assembler_handle;
static decoder_handle_t decoder_handle;
static unsigned char last_processed_byte = 0;
static unsigned char received_bytes[64];
static size_t received_count = 0;

static void _test_byte_processor(unsigned char byte)
{
    last_processed_byte = byte;
    if (received_count < sizeof(received_bytes))
    {
        received_bytes[received_count++] = byte;
    }
}

void setUp(void)
{
    mock_decoder_reset();
    mock_decoder_set_byte_processor(_test_byte_processor);
    received_count = 0;
    last_processed_byte = 0;
}

void tearDown(void)
{
    byte_assembler_reset(&byte_assembler_handle);
}

static void _send_byte_as_bits(byte_assembler_handle_t *handle, decoder_handle_t *ctx, uint16_t value)
{
    for (int i = 0; i < 16; i++)
    {
        bool bit = (value >> (15 - i)) & 0x01; // MSB first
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
            bool bit = (bytes[b] >> i) & 0x01;
            bool output = false;
            bool consumed = false;

            // The stuffer can emit a stuffed bit without consuming the input
            // bit; keep feeding that bit until it is consumed.
            do
            {
                bit_stuffer_process(&stuffed_bits, bit, &output, &consumed);
                byte_assembler_process_bit(handle, ctx, output);
            } while (!consumed);
        }
    }
}

void test_preamble_detection(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);

    byte_assembler_set_preamble(&byte_assembler_handle, pconfigSYNC_WORD);

    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, pconfigSYNC_WORD);

    TEST_ASSERT_TRUE(byte_assembler_handle.preamble_found);
    TEST_ASSERT_EQUAL_HEX16(pconfigSYNC_WORD, byte_assembler_handle.preamble_buffer);
}

void test_preamble_correction(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);

    byte_assembler_set_preamble(&byte_assembler_handle, pconfigSYNC_WORD);

    // Random bits to offset any bit alignment
    for (int i = 0; i < 13; i++)
    {
        byte_assembler_process_bit(&byte_assembler_handle, &decoder_handle, 1);
    }

    TEST_ASSERT_FALSE(byte_assembler_handle.preamble_found);

    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, pconfigSYNC_WORD);
    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, 0xCD);

    // Check for bit alignment
    TEST_ASSERT_EQUAL_HEX8(0xCD, last_processed_byte);
}

void test_byte_assembler_reset(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);

    byte_assembler_set_preamble(&byte_assembler_handle, pconfigSYNC_WORD);

    // First detect preamble to set some internal state
    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, pconfigSYNC_WORD);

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

    byte_assembler_set_preamble(&byte_assembler_handle, pconfigSYNC_WORD);

    LOG_ERROR("Sending over thing");
    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, pconfigSYNC_WORD);

    TEST_ASSERT_TRUE(byte_assembler_handle.preamble_found);
    TEST_ASSERT_EQUAL_HEX16(pconfigSYNC_WORD, byte_assembler_handle.preamble_buffer);
}

void test_sync_bit_stuffed_packet(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);
    byte_assembler_set_preamble(&byte_assembler_handle, pconfigSYNC_WORD);

    bit_stuffer_init(&stuffed_bits);
    // The sync word ends in a 0 and is un-stuffed, so the packet stuffer
    // starts with that bit as its last bit.
    stuffed_bits.initialized = true;
    stuffed_bits.last_bit = false;
    // The sync bit is not data; start the run count at zero, matching the TX.
    stuffed_bits.consecutive_count = 0;

    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, pconfigSYNC_WORD);

    // Regression packet without long runs; the sync word preamble and the
    // both-bit stuffer are covered by the host stuffer/parser tests.
    const unsigned char packet[] = {0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA,
                                   0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0x55};
    _send_stuffed_bytes(&byte_assembler_handle, &decoder_handle, packet, sizeof(packet));

    TEST_ASSERT_EQUAL_HEX8(0x55, last_processed_byte);
}

void test_sync_packet_with_leading_zero_run(void)
{
    TEST_ASSERT_TRUE(byte_assembler_init(&byte_assembler_handle) == 0);
    byte_assembler_set_preamble(&byte_assembler_handle, pconfigSYNC_WORD);

    bit_stuffer_init(&stuffed_bits);
    stuffed_bits.initialized = true;
    stuffed_bits.last_bit = false;
    stuffed_bits.consecutive_count = 0;

    _send_byte_as_bits(&byte_assembler_handle, &decoder_handle, pconfigSYNC_WORD);

    // The leading 0x01 has a seven-zero run; the 0x0A/0x0F header fields
    // contain more runs.  This is the case that exposed the TX/RX run-count
    // mismatch (the 10th packet, ID 10, was the first to fail).
    const unsigned char packet[] = {0x01, 0x02, 0x0A, 0x0F, 0x08,
                                   0x55, 0xAA, 0x55};
    _send_stuffed_bytes(&byte_assembler_handle, &decoder_handle, packet, sizeof(packet));

    TEST_ASSERT_EQUAL_INT(sizeof(packet), received_count);
    TEST_ASSERT_EQUAL_MEMORY(packet, received_bytes, sizeof(packet));
}

int main(void)
{
    UNITY_BEGIN();

    log_init(LOG_LEVEL_INFO);

    RUN_TEST(test_preamble_detection);
    RUN_TEST(test_preamble_correction);
    RUN_TEST(test_byte_assembler_reset);
    RUN_TEST(test_msb_first_preamble_detection);
    RUN_TEST(test_sync_bit_stuffed_packet);
    RUN_TEST(test_sync_packet_with_leading_zero_run);

    return UNITY_END();
}