#include "decoding/fsk_decoder.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "interface/pconfig.h"
#include "utils/goertzel.h"
#include "c-logger.h"
#include "utils/circular_buffer.h"
#include "dsp/filters.h"
#include "interface/debug.h"

static int _process_samples(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);
static size_t _calculate_window_offset(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);
static float _calculate_quality(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);
static int _update_symbol_timing(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);
static int _process_sample(uint16_t sample, fsk_decoder_handle_t *handle, decoder_handle_t *ctx);
static int _process_afsk_samples(fsk_decoder_handle_t *handle, decoder_handle_t *ctx);

static int fsk_corr_decoder_bit(void *user, bool bit)
{
    fsk_decoder_handle_t *handle = (fsk_decoder_handle_t *)user;
    if (!handle || !handle->decoder_ctx)
    {
        LOG_ERROR("FSK correlator has no decoder context");
        return -1;
    }
    return decoder_process_bit(handle->decoder_ctx, bit);
}

static int fsk_decoder_ensure_correlator(fsk_decoder_handle_t *handle)
{
    if (handle->mode != FSK_DECODER_MODE_CORRELATOR)
    {
        return 0;
    }

    if (handle->correlator.initialized && !handle->correlator_dirty)
    {
        return 0;
    }

    if (handle->configs.symbol_sample_size <= 0 ||
        handle->configs.sample_rate <= 0 ||
        handle->configs.freq_0 <= 0.0f ||
        handle->configs.freq_1 <= 0.0f)
    {
        // The application has not finished configuring the decoder yet.
        return 0;
    }

    if (fsk_correlator_init(&handle->correlator,
                            handle->configs.sample_rate,
                            handle->configs.symbol_sample_size,
                            handle->configs.freq_0,
                            handle->configs.freq_1,
                            handle->configs.power_threshold,
                            fsk_corr_decoder_bit,
                            handle) != 0)
    {
        LOG_ERROR("Failed to initialize full-symbol FSK correlator");
        return -1;
    }

    handle->correlator_dirty = false;
    return 0;
}

static int _process_correlator_samples(fsk_decoder_handle_t *handle, decoder_handle_t *ctx)
{
    size_t processed = 0;

    while (!circular_buffer_is_empty(&ctx->input_buffer) &&
           processed < pconfigDECODER_MAX_SAMPLES_PER_TASK)
    {
        uint16_t sample;
        if (circular_buffer_pop(&ctx->input_buffer, &sample) != 0)
        {
            LOG_ERROR("Failed to pop sample from input buffer");
            return -1;
        }
        if (fsk_correlator_process(&handle->correlator, sample) != 0)
        {
            LOG_ERROR("Failed to process sample with FSK correlator");
            return -1;
        }
        processed++;
    }

    return 0;
}

/**
 * @brief Initializes the FSK decoder handle with default values.
 *
 * @param handle Pointer to the FSK decoder handle to initialize.
 *
 * @return error code: 0 = success, -1 = failure
 */
int fsk_decoder_init(fsk_decoder_handle_t *handle)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    memset(handle, 0, sizeof(*handle));
    handle->configs.buffer_symbol_count = 1; // Default to no oversampling
    handle->mode = pconfigDECODER_MODE;
    handle->correlator_dirty = (handle->mode == FSK_DECODER_MODE_CORRELATOR);
    handle->decoder_ctx = NULL;
    handle->signal_detected = false;
    handle->edge_detected = false;
    handle->state = FSK_DECODER_STATE_INITIALIZING;

failed:
    return ret;
}

/**
 * @brief Deinitializes the FSK decoder handle, freeing any resources if necessary.
 *
 * @param handle Pointer to the FSK decoder handle to deinitialize.
 *
 * @return error code: 0 = success, -1 = failure
 */
int fsk_decoder_deinit(fsk_decoder_handle_t *handle)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    if (handle->state == FSK_DECODER_STATE_UNINITIALIZED)
    {
        LOG_WARN("FSK decoder is already uninitialized");
        return 0;
    }

    handle->state = FSK_DECODER_STATE_UNINITIALIZED;

