#include "decoding/fsk_correlator.h"

#include <math.h>
#include <string.h>

#include "utils/goertzel.h"

#define FSK_CORR_SEARCH_SAMPLES ((size_t)FSK_CORR_SEARCH_SYMBOLS * FSK_CORR_MAX_SYMBOL_SAMPLES)

static bool preamble_bit(unsigned index)
{
    // 0xAA repeated: 1,0,1,0,... MSB-first.  This is the timing preamble,
    // not the 0xABBA frame sync; the byte assembler owns the sync.
    return ((pconfigTX_PREAMBLE_VALUE >> (7u - (index & 7u))) & 1u) != 0u;
}

static void correlator_clear_state(fsk_correlator_t *correlator)
{
    correlator->active = false;
    correlator->searching = false;
    correlator->search_count = 0;
    correlator->search_bit_count = 0;
    correlator->best_preamble_start = -1;
    correlator->phase = 0;
    correlator->carry_count = 0;
    correlator->symbol_count = 0;
    correlator->energy_count = 0;
    correlator->energy_head = 0;
    correlator->energy_sum = 0.0f;
    correlator->low_signal_samples = 0;
}

static int correlator_run_search(fsk_correlator_t *correlator)
{
    const int sps = correlator->symbol_sample_size;
    const size_t search_needed = (size_t)FSK_CORR_SEARCH_SYMBOLS * (size_t)sps;
    if (correlator->search_count < search_needed) {
        return -1;
    }
    int best_score = -1;
    int best_phase = 0;
    int best_bit_count = 0;
    int best_preamble_start = -1;
    uint8_t best_bits[FSK_CORR_SEARCH_SYMBOLS];

    for (int phase = 0; phase < sps; phase++) {
        int bit_count = (int)((correlator->search_count - (size_t)phase) / (size_t)sps);
        if (bit_count < 16) {
            continue;
        }

        uint8_t bits[FSK_CORR_SEARCH_SYMBOLS];
        float margins[FSK_CORR_SEARCH_SYMBOLS];

        for (int i = 0; i < bit_count; i++) {
            const size_t start = (size_t)phase + (size_t)i * (size_t)sps;
            float power_0 = 0.0f;
            float power_1 = 0.0f;

            if (goertzel_compute_power(correlator->search_buffer + start, sps,
                                       correlator->freq_0, correlator->sample_rate,
                                       &power_0) != 0 ||
                goertzel_compute_power(correlator->search_buffer + start, sps,
                                       correlator->freq_1, correlator->sample_rate,
                                       &power_1) != 0) {
                return -1;
            }

            bits[i] = (power_1 > power_0) ? 1 : 0;
            margins[i] = (power_1 - power_0) / (power_1 + power_0 + 1e-9f);
        }

        int match_count = 0;
        int match_start = -1;
        float match_margin = 0.0f;

        for (int start = 0; start + pconfigTX_PREAMBLE_BITS <= bit_count; start++) {
            int matches = 0;
            float margin_sum = 0.0f;

            for (int j = 0; j < pconfigTX_PREAMBLE_BITS; j++) {
                if (bits[start + j] == preamble_bit((unsigned)j)) {
                    matches++;
                }
                margin_sum += fabsf(margins[start + j]);
            }

            if (matches > match_count ||
                (matches == match_count && margin_sum > match_margin)) {
                match_count = matches;
                match_start = start;
                match_margin = margin_sum;
            }
        }

        int score = match_count * 1000000 + (int)(match_margin * 1000.0f);
        if (score > best_score) {
            best_score = score;
            best_phase = phase;
            best_bit_count = bit_count;
            best_preamble_start = match_start;
            memcpy(best_bits, bits, (size_t)bit_count);
        }
    }

    if (best_score < 0) {
        return -1;
    }

    size_t output_start = (correlator->best_preamble_start >= 0)
                          ? (size_t)correlator->best_preamble_start
                          : 0;
    for (size_t i = output_start; i < (size_t)best_bit_count; i++) {
        if (correlator->bit_cb(correlator->bit_user, best_bits[i] != 0) != 0) {
            return -1;
        }
    }

    correlator->phase = best_phase;
    correlator->search_bit_count = (size_t)best_bit_count;
    correlator->best_preamble_start = best_preamble_start;

    // Keep the tail of the search window as the start of the next symbol.  The
    // phase search window is an integer number of symbols plus the phase, so
    // the leftover is less than one symbol.
    int next_offset = best_phase + best_bit_count * sps;
    int leftover = (int)correlator->search_count - next_offset;
    if (leftover < 0) leftover = 0;
    if (leftover > sps) leftover = sps;

    for (int i = 0; i < leftover; i++) {
        correlator->carry[i] = correlator->search_buffer[next_offset + i];
        correlator->symbol_buffer[i] = correlator->carry[i];
    }
    correlator->carry_count = (size_t)leftover;
    correlator->symbol_count = (size_t)leftover;
    correlator->searching = false;
    correlator->active = true;

    return 0;
}

