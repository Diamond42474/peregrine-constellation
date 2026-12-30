/**
 * @file fsk_decoder.c
 *
 * Non-coherent AFSK demodulator:
 *   difference filter -> sliding one-symbol correlator per tone
 *   -> bit clock steered by tone changes -> squelch -> decoder_process_bit()
 *
 * The per-sample path is integer only. Float is used once per symbol (squelch)
 * and once per sample to compare the two tone energies (single precision FPU).
 * It knows nothing about preambles, sync words or packets.
 */
#include "decoding/fsk_decoder.h"

#include <math.h>
#include <string.h>

#include "c-logger.h"
#include "interface/debug.h"
#include "interface/pconfig.h"

#define SINE_BITS (10)
#define SINE_SIZE (1 << SINE_BITS)
#define SINE_AMPLITUDE (2047) // 12-bit sample * this * 256 samples fits int32

#define CLOCK_GAIN_SHIFT (3)     // Correct 1/8 of the timing error per tone change
#define CLOCK_HALF (0x80000000u) // Tone changes belong half way through the clock

// Squelch. It opens when tone changes arrive on a steady bit clock and the
// window holds some tone energy. Timing errors are in clock units.
#ifndef SQUELCH_OPEN_ERROR
#define SQUELCH_OPEN_ERROR (687194767u) // average error below 0.16 symbol
#endif
#ifndef SQUELCH_CLOSE_ERROR
#define SQUELCH_CLOSE_ERROR (858993459u) // average error above 0.20 symbol
#endif
#define SQUELCH_ERROR_SHIFT (3)       // Averaged over about 8 tone changes
#define SQUELCH_NO_SIGNAL (1u << 30)  // 0.25 symbol: what random timing gives
#define SQUELCH_HANG_SYMBOLS (2)      // Weak symbols in a row before closing

static int16_t sine_table[SINE_SIZE];
static bool sine_ready = false;

static void _build_sine_table(void);
static int _configure(fsk_decoder_handle_t *handle);
static int _process_sample(uint16_t sample, fsk_decoder_handle_t *handle, decoder_handle_t *ctx);
static int _process_afsk_samples(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);
static void _reconfigure_on_next_task(fsk_decoder_handle_t *handle);

int fsk_decoder_init(fsk_decoder_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    memset(handle, 0, sizeof(*handle));
    handle->configs.buffer_symbol_count = 1;
    handle->state = FSK_DECODER_STATE_INITIALIZING;

    return 0;
}

int fsk_decoder_deinit(fsk_decoder_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    handle->signal_detected = false;
    handle->state = FSK_DECODER_STATE_UNINITIALIZED;

    return 0;
}

int fsk_decoder_set_symbol_sample_size(fsk_decoder_handle_t *handle, size_t _symbol_sample_size, size_t _buffer_symbol_count)
{
    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    if (_symbol_sample_size < 2 || _symbol_sample_size > FSK_DECODER_MAX_SYMBOL_SAMPLES)
    {
        LOG_ERROR("Symbol sample size must be 2..%d", FSK_DECODER_MAX_SYMBOL_SAMPLES);
        return -1;
    }

    if (_buffer_symbol_count == 0)
    {
        LOG_ERROR("Buffer symbol count must be greater than 0");
        return -1;
    }

    handle->configs.symbol_sample_size = (int)_symbol_sample_size;
    handle->configs.buffer_symbol_count = (int)_buffer_symbol_count;
    _reconfigure_on_next_task(handle);

    return 0;
}

int fsk_decoder_set_sample_rate(fsk_decoder_handle_t *handle, int sample_rate)
{
    if (!handle || sample_rate <= 0)
    {
        LOG_ERROR("Invalid handle or sample rate");
        return -1;
    }

    handle->configs.sample_rate = sample_rate;
    _reconfigure_on_next_task(handle);

    return 0;
}

int fsk_decoder_set_frequencies(fsk_decoder_handle_t *handle, float freq_0, float freq_1)
{
    if (!handle || freq_0 <= 0 || freq_1 <= 0 || freq_0 == freq_1)
    {
        LOG_ERROR("Invalid handle or frequencies");
        return -1;
    }

    handle->configs.freq_0 = freq_0;
    handle->configs.freq_1 = freq_1;
    _reconfigure_on_next_task(handle);

    return 0;
}

