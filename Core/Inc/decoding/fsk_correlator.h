#ifndef FSK_CORRELATOR_H
#define FSK_CORRELATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "interface/pconfig.h"

/*
 * Full-symbol FSK correlator.
 *
 * The 500-baud envelope decoder decides from a smoothed instantaneous metric,
 * which needs time to settle inside a short 1200-baud symbol.  This correlator
 * instead integrates both tones over an entire symbol and compares the two
 * correlation powers.  It also finds the symbol-grid phase by matching the
 * 128-bit 0xAA timing preamble, so the start of the capture does not have to
 * be symbol aligned.  The frame sync word (0xABBA) is handled by the byte
 * assembler, not the bit decoder.
 *
 * The mode is selected with pconfigDECODER_MODE.  Keep the old envelope path
 * as the default for 500 baud until a 1200-baud build has been validated.
 */

#define FSK_CORR_SEARCH_SYMBOLS 160
#define FSK_CORR_ENERGY_WINDOW 64
#define FSK_CORR_ENERGY_THRESHOLD 0.02f

#define FSK_CORR_MAX_SYMBOL_SAMPLES pconfigSAMPLES_PER_SYMBOL

typedef int (*fsk_correlator_bit_cb_t)(void *user, bool bit);

typedef struct
{
    fsk_correlator_bit_cb_t bit_cb;
    void *bit_user;

    int sample_rate;
    int symbol_sample_size;
    float freq_0;
    float freq_1;
    float power_threshold;

    bool initialized;
    bool active;
    bool searching;

    uint32_t sample_index;
    uint32_t search_start_index;

    uint16_t search_buffer[FSK_CORR_SEARCH_SYMBOLS * FSK_CORR_MAX_SYMBOL_SAMPLES];
    size_t search_count;

    uint16_t energy_ring[FSK_CORR_ENERGY_WINDOW];
    size_t energy_count;
    size_t energy_head;
    float energy_sum;
    uint32_t low_signal_samples;

    uint16_t carry[FSK_CORR_MAX_SYMBOL_SAMPLES];
    size_t carry_count;

    uint16_t symbol_buffer[FSK_CORR_MAX_SYMBOL_SAMPLES];
    size_t symbol_count;

    int phase;
    uint8_t search_bits[FSK_CORR_SEARCH_SYMBOLS];
    size_t search_bit_count;
    int best_preamble_start;
} fsk_correlator_t;

int fsk_correlator_init(fsk_correlator_t *correlator,
                        int sample_rate,
                        int symbol_sample_size,
                        float freq_0,
                        float freq_1,
                        float power_threshold,
                        fsk_correlator_bit_cb_t bit_cb,
                        void *bit_user);

void fsk_correlator_reset(fsk_correlator_t *correlator);

int fsk_correlator_process(fsk_correlator_t *correlator, uint16_t sample);

bool fsk_correlator_active(const fsk_correlator_t *correlator);

bool fsk_correlator_signal_detected(const fsk_correlator_t *correlator);

#endif // FSK_CORRELATOR_H