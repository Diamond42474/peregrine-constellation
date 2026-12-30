#ifndef pconfig_H
#define pconfig_H

#define pconfigFCC_CALLSIGN "KM7DEJ"   // FCC Callsign if using amateur bands
#define pconfigCALLSIGN_INTERVAL_M (9) // Callsign broadcasting interval
#define pconfigDEVICE_ADDRESS (0x01)   // 8-bit address for this device

#define pconfigMAX_PAYLOAD_SIZE 32 // Maximum payload size

#define pconfigRX_BUFFER_SIZE 128 // Number of packets that can be buffered for reception
#define pconfigTX_BUFFER_SIZE 128 // Number of packets that can be buffered for transmission

#define pconfigMAX_RETRIES 5            // Number of retries before giving up
#define pconfigBACKOFF_BASE_TIME_MS 100 // Base time to wait before retrying
#define pconfigBACKOFF_MAX_TIME_MS 1000 // Maximum time to wait before retrying

#define pconfigTTL 10 // Default Time To Live for packets, can be adjusted based on network size and requirements

// Default Encoder/Decoder Configurations
#ifndef pconfigBAUD_RATE
#define pconfigBAUD_RATE (500)
#endif
#define pconfigSYNC_WORD 0xABBA
#define pconfigSYNC_BYTES 2
#define pconfigSYNC_BITS 16

// Timing preamble before the sync word: alternating 1s/0s, sent
// un-stuffed and 128 bits long.  The receiver can use this for
// carrier/symbol timing without knowing the frame sync word.
#define pconfigTX_PREAMBLE_BITS 128
#define pconfigTX_PREAMBLE_BYTES (pconfigTX_PREAMBLE_BITS / 8)
#define pconfigTX_PREAMBLE_VALUE 0xAA

#ifndef pconfigDECODER_MODE
#define pconfigDECODER_MODE (pconfigBAUD_RATE >= 1200 ? 1 : 0)
#endif
#define pconfigMODEM_FREQ_0 (1200)
#define pconfigMODEM_FREQ_1 (2200)

#define pconfigFSK_POWER_THRESHOLD (0.10f)      // Power threshold for FSK decoding (0.10 for 500 baud/48000; tune for other environments)
// The receiver decides each bit from the instantaneous difference of the two
// tone envelopes, so the filters and envelope smoothing must settle well
// within one symbol. At 500 baud a symbol is 2 ms; these values settle to the
// 0.5 threshold in ~1.3 ms (and to 0.9 in ~2 ms). The old 200 Hz/1 ms values
// needed ~3 ms to 0.5, which is why 500 baud dropped most bits.
#define pconfigFSK_FILTER_GAP_HZ (400)           // Half-band around each tone; keep < (freq_1-freq_0)/2
#define pconfigFSK_ENVELOPE_TAU_S (0.0003f)      // Envelope smoothing time constant
#define pconfigDECODER_BUFFER_SYMBOL_COUNT (32) // Multiple of symbol size
#define pconfigDECODER_OUTPUT_BUFFER_SIZE (10)  // Number of packets that can be buffered for the application to read
// Maximum ADC samples the FSK decoder processes per decoder_task() call. Any
// remainder stays in the input buffer and is processed on the next call. This
// bounds how long the decoder can block the TX bit timer; 128 is 1/8 of the
// 1024-sample ADC DMA block.
#define pconfigDECODER_MAX_SAMPLES_PER_TASK (128)

// Modem
#define pconfigMODEM_TX_BUFFER_SIZE (pconfigMAX_PAYLOAD_SIZE * 2) // Buffer for outgoing data to be transmitted, should be multiple of max payload size
#define pconfigPTT_DELAY_MS (500)                                 // Delay between setting PTT high and starting transmission to allow hardware to stabilize

// Sampling rates & symbol sizes
#define OVERSAMPLING_FACTOR (3)
#define MIN_SAMPLES_PER_BIT (32)
#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#define CALCULATE_SAMPLE_RATE(f1, f2, baud)                                                                                \
    (((((4 * MAX((f1), (f2))) / (baud)) > MIN_SAMPLES_PER_BIT) ? ((4 * MAX((f1), (f2))) / (baud)) : MIN_SAMPLES_PER_BIT) * \
     (baud) * OVERSAMPLING_FACTOR)

#define pconfigSAMPLE_RATE_HZ (48000) // 48 kHz: exact ADC rate; integer samples/symbol for standard bauds
#define pconfigSAMPLES_PER_SYMBOL (pconfigSAMPLE_RATE_HZ / pconfigBAUD_RATE)

// DEBUG CONFIGURATIONS
#ifndef pconfig_DEBUG_RECORDING_ENABLED
#define pconfig_DEBUG_RECORDING_ENABLED (0) // Enables ADC & filter recording for debugging purposes, can be used to generate test data for unit tests
#endif                                      // pconfig_DEBUG_RECORDING_ENABLED

#endif // pconfig_H