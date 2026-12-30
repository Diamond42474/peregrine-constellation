#include "modem.h"
#include "c-logger.h"
#include "interface/pconfig.h"
#include "orchestrator.h"
#include "bsp/adc_bsp.h"
#include "bsp/ptt_bsp.h"
#include "bsp/dac_bsp.h"
#include <string.h>
#include "utils/fsk_utils.h"
#include "encoding/packet_serializer.h"

static int _init_decoder(modem_handle_t *handle);
static int _handle_tx(modem_handle_t *handle);
static int _handle_rx(modem_handle_t *handle);

int modem_init(modem_handle_t *handle, void *orchestrator_ctx)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("Handle is NULL");
        return -1;
    }

    memset(handle, 0, sizeof(modem_handle_t));

    handle->orchestrator_ctx = orchestrator_ctx; // Callback for sending packets to orchestrator when decoded

    if (_init_decoder(handle))
    {
        LOG_ERROR("Failed to init decoder");
        return -1;
    }

    time_utils_start(&handle->symbol_timer, (ONE_SECOND / pconfigBAUD_RATE)); // Start symbol timer based on baud rate
    time_utils_start(&handle->ptt_timer, pconfigPTT_DELAY_MS * ONE_MS);       // Start PTT delay timer

    if (circular_buffer_static_init(&handle->tx_buffer, &handle->tx_array, sizeof(uint8_t), pconfigMODEM_TX_BUFFER_SIZE))
    {
        LOG_ERROR("Failed to init modem TX buffer");
        return -1;
    }

    handle->transmitting = false;

    // Setup BSP components
    // ADC initialized in decoder init function since it needs the sample rate
    if (ptt_bsp_init())
    {
        LOG_ERROR("Failed to init PTT BSP");
        return -1;
    }
    if (dac_bsp_init())
    {
        LOG_ERROR("Failed to init DAC BSP");
        return -1;
    }

    bit_unpacker_init(&handle->bit_unpacker);
    bit_stuffer_init(&handle->bit_stuffer);

    handle->state = MODEM_STATE_IDLE;

failed:
    return ret;
}

int modem_send_raw(modem_handle_t *handle, circular_buffer_t *cb)
{
    int ret = 0;

    if (!handle || !cb)
    {
        LOG_ERROR("Handle or circular buffer is NULL");
        return -1;
    }

    while (circular_buffer_count(cb) > 0)
    {
        uint8_t byte;
        if (circular_buffer_pop(cb, &byte) != 0)
        {
            LOG_ERROR("Failed to read from cb");
            return -1;
        }

        if (circular_buffer_push(&handle->tx_buffer, &byte) != 0)
        {
            LOG_ERROR("Failed to write to modem tx_buffer");
            return -1;
        }
    }

    dac_bsp_set_tone(pconfigMODEM_FREQ_0); // Set this so recevers can detect line busy ASAP
    time_utils_reset(&handle->ptt_timer);  // Reset PTT timer to start delay before transmission
    ptt_bsp_set_ptt(true);                 // Set PTT high to start transmission
    handle->transmitting = true;

    return ret;
}

int modem_send_packet(modem_handle_t *handle, const packet_t *packet)
{
    int ret = 0;

    if (!handle || !packet)
    {
        LOG_ERROR("Handle or packet is NULL");
        return -1;
    }

    bit_stuffer_reset(&handle->bit_stuffer);

    // Timing preamble: alternating 1s/0s, sent un-stuffed.  The receiver can
    // use this for carrier/symbol timing without knowing the frame sync word.
    for (size_t i = 0; i < pconfigTX_PREAMBLE_BYTES; i++)
    {
        uint8_t preamble_byte = pconfigTX_PREAMBLE_VALUE;
        if (circular_buffer_push(&handle->tx_buffer, &preamble_byte) != 0)
        {
            LOG_ERROR("Failed to push timing preamble byte to tx buffer");
            return -1;
        }
    }

    // 16-bit sync word 0xABBA, sent un-stuffed as the frame delimiter.
    uint8_t sync_word[2] = {(uint8_t)(pconfigSYNC_WORD >> 8),
                           (uint8_t)(pconfigSYNC_WORD & 0xFF)};
    if (circular_buffer_push(&handle->tx_buffer, &sync_word[0]) != 0)
    {
        LOG_ERROR("Failed to push sync word byte 1 to tx buffer");
        return -1;
    }
    if (circular_buffer_push(&handle->tx_buffer, &sync_word[1]) != 0)
    {
        LOG_ERROR("Failed to push sync word byte 2 to tx buffer");
        return -1;
    }

    // Serialize packet into modem TX buffer for transmission
    if (packet_serializer_serialize(packet, &handle->tx_buffer))
    {
        LOG_ERROR("Failed to serialize packet for transmission");
        return -1;
    }

    dac_bsp_set_tone(pconfigMODEM_FREQ_0); // Set this so recevers can detect line busy ASAP
    time_utils_reset(&handle->ptt_timer);  // Reset PTT timer to start delay before transmission
    ptt_bsp_set_ptt(true);                 // Set PTT high to start transmission
    handle->transmitting = true;
    handle->state = MODEM_STATE_TX_TIMING_PREAMBLE;
    handle->preamble_sent = 0;

    return ret;
}