failed:
    return ret;
}

int fsk_decoder_set_mode(fsk_decoder_handle_t *handle, int mode)
{
    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    if (mode != FSK_DECODER_MODE_ENVELOPE && mode != FSK_DECODER_MODE_CORRELATOR)
    {
        LOG_ERROR("Invalid FSK decoder mode: %d", mode);
        return -1;
    }

    handle->mode = mode;
    if (mode == FSK_DECODER_MODE_CORRELATOR)
    {
        handle->correlator_dirty = true;
    }

    return 0;
}

/**
 * @brief Sets the symbol sample size and buffer symbol count for the FSK decoder.
 *
 * @note Having multiple symbols buffered can help with timing recovery and improve decoding performance,
 *       but it also increases latency and memory usage.
 *
 * @param handle Pointer to the FSK decoder handle.
 * @param _symbol_sample_size The number of ADC samples that correspond to one symbol (must be greater than 0).
 * @param _buffer_symbol_count The number of symbols to buffer for processing (must be greater than 0).
 *
 * @return error code: 0 = success, -1 = failure
 */
int fsk_decoder_set_symbol_sample_size(fsk_decoder_handle_t *handle, size_t _symbol_sample_size, size_t _buffer_symbol_count)
{
    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    if (_symbol_sample_size == 0)
    {
        LOG_ERROR("Symbol sample size must be greater than 0");
        return -1;
    }

    if (_buffer_symbol_count == 0)
    {
        LOG_ERROR("Buffer symbol count must be greater than 0");
        return -1;
    }

    handle->configs.symbol_sample_size = _symbol_sample_size;
    handle->configs.buffer_symbol_count = _buffer_symbol_count;
    if (handle->mode == FSK_DECODER_MODE_CORRELATOR)
    {
        handle->correlator_dirty = true;
    }

    return 0;
}

/**
 * @brief Sets the sample rate used for frequency calculations
 *
 * @param handle Pointer to the FSK decoder handle.
 * @param sample_rate The sample rate of the ADC in Hz (must be greater than 0).
 *
 * @return error code: 0 = success, -1 = failure
 */
int fsk_decoder_set_sample_rate(fsk_decoder_handle_t *handle, int sample_rate)
{
    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    if (sample_rate <= 0)
    {
        LOG_ERROR("Sample rate must be greater than 0");
        return -1;
    }

    handle->configs.sample_rate = sample_rate;
    if (handle->mode == FSK_DECODER_MODE_CORRELATOR)
    {
        handle->correlator_dirty = true;
    }

    return 0;
}

/**
 * @brief Sets the frequencies representing bit 0 and bit 1 for the FSK decoder.
 *
 * @param handle Pointer to the FSK decoder handle.
 * @param _freq_0 The frequency representing bit 0 in Hz.
 * @param _freq_1 The frequency representing bit 1 in Hz.
 *
 * @return error code: 0 = success, -1 = failure
 */
int fsk_decoder_set_frequencies(fsk_decoder_handle_t *handle, float _freq_0, float _freq_1)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        ret = -1;
        goto failed;
    }

    if (_freq_0 <= 0 || _freq_1 <= 0)
    {
        LOG_ERROR("Invalid frequencies: freq_0 = %f, freq_1 = %f", _freq_0, _freq_1);
        ret = -1;
        goto failed;
    }

    if (_freq_0 == _freq_1)
    {
        LOG_ERROR("Frequencies must be different: freq_0 = %f, freq_1 = %f", _freq_0, _freq_1);
        ret = -1;
        goto failed;
    }

    handle->configs.freq_0 = _freq_0;
    handle->configs.freq_1 = _freq_1;
    if (handle->mode == FSK_DECODER_MODE_CORRELATOR)
    {
        handle->correlator_dirty = true;
    }

failed:
    return ret;
}

