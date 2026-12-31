#include "decoding/byte_assembler.h"

#include <stdlib.h>
#include <stdint.h>

#include "c-logger.h"
#include "interface/pconfig.h"

// Prvate function declarations
static uint16_t swap16(uint16_t v);
static int _process_bit(byte_assembler_handle_t *handle, decoder_handle_t *ctx, bool bit);

// =-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// PUBLIC FUNCTIONS
// =-=-=-=-=-=-=-=-=-=-=-=-=-=-=

int byte_assembler_init(byte_assembler_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("Byte assembler handle is NULL");
        return -1;
    }

    handle->current_byte = 0;
    handle->bits_collected = 0;
    handle->preamble = pconfigSYNC_WORD; // 16-bit sync word
    handle->preamble_buffer = 0;
    handle->preamble_found = false;
    handle->state = BYTE_ASSEMBLER_WAITING_FOR_PREAMBLE;

    bit_unstuffer_init(&handle->bit_unstuffer);

    return 0;
}

int byte_assembler_deinit(byte_assembler_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("Byte assembler handle is NULL");
        return -1;
    }

    return 0;
}

int byte_assembler_set_preamble(byte_assembler_handle_t *handle, uint16_t preamble)
{
    if (!handle)
    {
        LOG_ERROR("Byte assembler handle is NULL");
        return -1;
    }

    handle->preamble = preamble;
    handle->preamble_buffer = 0;
    handle->preamble_found = false;
    handle->current_byte = 0;
    handle->bits_collected = 0;
    handle->state = BYTE_ASSEMBLER_WAITING_FOR_PREAMBLE;
    return 0;
}

int byte_assembler_process_bit(byte_assembler_handle_t *handle, decoder_handle_t *ctx, bool bit)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("Byte assembler handle is NULL");
        return -1;
    }

    if (bit)
    {
        LOG_DEBUG("Handling 1");
    }
    else
    {
        LOG_DEBUG("Handling 0");
    }

    if (_process_bit(handle, ctx, bit))
    {
        LOG_ERROR("Failed to process bit");
        ret = -1;
        goto failed;
    }

failed:
    return ret;
}

int byte_assembler_reset(byte_assembler_handle_t *handle)
{
    if (!handle)
    {
        LOG_ERROR("Byte assembler handle is NULL");
        return -1;
    }

    handle->current_byte = 0;
    handle->bits_collected = 0;
    handle->preamble_buffer = 0;
    handle->preamble_found = false;
    handle->state = BYTE_ASSEMBLER_WAITING_FOR_PREAMBLE;
    return 0;
}

// =-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// PRIVATE FUNCTIONS
// =-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static int _process_bit(byte_assembler_handle_t *handle, decoder_handle_t *ctx, bool bit)
{
    int ret = 0;

    if (!handle)
    {
        LOG_ERROR("Byte assembler handle is NULL");
        return -1;
    }

    if (handle->state == BYTE_ASSEMBLER_WAITING_FOR_PREAMBLE)
    {
        // Shift in one bit and compare against the 16-bit sync word.
        handle->preamble_buffer =
            (uint16_t)((handle->preamble_buffer << 1) | (uint16_t)(bit & 1));

        if (handle->preamble_buffer == handle->preamble)
        {
            handle->preamble_found = true;
            LOG_DEBUG("Sync detected, aligning bytes");
            // Reset byte assembly state
            handle->current_byte = 0;
            handle->bits_collected = 0;

            bit_unstuffer_reset(&handle->bit_unstuffer); // Reset bit unstuffer state for new packet
            // The sync word is not data, but its last bit is the previous
            // bit for the first packet bit.  Match the TX stuffer, which also
            // starts with a zero run count so the first run is counted from
            // the first data bit, not from the sync bit.
            handle->bit_unstuffer.last_bit = (handle->preamble & 0x0001) != 0;
            handle->bit_unstuffer.consecutive_count = 0;
            handle->bit_unstuffer.initialized = true;
            handle->state = BYTE_ASSEMBLER_ASSEMBLING;
            if(decoder_sync_word_detected(ctx))
            {
                LOG_ERROR("Failed to notify decoder of sync word");
                return -1;
            }
        }
        return 0;
    }

    // BYTE_ASSEMBLER_ASSEMBLING: the sync has been found, so subsequent
    // bits are packet data.  Remove HDLC bit stuffing and assemble bytes.
    bool valid;
    bit_unstuffer_process(&handle->bit_unstuffer, bit, &bit, &valid);
    if (!valid)
    {
        LOG_DEBUG("Bit was a stuffed bit, discarded");
        return 0; // Stuffed bit, ignore
    }

    handle->current_byte |= (bit & 0x01) << (7 - handle->bits_collected);

    handle->bits_collected++;

    if (handle->bits_collected >= 8)
    {
        LOG_DEBUG("Assembled byte: 0x%02X", handle->current_byte);
        if (decoder_process_byte(ctx, handle->current_byte))
        {
            LOG_ERROR("Failed to process assembled byte");
            ret = -1;
            goto failed;
        }
        handle->current_byte = 0;
        handle->bits_collected = 0;
    }

failed:
    return ret;
}