bool modem_rx_busy(modem_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("Handle is NULL");
        return false;
    }

    return decoder_signal_detected(&handle->decoder);
}

bool modem_tx_busy(modem_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("Handle is NULL");
        return false;
    }

    return handle->transmitting;
}

bool modem_busy(modem_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("Handle is NULL");
        return false;
    }

    return modem_rx_busy(handle) || modem_tx_busy(handle);
}

int modem_task(modem_handle_t *handle)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("Handle is NULL");
        return -1;
    }

    if (decoder_task(&handle->decoder))
    {
        LOG_ERROR("Decoder task failed");
        return -1;
    }
    if (adc_bsp_task())
    {
        LOG_ERROR("ADC BSP task failed");
        return -1;
    }
    if (ptt_bsp_task())
    {
        LOG_ERROR("PTT BSP task failed");
        return -1;
    }
    if (dac_bsp_task())
    {
        LOG_ERROR("DAC BSP task failed");
        return -1;
    }

    if (_handle_tx(handle))
    {
        LOG_ERROR("Failed to handle TX");
        return -1;
    }
    if (_handle_rx(handle))
    {
        LOG_ERROR("Failed to handle RX");
        return -1;
    }
}

// =-=-=-=-=-=-=-=-=-=
// PRIVATE FUNCTIONS
// =-=-=-=-=-=-=-=-=-=

static int _init_decoder(modem_handle_t *handle)
{
    int ret = 0;

    // Initialize decoder
    if (decoder_init(&handle->decoder))
    {
        LOG_ERROR("Failed to init decoder");
        return -1;
    }

    // FSK Decoder
    if (fsk_decoder_init(&handle->fsk_decoder))
    {
        LOG_ERROR("Failed to init FSK decoder");
        return -1;
    }
    if (fsk_decoder_set_symbol_sample_size(&handle->fsk_decoder, pconfigSAMPLES_PER_SYMBOL, pconfigDECODER_BUFFER_SYMBOL_COUNT)) // Buffer for 3 symbols to allow for timing recovery
    {
        LOG_ERROR("Failed to set FSK decoder symbol sample size");
        return -1;
    }
    if (fsk_decoder_set_sample_rate(&handle->fsk_decoder, pconfigSAMPLE_RATE_HZ))
    {
        LOG_ERROR("Failed to set FSK decoder sample rate");
        return -1;
    }
    if (fsk_decoder_set_frequencies(&handle->fsk_decoder, pconfigMODEM_FREQ_0, pconfigMODEM_FREQ_1))
    {
        LOG_ERROR("Failed to set FSK decoder frequencies");
        return -1;
    }
    if (fsk_decoder_set_power_threshold(&handle->fsk_decoder, pconfigFSK_POWER_THRESHOLD))
    {
        LOG_ERROR("Failed to set FSK decoder power threshold");
        return -1;
    }
    if (decoder_set_bit_decoder(&handle->decoder, BIT_DECODER_FSK, &handle->fsk_decoder))
    {
        LOG_ERROR("Failed to set FSK bit decoder");
        return -1;
    }

    // Byte Assembler
    if (byte_assembler_init(&handle->byte_assembler))
    {
        LOG_ERROR("Failed to init byte assembler");
        return -1;
    }
    if (byte_assembler_set_preamble(&handle->byte_assembler, pconfigSYNC_WORD))
    {
        LOG_ERROR("Failed to set byte assembler preamble");
        return -1;
    }
    if (decoder_set_byte_decoder(&handle->decoder, BYTE_DECODER_BIT_STUFFING, &handle->byte_assembler))
    {
        LOG_ERROR("Failed to set byte decoder");
        return -1;
    }

    if (adc_bsp_init(pconfigSAMPLE_RATE_HZ))
    {
        LOG_ERROR("Failed to init ADC BSP");
        return -1;
    }

failed:
    return ret;
}

