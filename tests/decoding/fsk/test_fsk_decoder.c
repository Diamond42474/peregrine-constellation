#include "unity.h"

#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "decoding/fsk_decoder.h"
#include "c-logger.h"
#include "interface/pconfig.h"

#define MAX_LOOPS 1000000 // Safety to prevent infinite loops in tests

#define F0 (1200.0f)
#define F1 (2200.0f)
#define POWER_THRESHOLD (0.1f)
#define SAMPLE_RATE (48000)
#define SYMBOL_SAMPLE_SIZE (40)      // 1200 baud at 48 kHz
#define SYMBOL_SAMPLE_SIZE_500 (96)  // 500 baud at 48 kHz
#define BUFFER_SYMBOL_COUNT (3)      // Minimum of 3 is good for timing recovery

extern void mock_decoder_reset(void);
extern void mock_decoder_set_bit_processor(void (*processor)(bool));

static decoder_handle_t decoder_handle;
static fsk_decoder_handle_t handle;
static uint16_t sample_buffer[500000];                            // Holds 6 symbols max
static bool bit_buffer[16384];                                                // Buffer for decoded bits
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

static void send_repeat(bool bit, int count)
{
    for (int i = 0; i < count; i++)
    {
        send_bit(bit);
    }
}

static void send_alternating(int count, bool start)
{
    for (int i = 0; i < count; i++)
    {
        send_bit((i % 2 == 0) == start);
    }
}

static void clear_bit_buffer(void)
{
    bool bit;
    while (circular_buffer_pop(&bit_circular_buffer, &bit) == 0)
    {
    }
}

// Pops bits one at a time so a decoder that emits extra or duplicate
    // bits fails loudly instead of looking like a correct frame.
static bool pop_two_bits(void)
{
    bool first = false;
    bool second = false;
    TEST_ASSERT_EQUAL(0, circular_buffer_pop(&bit_circular_buffer, &first));
    TEST_ASSERT_EQUAL(0, circular_buffer_pop(&bit_circular_buffer, &second));
    TEST_ASSERT_TRUE_MESSAGE(circular_buffer_count(&bit_circular_buffer) == 0,
                            "Leftover decoded bits after two-bit check");
    return second;
}