/**
 * @brief Sets the power threshold for detecting bits in the FSK decoder.
 *
 * @note The FSK decoder uses the Goertzel algorithm to compute the power at a specifc frequency.
 *       If the power at both frequencies is below this threshold, the decoder will consider it as no signal.
 *
 * @param handle Pointer to the FSK decoder handle.
 * @param _threshold The power threshold for detecting bits (must be greater than 0).
 *
 * @return error code: 0 = success, -1 = failure
 */
int fsk_decoder_set_power_threshold(fsk_decoder_handle_t *handle, float _threshold)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        ret = -1;
        goto failed;
    }

    if (_threshold <= 0)
    {
        LOG_ERROR("Invalid power threshold: %f", _threshold);
        ret = -1;
        goto failed;
    }

    handle->configs.power_threshold = _threshold;
    if (handle->mode == FSK_DECODER_MODE_CORRELATOR)
    {
        handle->correlator_dirty = true;
    }

failed:
    return ret;
}

/**
 * @brief Main task function for the FSK decoder. This should be called periodically to process incoming samples and decode bits.
 *
 * @param handle Pointer to the FSK decoder handle.
 * @param ctx Pointer to the main decoder context, which contains the input sample buffer and output bit buffer.
 *
 * @return error code: 0 = success, -1 = failure
 */
int fsk_decoder_task(fsk_decoder_handle_t *handle, decoder_handle_t *ctx)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
        return -1;
    }

    handle->decoder_ctx = ctx;

    if (handle->mode == FSK_DECODER_MODE_CORRELATOR)
    {
        if (fsk_decoder_ensure_correlator(handle) != 0)
        {
            return -1;
        }
        if (!handle->correlator.initialized)
        {
            // Configuration is still arriving; keep the samples buffered.
            handle->state = FSK_DECODER_STATE_IDLE;
            return 0;
        }
    }

    switch (handle->state)
    {
    case FSK_DECODER_STATE_UNINITIALIZED:
        LOG_ERROR("FSK decoder is uninitialized");
        ret = -1;
        break;
    case FSK_DECODER_STATE_INITIALIZING:
        if (handle->mode == FSK_DECODER_MODE_CORRELATOR)
        {
            handle->state = FSK_DECODER_STATE_IDLE;
            break;
        }
        handle->state = FSK_DECODER_STATE_IDLE;
        float gap = pconfigFSK_FILTER_GAP_HZ;
        init_bandpass_4th(handle->configs.freq_0 - gap, handle->configs.freq_0 + gap, handle->configs.sample_rate, &handle->bp1200_1, &handle->bp1200_2);
        init_bandpass_4th(handle->configs.freq_1 - gap, handle->configs.freq_1 + gap, handle->configs.sample_rate, &handle->bp2200_1, &handle->bp2200_2);
        env_metric_init(&handle->env_metric, (float)handle->configs.sample_rate, pconfigFSK_ENVELOPE_TAU_S);
        handle->half_symbol_sample_size = handle->configs.symbol_sample_size / 2;
        handle->prev_metric = 0.0f;
        LOG_INFO("FSK decoder initialized with symbol_sample_size=%d, buffer_symbol_count=%d, \nsample_rate=%d, freq_0=%.1f, freq_1=%.1f, power_threshold=%.2f",
                 handle->configs.symbol_sample_size,
                 handle->configs.buffer_symbol_count,
                 handle->configs.sample_rate,
                 handle->configs.freq_0,
                 handle->configs.freq_1,
                 handle->configs.power_threshold);
        LOG_INFO("FSK decoder initialized");
        break;
    case FSK_DECODER_STATE_IDLE:
        if (!circular_buffer_is_empty(&ctx->input_buffer))
        {
            handle->state = FSK_DECODER_STATE_DECODING;
        }
        break;
    case FSK_DECODER_STATE_DECODING:
    {
        if (circular_buffer_count(&ctx->input_buffer) < 1)
        {
            handle->state = FSK_DECODER_STATE_IDLE;
            break;
        }
        if (handle->mode == FSK_DECODER_MODE_CORRELATOR)
        {
            if (_process_correlator_samples(handle, ctx) != 0)
            {
                ret = -1;
                break;
            }
        }
        else
        {
            _process_afsk_samples(handle, ctx);
        }
        break;
    }
    default:
        LOG_ERROR("Unknown FSK decoder state");
        ret = -1;
        break;
    }

