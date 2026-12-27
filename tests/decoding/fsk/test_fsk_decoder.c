#include "unity.h"

#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "decoding/fsk_decoder.h"
#include "c-logger.h"
#include "samples.h"
#include "baud32.h"
#include "interface/pconfig.h"

#define MAX_LOOPS 1000000 // Safety to prevent infinite loops in tests

#define F0 (1200.0f)
#define F1 (2200.0f)
// Fixture-specific threshold: the 32-baud/79200 Hz recorded sample needs the
// old 0.5 behavior. Do not inherit pconfigFSK_POWER_THRESHOLD, which is tuned
// for the 500 baud/48000 Hz production path.
#define POWER_THRESHOLD (0.5f)
#define SAMPLE_RATE (79200)       // Based off decoder_example.c calculated for 32 baud
#define SYMBOL_SAMPLE_SIZE (2475) // Based off decoder_example.c calculated for 32 baud
#define BUFFER_SYMBOL_COUNT (3)   // Minimum of 3 is good for timing recovery

extern void mock_decoder_reset(void);
extern void mock_decoder_set_bit_processor(void (*processor)(bool));

static decoder_handle_t decoder_handle;
static fsk_decoder_handle_t handle;
static uint16_t sample_buffer[SYMBOL_SAMPLE_SIZE * BUFFER_SYMBOL_COUNT * 2]; // Holds 6 symbols max
static bool bit_buffer[1024];                                                // Buffer for decoded bits
static circular_buffer_t bit_circular_buffer;

void bit_cb(bool bit)
{
    // LOG_DEBUG("Decoded bit: %d", bit);
    circular_buffer_push(&bit_circular_buffer, &bit);
}

void generate_sine_wave(uint16_t *buffer, float frequency, float sample_rate, uint32_t sample_count)
{
    const float amplitude = 2047.0f; // Half of 12-bit range
    const float offset = 2048.0f;    // Center value for unsigned 12-bit

    for (uint32_t i = 0; i < sample_count; i++)
    {
        float t = (float)i / sample_rate; // Time in seconds
        float value = sinf(2.0f * M_PI * frequency * t);
        buffer[i] = (uint16_t)(offset + amplitude * value);
    }
}

void generate_noise(uint16_t *buffer, float sample_rate, uint32_t sample_count)
{
    const int center = 2048;        // Half of 12-bit uint range
    const int amplitude = 2048; // Max deviation from center (adjust for desired noise level)

    for (uint32_t i = 0; i < sample_count; i++)
    {

        // Generate value in range [-amplitude, +amplitude]
        int range = (rand() % (2 * amplitude + 1)) - amplitude;

        int result = center + range;

        // Clamp to valid 12-bit range (0–4095)
        if (result < 0)
        {
            result = 0;
        }
        if (result > 4095)
        {
            result = 4095;
        }

        buffer[i] = (uint16_t)result;
    }
}

void send_bit(bool bit)
{
    uint16_t buffer[SYMBOL_SAMPLE_SIZE];
    if (bit)
    {
        generate_sine_wave(buffer, F1, SAMPLE_RATE, SYMBOL_SAMPLE_SIZE);
    }
    else
    {
        generate_sine_wave(buffer, F0, SAMPLE_RATE, SYMBOL_SAMPLE_SIZE);
    }
    for (int i = 0; i < SYMBOL_SAMPLE_SIZE; i++)
    {
        circular_buffer_push(&decoder_handle.input_buffer, &buffer[i]);
    }
}

void send_partial_bit(bool bit, size_t sample_count)
{
    uint16_t buffer[sample_count];
    if (bit)
    {
        generate_sine_wave(buffer, F1, SAMPLE_RATE, sample_count);
    }
    else
    {
        generate_sine_wave(buffer, F0, SAMPLE_RATE, sample_count);
    }
    for (size_t i = 0; i < sample_count; i++)
    {
        circular_buffer_push(&decoder_handle.input_buffer, &buffer[i]);
    }
}

