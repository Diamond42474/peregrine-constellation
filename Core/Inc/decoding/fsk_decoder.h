#ifndef FSK_DECODER_H
#define FSK_DECODER_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "utils/circular_buffer.h"
#include "decoding/decoder.h"

// Longest symbol (in ADC samples) the decoder can hold. 96 = 500 baud at 48 kHz.
// Upper limit is 256, above which the 32-bit correlator sums can overflow.
#ifndef FSK_DECODER_MAX_SYMBOL_SAMPLES
#define FSK_DECODER_MAX_SYMBOL_SAMPLES (96)
#endif

typedef struct fsk_decoder_handle
{
    struct
    {
        int symbol_sample_size;  // ADC samples per symbol
        int sample_rate;         // Sample rate of the ADC
        int buffer_symbol_count; // Only used by fsk_decoder_busy()
        float power_threshold;   // Squelch: minimum tone purity, 0..1
        float freq_0;            // Frequency representing bit 0
        float freq_1;            // Frequency representing bit 1
    } configs;

    // Difference filter and one-symbol history
    bool primed;
    uint16_t prev_sample;
    int16_t history[FSK_DECODER_MAX_SYMBOL_SAMPLES];
    uint32_t history_pos;
    uint32_t window_energy; // Sum of x^2 over the last symbol

    // Correlators: index 0 = freq_0, index 1 = freq_1
    uint32_t phase[2];
    uint32_t phase_inc[2];
    uint32_t phase_lag[2]; // Phase advance over one symbol
    int32_t sum_i[2];
    int32_t sum_q[2];

    // Bit clock (2^32 = one symbol)
    uint32_t clock;
    uint32_t clock_step;
    bool last_bit;

    // Squelch
    float purity_scale;
    uint8_t weak_symbols;
    uint32_t timing_error; // Average tone-change timing error (2^32 = one symbol)
    bool signal_detected;

    enum
    {
        FSK_DECODER_STATE_UNINITIALIZED,
        FSK_DECODER_STATE_INITIALIZING,
        FSK_DECODER_STATE_IDLE,
        FSK_DECODER_STATE_DECODING, ///< Actively decoding samples
    } state;
} fsk_decoder_handle_t;

int fsk_decoder_init(fsk_decoder_handle_t *handle);
int fsk_decoder_deinit(fsk_decoder_handle_t *handle);

int fsk_decoder_set_symbol_sample_size(fsk_decoder_handle_t *handle, size_t _symbol_sample_size, size_t _buffer_symbol_count);
int fsk_decoder_set_sample_rate(fsk_decoder_handle_t *handle, int sample_rate);
int fsk_decoder_set_frequencies(fsk_decoder_handle_t *handle, float freq_0, float freq_1);
int fsk_decoder_set_power_threshold(fsk_decoder_handle_t *handle, float _threshold);
int fsk_decoder_reset_symbol_timing(fsk_decoder_handle_t *handle);

int fsk_decoder_task(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);
bool fsk_decoder_busy(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);

bool fsk_decoder_signal_detected(fsk_decoder_handle_t *handle);

#endif // FSK_DECODER_H