static bool pop_last_bit(void)
{
    bool bit = false;
    while (circular_buffer_pop(&bit_circular_buffer, &bit) == 0)
    {
    }
    TEST_ASSERT_TRUE_MESSAGE(circular_buffer_count(&bit_circular_buffer) == 0,
                            "Leftover decoded bits after one-bit check");
    return bit;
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

static int make_frame_bits(bool *bits, int max_bits, int preamble_bytes)
{
    uint8_t frame[512 + 2 + 7 + 32];
    for (int i = 0; i < preamble_bytes; i++)
    {
        frame[i] = 0xAA; // 0xAA timing preamble
    }
    frame[preamble_bytes] = 0xAB; // High byte of the 0xABBA sync word
    frame[preamble_bytes + 1] = 0xBA; // Low byte of the 0xABBA sync word

    uint8_t header[7] = {0x01, 0x02, 0x03, 0x11, 32, 0, 0};
    uint32_t state = 987654321u;
    for (int i = 0; i < 32; i++)
    {
        state = state * 1664525u + 1013904223u;
        frame[preamble_bytes + 10 + i] = (uint8_t)(state >> 16);
    }

    uint16_t crc = 0;
    crc += header[0] + header[1] + header[2] + header[3] + header[4];
    for (int i = 0; i < 32; i++)
    {
        crc += frame[preamble_bytes + 10 + i];
    }
    header[5] = (uint8_t)(crc >> 8);
    header[6] = (uint8_t)(crc & 0xFF);
    for (int i = 0; i < 7; i++)
    {
        frame[preamble_bytes + 2 + i] = header[i];
    }

    bool raw[20000];
    int nraw = 0;
    for (int b = 0; b < preamble_bytes + 2 + 7 + 32; b++)
    {
        for (int bit = 7; bit >= 0; bit--)
        {
            raw[nraw++] = (frame[b] >> bit) & 1;
        }
    }

    int n = 0;
    const int preamble_and_sync_bits = preamble_bytes * 8 + 16;
    for (int i = 0; i < preamble_and_sync_bits; i++)
    {
        bits[n++] = raw[i];
    }

    // HDLC both-bit stuffing: insert the opposite bit after five equal bits.
    int run = 0;
    int run_bit = 0;
    for (int i = preamble_and_sync_bits; i < nraw; i++)
    {
        bits[n++] = raw[i];
        if (run == 0 || raw[i] == run_bit)
        {
            if (++run == 5)
            {
                bits[n++] = !run_bit;
                run = 0;
            }
        }
        else
        {
            run_bit = raw[i];
            run = 1;
        }
    }
    return n;
}

static void process(void);

static void init_correlator_1200(void)
{
    TEST_ASSERT_TRUE(fsk_decoder_init(&handle) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_frequencies(&handle, 1200.0f, 2200.0f) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_power_threshold(&handle, POWER_THRESHOLD) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_sample_rate(&handle, 48000) == 0);
    TEST_ASSERT_TRUE(fsk_decoder_set_symbol_sample_size(&handle, SYMBOL_SAMPLE_SIZE, BUFFER_SYMBOL_COUNT) == 0);
    process(); // Initialize the decoder and consume any buffered setup.
}

static void send_signal(const bool *tx, int ntx, int sps)
{
    const int prefix_samples = 24000; // 0.5 s of leading silence
    const int tail_samples = 4800;
    const int sample_rate = 48000;
    static uint16_t signal[500000];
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

static void send_1200_signal(const bool *tx, int ntx)
{
    send_signal(tx, ntx, SYMBOL_SAMPLE_SIZE);
}

static void send_500_signal(const bool *tx, int ntx)
{
    send_signal(tx, ntx, SYMBOL_SAMPLE_SIZE_500);
}

static void check_frame_bits(const bool *received, int nrecv, const bool *tx, int ntx, int tx_sync_bits)
{
    // The 0xAA preamble is alternating and can hide a bit-phase offset, so
    // locate the 0xABBA sync and check the actual header/payload after it.
    const int sync_bits[16] = {1, 0, 1, 0, 1, 0, 1, 1,
                              1, 0, 1, 1, 1, 0, 1, 0};
    int sync_index = -1;
    for (int i = 0; i + 16 <= nrecv; i++)
    {
        bool match = true;
        for (int j = 0; j < 16; j++)
        {
            if (received[i + j] != sync_bits[j])
            {
                match = false;
                break;
            }
        }
        if (match)
        {
            sync_index = i;
            break;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(sync_index >= 0, "0xABBA sync not found in decoder output");

    const int tx_sync = tx_sync_bits;
    TEST_ASSERT_TRUE_MESSAGE(nrecv >= sync_index + (ntx - tx_sync),
                            "Decoder output is shorter than the frame");
    for (int i = 0; i < ntx - tx_sync; i++)
    {
        if (received[sync_index + i] != tx[tx_sync + i])
        {
            LOG_INFO("Mismatch at frame bit %d: got %d expected %d", i,
                     received[sync_index + i], tx[tx_sync + i]);
            LOG_INFO("Sync index %d, received %d, tx %d", sync_index, nrecv, ntx);
            TEST_FAIL_MESSAGE("Frame bit mismatch");
        }
    }
}

void test_correlator_1200(void)
{
    LOG_INFO("===== FULL-SYMBOL DECODER 1200 =====");
    init_correlator_1200();

    bool tx[20000];
    int ntx = make_frame_bits(tx, sizeof(tx) / sizeof(tx[0]), 32);
    TEST_ASSERT_TRUE(ntx > 0);

    send_1200_signal(tx, ntx);

    bool received[4096];
    int nrecv = 0;
    bool bit = false;
    while (circular_buffer_pop(&bit_circular_buffer, &bit) == 0 && nrecv < (int)(sizeof(received) / sizeof(received[0])))
    {
        received[nrecv++] = bit;
    }

    check_frame_bits(received, nrecv, tx, ntx, 32 * 8);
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
    circular_buffer_static_init(&decoder_handle.input_buffer, sample_buffer, sizeof(uint16_t), sizeof(sample_buffer) / sizeof(uint16_t));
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
    send_silence(24000); // 0.5 s of silence, like the full-frame test

    // fsk decoder requires 3x symbol size to reliably detect signal and recover timing,
    // so we need to send multiple bits to get it into the decoding state

    // The decoder needs a short training sequence before the bit under test.
    send_alternating(512, false);
    process();
    clear_bit_buffer();
    send_bit(false);
    send_bit(false);
    process();
    bool bit = pop_two_bits();
    TEST_ASSERT_EQUAL(false, bit);
}

void detect_signal(void)
{
    init();
    LOG_INFO("===== DETECT SIGNAL =====");
    send_silence(24000); // 0.5 s of silence, like the full-frame test

    // Send 5 symbols worth of noise
    for (int i = 0; i < 5; i++)
    {
        send_noise(SYMBOL_SAMPLE_SIZE);
        process();
    }

    // Send training so the squelch/timing lock is established after noise.
    send_alternating(512, false);
    process();
    clear_bit_buffer();
    send_bit(false);
    send_bit(false);
    process();
    bool bit = pop_two_bits();
    TEST_ASSERT_EQUAL(false, bit);

    send_noise(SYMBOL_SAMPLE_SIZE); // Send noise to flush out the bit
    process();
    send_silence(24000);
    send_alternating(512, false);
    process();
    clear_bit_buffer();
    send_bit(false);
    process();
    bit = pop_last_bit();
    TEST_ASSERT_EQUAL(false, bit);
}

void timing_recovery(void)
{
    init();
    LOG_INFO("===== TIMING RECOVERY =====");
    send_silence(24000); // 0.5 s of silence, like the full-frame test

    // Send noise to fill the buffer and force it be out of sync
    for (int i = 0; i < 3; i++)
    {
        send_noise(SYMBOL_SAMPLE_SIZE);
        process();
    }
    send_noise(SYMBOL_SAMPLE_SIZE / 2); // Make sure we're about 1/2 symbol offset so if it doesn't recover timing it will decode the next bit wrong
    process();

    // Send training after the noise/offset so timing recovery is exercised.
    send_alternating(512, true);
    process();
    clear_bit_buffer();
    send_bit(true);
    send_bit(true);
    process();

    bool bit = pop_two_bits();
    TEST_ASSERT_EQUAL(true, bit);
}

int main(void)
{
    UNITY_BEGIN();

    log_init(LOG_LEVEL_DEBUG);

    RUN_TEST(init);
    RUN_TEST(simple_bit_decoding);
    RUN_TEST(detect_signal);
    RUN_TEST(timing_recovery);
    RUN_TEST(test_correlator_1200);

    return UNITY_END();
}