void send_noise(int sample_count)
{
    uint16_t buffer[sample_count];
    generate_noise(buffer, SAMPLE_RATE, sample_count);
    for (int i = 0; i < sample_count; i++)
    {
        circular_buffer_push(&decoder_handle.input_buffer, &buffer[i]);
    }
}

void send_silence(int sample_count)
{
    uint16_t buffer[sample_count];
    memset(buffer, 4096 / 2, sizeof(buffer)); // Center value for unsigned 12-bit (silence)
    for (int i = 0; i < sample_count; i++)
    {
        circular_buffer_push(&decoder_handle.input_buffer, &buffer[i]);
    }
}

static void send_samples(uint16_t *samples, size_t sample_count)
{
    for (size_t i = 0; i < sample_count; i++)
    {
        circular_buffer_push(&decoder_handle.input_buffer, &samples[i]);
    }
}

static int make_frame_bits(bool *bits, int max_bits)
{
    uint8_t frame[16 + 1 + 7 + 32];
    for (int i = 0; i < 16; i++)
    {
        frame[i] = 0xAA; // 128-bit timing preamble
    }
    frame[16] = 0x7E; // APRS/HDLC sync flag

    uint8_t header[7] = {0x01, 0x02, 0x03, 0x11, 32, 0, 0};
    uint32_t state = 987654321u;
    for (int i = 0; i < 32; i++)
    {
        state = state * 1664525u + 1013904223u;
        frame[24 + i] = (uint8_t)(state >> 16);
    }

    uint16_t crc = 0;
    crc += header[0] + header[1] + header[2] + header[3] + header[4];
    for (int i = 0; i < 32; i++)
    {
        crc += frame[24 + i];
    }
    header[5] = (uint8_t)(crc >> 8);
    header[6] = (uint8_t)(crc & 0xFF);
    for (int i = 0; i < 7; i++)
    {
        frame[17 + i] = header[i];
    }

    bool raw[20000];
    int nraw = 0;
    for (int b = 0; b < 17; b++)
    {
        for (int bit = 7; bit >= 0; bit--)
        {
            raw[nraw++] = (frame[b] >> bit) & 1;
        }
    }

    int n = 0;
    const int preamble_and_sync_bits = 16 * 8 + 8;
    for (int i = 0; i < preamble_and_sync_bits; i++)
    {
        bits[n++] = raw[i];
    }

    // Bit-stuff only the packet that follows the sync flag.
    int run = 0;
    for (int i = preamble_and_sync_bits; i < nraw; i++)
    {
        bits[n++] = raw[i];
        if (raw[i])
        {
            if (++run == 5)
            {
                bits[n++] = false;
                run = 0;
            }
        }
        else
        {
            run = 0;
        }
    }
    return n;
}

static void process(void);

static void init_correlator_1200(void)
{
    TEST_ASSERT_TRUE(fsk_decoder_init(&handle) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_mode(&handle, FSK_DECODER_MODE_CORRELATOR) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_frequencies(&handle, 1200.0f, 2200.0f) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_power_threshold(&handle, 0.10f) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_sample_rate(&handle, 48000) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_symbol_sample_size(&handle, 40, 32) == 0);
    process(); // Initialize the correlator and consume any buffered setup.
}

static void send_1200_signal(const bool *tx, int ntx)
{
    const int prefix_samples = 24000; // 0.5 s of leading silence
    const int tail_samples = 4800;
    const int sps = 40;
    const int sample_rate = 48000;
    static uint16_t signal[50000];
    int signal_len = prefix_samples + ntx * sps + tail_samples;

    double phase = 0.0;
    for (int i = 0; i < signal_len; i++)
    {
        if (i < prefix_samples)
        {
            signal[i] = 2048;
            continue;
        }

        int symbol = (i - prefix_samples) / sps;
        if (symbol >= ntx)
        {
            symbol = ntx - 1;
        }
        float frequency = tx[symbol] ? 2200.0f : 1200.0f;
        phase += 2.0 * M_PI * (double)frequency / sample_rate;
        float value = 2047.0f * sinf(phase);
        int sample = (int)(2048.0f + value);
        if (sample < 0) sample = 0;
        if (sample > 4095) sample = 4095;
        signal[i] = (uint16_t)sample;
    }

    const int chunk = 2048;
    for (int offset = 0; offset < signal_len; offset += chunk)
    {
        int count = signal_len - offset;
        if (count > chunk) count = chunk;
        for (int i = 0; i < count; i++)
        {
            circular_buffer_push(&decoder_handle.input_buffer, &signal[offset + i]);
        }
        process();
    }
}