int fsk_decoder_set_power_threshold(fsk_decoder_handle_t *handle, float _threshold)
{
    if (!handle || _threshold <= 0.0f || _threshold >= 1.0f)
    {
        LOG_ERROR("Squelch threshold must be between 0 and 1");
        return -1;
    }

    handle->configs.power_threshold = _threshold;

    return 0;
}

int fsk_decoder_reset_symbol_timing(fsk_decoder_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    handle->clock = 0;
    handle->last_bit = false;

    return 0;
}

int fsk_decoder_task(fsk_decoder_handle_t *handle, decoder_handle_t *ctx)
{
    if (!handle || !ctx)
    {
        LOG_ERROR("FSK decoder handle or context is NULL");
        return -1;
    }

    switch (handle->state)
    {
    case FSK_DECODER_STATE_INITIALIZING:
        if (_configure(handle))
        {
            return -1;
        }
        handle->state = FSK_DECODER_STATE_IDLE;
        break;
    case FSK_DECODER_STATE_IDLE:
        if (!circular_buffer_is_empty(&ctx->input_buffer))
        {
            handle->state = FSK_DECODER_STATE_DECODING;
        }
        break;
    case FSK_DECODER_STATE_DECODING:
        if (circular_buffer_is_empty(&ctx->input_buffer))
        {
            handle->state = FSK_DECODER_STATE_IDLE;
            break;
        }
        return _process_afsk_samples(handle, ctx);
    default:
        LOG_ERROR("FSK decoder is uninitialized");
        return -1;
    }

    return 0;
}

bool fsk_decoder_busy(fsk_decoder_handle_t *handle, decoder_handle_t *ctx)
{
    if (!handle || !ctx)
    {
        LOG_ERROR("FSK decoder handle or context is NULL");
        return false;
    }

    return circular_buffer_count(&ctx->input_buffer) >= (size_t)handle->configs.symbol_sample_size * handle->configs.buffer_symbol_count;
}

bool fsk_decoder_signal_detected(fsk_decoder_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return false;
    }

    return handle->signal_detected;
}

static void _reconfigure_on_next_task(fsk_decoder_handle_t *handle)
{
    if (handle->state == FSK_DECODER_STATE_IDLE || handle->state == FSK_DECODER_STATE_DECODING)
    {
        handle->state = FSK_DECODER_STATE_INITIALIZING;
    }
}

static void _build_sine_table(void)
{
    if (sine_ready)
    {
        return;
    }

    for (int i = 0; i < SINE_SIZE; i++)
    {
        sine_table[i] = (int16_t)lrintf((float)SINE_AMPLITUDE * sinf(6.28318530718f * (float)i / (float)SINE_SIZE));
    }
    sine_ready = true;
}

static int _configure(fsk_decoder_handle_t *handle)
{
    const uint32_t n = (uint32_t)handle->configs.symbol_sample_size;

    if (n == 0 || handle->configs.sample_rate <= 0 || handle->configs.freq_0 <= 0 ||
        handle->configs.freq_1 <= 0 || handle->configs.power_threshold <= 0)
    {
        LOG_ERROR("FSK decoder is not fully configured");
        return -1;
    }

    _build_sine_table();

    const float freq[2] = {handle->configs.freq_0, handle->configs.freq_1};
    for (int tone = 0; tone < 2; tone++)
    {
        handle->phase[tone] = 0;
        handle->phase_inc[tone] = (uint32_t)((double)freq[tone] * 4294967296.0 / handle->configs.sample_rate + 0.5);
        handle->phase_lag[tone] = handle->phase_inc[tone] * n; // wraps modulo 2^32
        handle->sum_i[tone] = 0;
        handle->sum_q[tone] = 0;
    }

    memset(handle->history, 0, sizeof(handle->history));
    handle->history_pos = 0;
    handle->window_energy = 0;
    handle->primed = false;

    handle->clock_step = (uint32_t)(4294967296.0 / n + 0.5);
    handle->purity_scale = 2.0f / ((float)n * (float)SINE_AMPLITUDE * (float)SINE_AMPLITUDE);
    handle->weak_symbols = 0;
    handle->timing_error = SQUELCH_NO_SIGNAL;
    handle->signal_detected = false;
    fsk_decoder_reset_symbol_timing(handle);

    LOG_INFO("FSK decoder configured: %u samples/symbol", (unsigned)n);

    return 0;
}

