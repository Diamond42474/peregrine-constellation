#ifndef FSK_DECODER_H
#define FSK_DECODER_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "utils/circular_buffer.h"
#include "decoding/decoder.h"
#include "decoding/fsk_correlator.h"
#include "dsp/filters.h"

typedef enum
{
    FSK_DECODER_MODE_ENVELOPE = 0,
    FSK_DECODER_MODE_CORRELATOR = 1,
} fsk_decoder_mode_t;

typedef struct fsk_decoder_handle
{
    struct
    {
        int symbol_sample_size;  // Size of the ADC sample buffer
        int sample_rate;            // Sample rate of the ADC
        int buffer_symbol_count; // Number of symbols to buffer for processing
        float power_threshold;      // Power threshold for detecting bits
        float freq_0;               // Frequency representing bit 0
        float freq_1;               // Frequency representing bit 1
    } configs;

    int mode;
    bool correlator_dirty;
    fsk_correlator_t correlator;
    decoder_handle_t *decoder_ctx;

    bool signal_detected;
    bool edge_detected;
    int half_symbol_sample_size;
    int metric_ticker;
    float prev_metric;
    env_metric_t env_metric;
    biquad_t bp1200_1, bp1200_2;
    biquad_t bp2200_1, bp2200_2;

    enum
    {
        FSK_DECODER_STATE_UNINITIALIZED,
        FSK_DECODER_STATE_INITIALIZING,
        FSK_DECODER_STATE_IDLE,
        FSK_DECODER_STATE_DECODING,     ///< Actively decoding samples
    } state;
} fsk_decoder_handle_t;

int fsk_decoder_init(fsk_decoder_handle_t *handle);
int fsk_decoder_deinit(fsk_decoder_handle_t *handle);

int fsk_decoder_set_mode(fsk_decoder_handle_t *handle, int mode);
int fsk_decoder_set_symbol_sample_size(fsk_decoder_handle_t *handle, size_t _symbol_sample_size, size_t _buffer_symbol_count);
int fsk_decoder_set_sample_rate(fsk_decoder_handle_t *handle, int sample_rate);
int fsk_decoder_set_frequencies(fsk_decoder_handle_t *handle, float freq_0, float freq_1);
int fsk_decoder_set_power_threshold(fsk_decoder_handle_t *handle, float _threshold);
int fsk_decoder_reset_symbol_timing(fsk_decoder_handle_t *handle);

int fsk_decoder_task(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);
bool fsk_decoder_busy(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);

bool fsk_decoder_signal_detected(fsk_decoder_handle_t *handle);

#endif // FSK_DECODER_H