void test_correlator_1200(void)
{
    LOG_INFO("===== FULL-SYMBOL CORRELATOR 1200 =====");
    init_correlator_1200();

    bool tx[20000];
    int ntx = make_frame_bits(tx, sizeof(tx) / sizeof(tx[0]));
    TEST_ASSERT_TRUE(ntx > 0);

    send_1200_signal(tx, ntx);

    bool received[4096];
    int nrecv = 0;
    bool bit = false;
    while (circular_buffer_pop(&bit_circular_buffer, &bit) == 0 && nrecv < (int)(sizeof(received) / sizeof(received[0])))
    {
        received[nrecv++] = bit;
    }

    int preamble_index = -1;
    const int preamble_bits = 128;
    for (int i = 0; i + preamble_bits <= nrecv; i++)
    {
        bool match = true;
        for (int j = 0; j < preamble_bits; j++)
        {
            if (received[i + j] != ((j & 1) == 0))
            {
                match = false;
                break;
            }
        }
        if (match)
        {
            preamble_index = i;
            break;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(preamble_index >= 0, "Preamble not found in correlator output");

    TEST_ASSERT_TRUE_MESSAGE(nrecv >= preamble_index + ntx, "Correlator output is shorter than the frame");
    for (int i = 0; i < ntx; i++)
    {
        if (received[preamble_index + i] != tx[i])
        {
            LOG_INFO("Correlator mismatch at frame bit %d: got %d expected %d", i, received[preamble_index + i], tx[i]);
            LOG_INFO("Preamble index %d, received %d, tx %d", preamble_index, nrecv, ntx);
            TEST_FAIL_MESSAGE("Correlator frame bit mismatch");
        }
    }
}

typedef struct
{
    float alpha;
    float y_prev;
} lowpass_t;

// Initialize filter
void lowpass_init(lowpass_t *filt, float cutoff_hz, float sample_rate)
{
    float dt = 1.0f / sample_rate;
    float RC = 1.0f / (2.0f * 3.14159265f * cutoff_hz);
    filt->alpha = dt / (RC + dt);
    filt->y_prev = 0.0f;
}

// Process one sample
uint16_t lowpass_process(lowpass_t *filt, uint16_t input)
{
    // Convert to float (center if needed)
    float x = (float)input;

    float y = filt->y_prev + filt->alpha * (x - filt->y_prev);
    filt->y_prev = y;

    // Clamp back to uint16_t range
    if (y < 0)
        y = 0;
    if (y > 65535)
        y = 65535;

    return (uint16_t)y;
}

void process(void)
{
    for (int i = 0; i < MAX_LOOPS; i++)
    {
        if (circular_buffer_is_empty(&decoder_handle.input_buffer))
        {
            break;
        }
        fsk_decoder_task(&handle, &decoder_handle);

        if (i == MAX_LOOPS - 1)
        {
            TEST_FAIL_MESSAGE("FSK decoder did not finish processing in expected time");
        }
    }
}

void setUp(void)
{
    memset(&decoder_handle, 0, sizeof(decoder_handle));
    memset(&handle, 0, sizeof(handle));
    memset(sample_buffer, 0, sizeof(sample_buffer));
    circular_buffer_static_init(&decoder_handle.input_buffer, sample_buffer, sizeof(uint16_t), BUFFER_SYMBOL_COUNT * SYMBOL_SAMPLE_SIZE * 2);
    circular_buffer_static_init(&bit_circular_buffer, bit_buffer, sizeof(bool), sizeof(bit_buffer) / sizeof(bool));
    mock_decoder_set_bit_processor(bit_cb);
}

void tearDown(void)
{
    mock_decoder_reset();
    circular_buffer_reset(&decoder_handle.input_buffer);
    circular_buffer_reset(&bit_circular_buffer);
}

void init(void)
{
    LOG_INFO("===== INIT =====");
    TEST_ASSERT_TRUE(fsk_decoder_init(&handle) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_frequencies(&handle, F0, F1) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_power_threshold(&handle, POWER_THRESHOLD) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_sample_rate(&handle, SAMPLE_RATE) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_symbol_sample_size(&handle, SYMBOL_SAMPLE_SIZE, BUFFER_SYMBOL_COUNT) == 0);
    process(); // Make sure it initializes everything
}

void simple_bit_decoding(void)
{
    init();
    LOG_INFO("===== SIMPLE BIT DECODING =====");

    // fsk decoder requires 3x symbol size to reliably detect signal and recover timing,
    // so we need to send multiple bits to get it into the decoding state

    send_bit(0); // The bit we're looking for
    send_silence(SYMBOL_SAMPLE_SIZE);
    send_silence(SYMBOL_SAMPLE_SIZE);
    process();
    bool bit = 1; // Opposite of what it should be to ensure it gets updated
    TEST_ASSERT_EQUAL_MESSAGE(1, circular_buffer_count(&bit_circular_buffer), "We should have 1 bit ready to process");
    TEST_ASSERT_TRUE_MESSAGE(circular_buffer_pop(&bit_circular_buffer, &bit) == 0, "Failed to pop bit from circular buffer");
    TEST_ASSERT_EQUAL(false, bit);
}

void detect_signal(void)
{
    init();
    LOG_INFO("===== DETECT SIGNAL =====");

    // Send 5 symbols worth of noise
    for (int i = 0; i < 5; i++)
    {
        send_noise(SYMBOL_SAMPLE_SIZE);
        process();
    }

    bool bit = 1;
    TEST_ASSERT_TRUE_MESSAGE(circular_buffer_pop(&bit_circular_buffer, &bit) != 0, "Unexpectedly decoded a bit from noise");

    send_bit(0); // Send a valid bit to ensure it can still decode after noise
    process();

    send_noise(SYMBOL_SAMPLE_SIZE); // Send noise to flush out the bit and force it to rely on signal detection for the next bit
    process();

    bit = 1;
    TEST_ASSERT_EQUAL_MESSAGE(1, circular_buffer_count(&bit_circular_buffer), "We should have 1 bit ready to process");
    TEST_ASSERT_TRUE_MESSAGE(circular_buffer_pop(&bit_circular_buffer, &bit) == 0, "Failed to pop bit from circular buffer after noise");
    TEST_ASSERT_EQUAL(bit, false);
}

void timing_recovery(void)
{
    init();
    LOG_INFO("===== TIMING RECOVERY =====");

    // Send noise to fill the buffer and force it be out of sync
    for (int i = 0; i < 3; i++)
    {
        send_noise(SYMBOL_SAMPLE_SIZE);
        process();
    }
    send_noise(SYMBOL_SAMPLE_SIZE / 2); // Make sure we're about 1/2 symbol offset so if it doesn't recover timing it will decode the next bit wrong
    process();

    // Now send a valid bit and see if it can recover timing and decode it
    send_bit(1);
    process();

    // Ensure we can flush out the valid bit
    send_noise(SYMBOL_SAMPLE_SIZE);
    process();

    bool bit = 0;
    TEST_ASSERT_EQUAL_MESSAGE(1, circular_buffer_count(&bit_circular_buffer), "We should have 1 bit ready to process");
    TEST_ASSERT_TRUE_MESSAGE(circular_buffer_pop(&bit_circular_buffer, &bit) == 0, "Failed to pop bit from circular buffer after timing recovery");
    TEST_ASSERT_EQUAL(bit, true);
}

void auto_timing_recovery(void)
{
    init();
    LOG_INFO("===== AUTO TIMING RECOVERY =====");

    // Send noise to fill the buffer and force it be out of sync
    for (int i = 0; i < 3; i++)
    {
        send_noise(SYMBOL_SAMPLE_SIZE);
        process();
    }
    send_noise(SYMBOL_SAMPLE_SIZE / 2);
    process();

    // Now send a valid bit and see if it can recover timing and decode it
    send_bit(1);
    process();

    send_noise(SYMBOL_SAMPLE_SIZE); // Send noise to flush out the bit and force it to rely on timing recovery for the next bit
    process();

    bool bit = 0;
    TEST_ASSERT_EQUAL_MESSAGE(1, circular_buffer_count(&bit_circular_buffer), "We should have 1 bit ready to process");
    TEST_ASSERT_TRUE_MESSAGE(circular_buffer_pop(&bit_circular_buffer, &bit) == 0, "Failed to pop bit from circular buffer after auto timing recovery");
    TEST_ASSERT_EQUAL(1, bit);

    for (int i = 0; i < 3; i++)
    {
        send_noise(SYMBOL_SAMPLE_SIZE);
        process();
    }
    send_noise(SYMBOL_SAMPLE_SIZE / 2); // Make sure we're about 1/2 symbol offset so if it doesn't recover timing it will decode the next bit wrong
    process();

    send_bit(0);
    process();
    send_bit(1);
    process();
    send_bit(0);

    for (int i = 0; i < 10; i++)
    {
        send_noise(SYMBOL_SAMPLE_SIZE);
        process();
    }

    bit = 1;
    TEST_ASSERT_EQUAL_MESSAGE(3, circular_buffer_count(&bit_circular_buffer), "We should have 3 bits ready to process");

    circular_buffer_pop(&bit_circular_buffer, &bit);
    TEST_ASSERT_EQUAL(0, bit);
    circular_buffer_pop(&bit_circular_buffer, &bit);
    TEST_ASSERT_EQUAL(1, bit);
    circular_buffer_pop(&bit_circular_buffer, &bit);
    TEST_ASSERT_EQUAL(0, bit);
}

void test_baud32(void)
{
    LOG_INFO("===== TEST BAUD32 SAMPLES =====");
    TEST_ASSERT_TRUE(fsk_decoder_init(&handle) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_frequencies(&handle, 1200, 2200) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_power_threshold(&handle, POWER_THRESHOLD) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_sample_rate(&handle, BAUD32_SAMPLE_RATE) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_symbol_sample_size(&handle, BAUD32_SYMBOL_SAMPLE_SIZE, BUFFER_SYMBOL_COUNT) == 0);
    process(); // Make sure it initializes everything

    LOG_INFO("Sending recorded samples...");
    for (int i = 0; i < BAUD32_SAMPLES_LEN; i++)
    {
        send_samples(&baud32_samples[i], 1);
        process();
    }
    LOG_WARN("===== END OF BAUD32 TEST =====");

    TEST_ASSERT_EQUAL(BAUD32_TRUTH_TABLE_LEN, circular_buffer_count(&bit_circular_buffer));
    // Check that the decoded bits match the truth table
    for (int i = 0; i < circular_buffer_count(&bit_circular_buffer); i++)
    {
        bool bit;
        circular_buffer_pop(&bit_circular_buffer, &bit);
        TEST_ASSERT_EQUAL_MESSAGE(baud32_truth_table[i], bit, "Decoded bit does not match truth table");
    }
}

int main(void)
{
    UNITY_BEGIN();

    log_init(LOG_LEVEL_DEBUG);

    RUN_TEST(init);
    RUN_TEST(simple_bit_decoding);
    RUN_TEST(detect_signal);
    RUN_TEST(timing_recovery);
    RUN_TEST(auto_timing_recovery);
    RUN_TEST(test_baud32);
    RUN_TEST(test_correlator_1200);

    return UNITY_END();
}