int _handle_tx(modem_handle_t *handle)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("Handle is NULL");
        return -1;
    }

    if (!handle->transmitting)
    {
        return 0; // Not currently transmitting, nothing to do
    }

    if (!time_utils_done(&handle->ptt_timer))
    {
        time_utils_reset(&handle->symbol_timer); // anchor the grid while waiting on PTT
        return 0;
    }

    if (!time_utils_done(&handle->symbol_timer))
    {
        return 0; // Not time to send next symbol yet
    }
    time_utils_advance(&handle->symbol_timer);

    if (bit_unpacker_empty(&handle->bit_unpacker) && !circular_buffer_count(&handle->tx_buffer)) // No more data to send
    {
        dac_bsp_set_tone(0);    // Stop transmission
        ptt_bsp_set_ptt(false); // Set PTT low to end transmission
        handle->transmitting = false;
        bit_stuffer_reset(&handle->bit_stuffer); // Reset bit stuffer state for next transmission
        handle->state = MODEM_STATE_IDLE;
        return 0;
    }

    bool bit;
    switch (handle->state)
    {
    case MODEM_STATE_TX_TIMING_PREAMBLE:
        bit_unpacker_pop(&handle->bit_unpacker, &handle->tx_buffer, &bit);
        handle->preamble_sent++;
        if (handle->preamble_sent >= pconfigTX_PREAMBLE_BITS)
        {
            handle->state = MODEM_STATE_TX_SYNC;
            handle->preamble_sent = 0;
        }
        break;
    case MODEM_STATE_TX_SYNC:
        bit_unpacker_pop(&handle->bit_unpacker, &handle->tx_buffer, &bit);
        handle->preamble_sent++;
        if (handle->preamble_sent >= pconfigSYNC_BITS) // 16-bit 0xABBA sync word
        {
            // The sync word is not bit-stuffed.  Seed the stuffer with its
            // final bit so the packet's first run is counted correctly.
            // The sync bit is not data, so start the run count at zero even
            // though the previous bit (the last sync bit) is known.
            handle->bit_stuffer.last_bit = (pconfigSYNC_WORD & 1) != 0;
            handle->bit_stuffer.consecutive_count = 0;
            handle->bit_stuffer.initialized = true;
            handle->state = MODEM_STATE_TX_PACKET;
            handle->preamble_sent = 0;
        }
        break;
    case MODEM_STATE_TX_PACKET:
        // Bit stuffing
        bit_unpacker_peek(&handle->bit_unpacker, &handle->tx_buffer, &bit);
        bool consumed_input;
        if (bit_stuffer_process(&handle->bit_stuffer, bit, &bit, &consumed_input))
        {
            LOG_ERROR("Failed to process bit stuffer");
            return -1;
        }
        if (consumed_input)
        {
            bit_unpacker_pop(&handle->bit_unpacker, &handle->tx_buffer, &bit); // Consume input bit if it was processed (not just a stuffed bit)
        }
        break;
    }
    if (bit)
    {
        dac_bsp_set_tone(pconfigMODEM_FREQ_1);
    }
    else
    {
        dac_bsp_set_tone(pconfigMODEM_FREQ_0);
    }
}

int _handle_rx(modem_handle_t *handle)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("Handle is NULL");
        return -1;
    }

    if (adc_bsp_data_available())
    {
        // Get samples from ADC and push to decoder input buffer
        if (adc_bsp_get_data(&handle->decoder.input_buffer))
        {
            LOG_ERROR("Failed to get ADC data");
            return -1;
        }
    }

    if (decoder_has_packet(&handle->decoder))
    {
        packet_t packet;
        if (decoder_get_packet(&handle->decoder, &packet))
        {
            LOG_ERROR("Failed to get decoded packet");
            return -1;
        }

        // Send packet to orchestrator for processing
        if (orchestrator_packet_callback(handle->orchestrator_ctx, &packet))
        {
            LOG_ERROR("Failed to send packet to orchestrator");
            return -1;
        }
    }

    return ret;
}