failed:
    return ret;
}

bool fsk_decoder_busy(fsk_decoder_handle_t *handle, decoder_handle_t *ctx)
{
    if (!handle)
    {
        LOG_ERROR("FSK decoder handle is NULL");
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

    if (handle->mode == FSK_DECODER_MODE_CORRELATOR)
    {
        return fsk_correlator_signal_detected(&handle->correlator);
    }

    return handle->signal_detected;
}

int _process_sample(uint16_t sample, fsk_decoder_handle_t *handle, decoder_handle_t *ctx)
{
    // Turn DC 12bit sample into float centered around 0
    float normalized_sample = ((float)sample - 2048.0f) / 2048.0f;

    float filtered_1200_1 = biquad_process(&handle->bp1200_1, normalized_sample);
    float filtered_1200 = biquad_process(&handle->bp1200_2, filtered_1200_1);
    float filtered_2200_1 = biquad_process(&handle->bp2200_1, normalized_sample);
    float filtered_2200 = biquad_process(&handle->bp2200_2, filtered_2200_1);

    float metric = env_metric_process(&handle->env_metric, filtered_1200, filtered_2200);
    if (metric >= handle->configs.power_threshold && handle->prev_metric < handle->configs.power_threshold)
    {
        LOG_DEBUG("Rising edge detected: metric = %f", metric);
        handle->edge_detected = true;
        handle->metric_ticker = 0; // Reset timer on rising edge
    }
    else if (metric < -handle->configs.power_threshold && handle->prev_metric >= -handle->configs.power_threshold)
    {
        LOG_DEBUG("Falling edge detected: metric = %f", metric);
        handle->edge_detected = true;
        handle->metric_ticker = 0; // Reset timer on falling edge
    }

#if pconfig_DEBUG_RECORDING_ENABLED
    debug_handle_recording(sample);
#endif

    handle->prev_metric = metric;

    if ((handle->metric_ticker >= handle->half_symbol_sample_size) && (handle->edge_detected || handle->signal_detected))
    {
        if (metric >= handle->configs.power_threshold)
        {
            LOG_DEBUG("1: %f", metric);
            handle->signal_detected = true;
            if (decoder_process_bit(ctx, true))
            {
                LOG_ERROR("Failed to process decoded bit");
                return -1;
            }
        }
        else if (metric < -handle->configs.power_threshold)
        {
            LOG_DEBUG("0: %f", metric);
            handle->signal_detected = true;
            if (decoder_process_bit(ctx, false))
            {
                LOG_ERROR("Failed to process decoded bit");
                return -1;
            }
        }
        else
        {
            handle->signal_detected = false;
        }

        handle->edge_detected = false;
        handle->metric_ticker = -handle->half_symbol_sample_size; // Set to negative so we wait a full symbol period before measuring again
    }
    handle->metric_ticker++;

    return 0;
}

int _process_afsk_samples(fsk_decoder_handle_t *handle, decoder_handle_t *ctx)
{
    int ret = 0;

    if (!handle || !ctx)
    {
        LOG_ERROR("FSK decoder handle or context is NULL");
        return -1;
    }

    uint16_t sample;
    size_t processed = 0;

    while (!circular_buffer_is_empty(&ctx->input_buffer) &&
           processed < pconfigDECODER_MAX_SAMPLES_PER_TASK)
    {
        if (circular_buffer_pop(&ctx->input_buffer, &sample))
        {
            LOG_ERROR("Failed to pop sample from circular buffer");
            ret = -1;
            goto failed;
        }
        _process_sample(sample, handle, ctx);
        processed++;
    }

failed:
    return ret;
}