static int correlator_track(fsk_correlator_t *correlator, uint16_t sample)
{
    if (correlator->symbol_count >= (size_t)correlator->symbol_sample_size) {
        return -1;
    }

    correlator->symbol_buffer[correlator->symbol_count++] = sample;

    if (correlator->symbol_count == (size_t)correlator->symbol_sample_size) {
        float power_0 = 0.0f;
        float power_1 = 0.0f;

        if (goertzel_compute_power(correlator->symbol_buffer, correlator->symbol_sample_size,
                                   correlator->freq_0, correlator->sample_rate,
                                   &power_0) != 0 ||
            goertzel_compute_power(correlator->symbol_buffer, correlator->symbol_sample_size,
                                   correlator->freq_1, correlator->sample_rate,
                                   &power_1) != 0) {
            return -1;
        }

        if (correlator->bit_cb(correlator->bit_user, power_1 > power_0) != 0) {
            return -1;
        }
        correlator->symbol_count = 0;
    }

    return 0;
}

int fsk_correlator_init(fsk_correlator_t *correlator,
                        int sample_rate,
                        int symbol_sample_size,
                        float freq_0,
                        float freq_1,
                        float power_threshold,
                        fsk_correlator_bit_cb_t bit_cb,
                        void *bit_user)
{
    if (!correlator) {
        return -1;
    }
    if (sample_rate <= 0 || symbol_sample_size <= 0 ||
        symbol_sample_size > FSK_CORR_MAX_SYMBOL_SAMPLES ||
        freq_0 <= 0.0f || freq_1 <= 0.0f || freq_0 == freq_1 ||
        !bit_cb) {
        return -1;
    }

    memset(correlator, 0, sizeof(*correlator));
    correlator->sample_rate = sample_rate;
    correlator->symbol_sample_size = symbol_sample_size;
    correlator->freq_0 = freq_0;
    correlator->freq_1 = freq_1;
    correlator->power_threshold = power_threshold;
    correlator->bit_cb = bit_cb;
    correlator->bit_user = bit_user;
    correlator->initialized = true;
    correlator->best_preamble_start = -1;
    return 0;
}

void fsk_correlator_reset(fsk_correlator_t *correlator)
{
    if (!correlator) {
        return;
    }
    correlator_clear_state(correlator);
}

int fsk_correlator_process(fsk_correlator_t *correlator, uint16_t sample)
{
    if (!correlator || !correlator->initialized) {
        return -1;
    }

    float normalized = ((float)sample - 2048.0f) / 2048.0f;
    correlator->sample_index++;

    // Keep a short window of raw samples so a search can start at the beginning
    // of the first symbol, not in the middle of it.
    if (correlator->energy_count < FSK_CORR_ENERGY_WINDOW) {
        correlator->energy_ring[correlator->energy_count] = sample;
        correlator->energy_sum += normalized * normalized;
        correlator->energy_count++;
    } else {
        size_t oldest = correlator->energy_head;
        float old_normalized = ((float)correlator->energy_ring[oldest] - 2048.0f) / 2048.0f;
        correlator->energy_sum -= old_normalized * old_normalized;
        correlator->energy_ring[oldest] = sample;
        correlator->energy_head = (correlator->energy_head + 1) % FSK_CORR_ENERGY_WINDOW;
        correlator->energy_sum += normalized * normalized;
    }

    float energy_mean = correlator->energy_sum / (float)correlator->energy_count;
    bool signal = energy_mean > FSK_CORR_ENERGY_THRESHOLD;
    const size_t search_needed = (size_t)FSK_CORR_SEARCH_SYMBOLS * (size_t)correlator->symbol_sample_size;

    if (signal) {
        correlator->low_signal_samples = 0;

        if (!correlator->active) {
            // Start at the oldest sample in the energy window so the preamble
            // is not truncated by the detector's startup latency.
            correlator->search_start_index = correlator->sample_index - correlator->energy_count;
            correlator->search_count = 0;
            size_t ring_start = (correlator->energy_count < FSK_CORR_ENERGY_WINDOW)
                                    ? 0
                                    : correlator->energy_head;
            for (size_t i = 0; i < correlator->energy_count; i++) {
                correlator->search_buffer[correlator->search_count++] =
                    correlator->energy_ring[(ring_start + i) % FSK_CORR_ENERGY_WINDOW];
            }
            correlator->active = true;
            correlator->searching = true;
            correlator->phase = 0;
            correlator->symbol_count = 0;
            correlator->carry_count = 0;

            if (correlator->search_count >= search_needed) {
                if (correlator_run_search(correlator) != 0) {
                    return -1;
                }
            }
            return 0;
        }

        if (correlator->searching) {
            if (correlator->search_count < search_needed) {
                correlator->search_buffer[correlator->search_count++] = sample;
            }
            if (correlator->search_count >= search_needed) {
                if (correlator_run_search(correlator) != 0) {
                    return -1;
                }
            }
        } else {
            if (correlator_track(correlator, sample) != 0) {
                return -1;
            }
        }
    } else {
        // A real gap (the energy window is below threshold) invalidates the
        // current symbol/grid.  Clear and re-run the preamble search when the
        // signal returns; this also recovers from packet-to-packet drift.
        if (correlator->active) {
            correlator_clear_state(correlator);
        }
    }

    return 0;
}

bool fsk_correlator_active(const fsk_correlator_t *correlator)
{
    return correlator && correlator->active;
}

bool fsk_correlator_signal_detected(const fsk_correlator_t *correlator)
{
    return correlator && correlator->active;
}