static inline void _correlate(fsk_decoder_handle_t *handle, int tone, int32_t x, int32_t x_old)
{
    const uint32_t phase = handle->phase[tone];
    const uint32_t old = phase - handle->phase_lag[tone]; // phase used for x_old
    const uint32_t i = phase >> (32 - SINE_BITS);
    const uint32_t j = old >> (32 - SINE_BITS);

    // Add the newest product and remove exactly the one leaving the window
    handle->sum_i[tone] += x * sine_table[(i + SINE_SIZE / 4) & (SINE_SIZE - 1)] -
                           x_old * sine_table[(j + SINE_SIZE / 4) & (SINE_SIZE - 1)];
    handle->sum_q[tone] += x * sine_table[i] - x_old * sine_table[j];
    handle->phase[tone] = phase + handle->phase_inc[tone];
}

static inline float _energy(const fsk_decoder_handle_t *handle, int tone)
{
    const float i = (float)handle->sum_i[tone];
    const float q = (float)handle->sum_q[tone];
    return i * i + q * q;
}

// Called once per symbol
static void _update_squelch(fsk_decoder_handle_t *handle, float best_energy)
{
    // Fraction of the window's energy that is one of the two tones
    float purity = 0.0f;
    if (handle->window_energy != 0)
    {
        purity = best_energy * handle->purity_scale / (float)handle->window_energy;
    }

    if (purity >= handle->configs.power_threshold)
    {
        handle->weak_symbols = 0;
    }
    else if (handle->weak_symbols < SQUELCH_HANG_SYMBOLS)
    {
        handle->weak_symbols++;
    }

    const uint32_t limit = handle->signal_detected ? SQUELCH_CLOSE_ERROR : SQUELCH_OPEN_ERROR;
    handle->signal_detected = handle->timing_error < limit &&
                              handle->weak_symbols < SQUELCH_HANG_SYMBOLS;
}

static int _process_sample(uint16_t sample, fsk_decoder_handle_t *handle, decoder_handle_t *ctx)
{
#if pconfig_DEBUG_RECORDING_ENABLED
    debug_handle_recording(sample);
#endif

    if (!handle->primed)
    {
        handle->prev_sample = sample;
        handle->primed = true;
    }

    // Difference filter: removes the ADC DC offset and boosts the higher tone
    const int32_t x = (int32_t)sample - (int32_t)handle->prev_sample;
    handle->prev_sample = sample;

    const uint32_t pos = handle->history_pos;
    const int32_t x_old = handle->history[pos];
    handle->history[pos] = (int16_t)x;
    handle->history_pos = (pos + 1u == (uint32_t)handle->configs.symbol_sample_size) ? 0u : pos + 1u;
    handle->window_energy += (uint32_t)(x * x) - (uint32_t)(x_old * x_old);

    _correlate(handle, 0, x, x_old);
    _correlate(handle, 1, x, x_old);

    const float e0 = _energy(handle, 0);
    const float e1 = _energy(handle, 1);
    const bool bit = e1 > e0;

    if (bit != handle->last_bit)
    {
        const int32_t error = (int32_t)(CLOCK_HALF - handle->clock);
        const uint32_t size = error < 0 ? 0u - (uint32_t)error : (uint32_t)error;
        handle->timing_error += (size >> SQUELCH_ERROR_SHIFT) - (handle->timing_error >> SQUELCH_ERROR_SHIFT);
        handle->clock += (uint32_t)(error >> CLOCK_GAIN_SHIFT);
        handle->last_bit = bit;
    }

    const uint32_t previous = handle->clock;
    handle->clock += handle->clock_step;
    if (handle->clock >= previous)
    {
        return 0; // not a sampling instant yet
    }

    _update_squelch(handle, bit ? e1 : e0);
    if (handle->signal_detected && decoder_process_bit(ctx, bit))
    {
        LOG_ERROR("Failed to process decoded bit");
        return -1;
    }

    return 0;
}

static int _process_afsk_samples(fsk_decoder_handle_t *handle, decoder_handle_t *ctx)
{
    int ret = 0;
    uint16_t sample;

    for (size_t processed = 0;
         processed < pconfigDECODER_MAX_SAMPLES_PER_TASK && !circular_buffer_is_empty(&ctx->input_buffer);
         processed++)
    {
        if (circular_buffer_pop(&ctx->input_buffer, &sample))
        {
            LOG_ERROR("Failed to pop sample from circular buffer");
            return -1;
        }
        if (_process_sample(sample, handle, ctx))
        {
            ret = -1; // keep draining so the input buffer cannot back up
        }
    }

    return ret;
}