#ifndef CRC16_H
#define CRC16_H

#include <stddef.h>
#include <stdint.h>

/**
 * @brief CRC-16/CCITT-FALSE.
 *
 * Polynomial 0x1021, initial value 0xFFFF, no input/output reflection,
 * no final XOR. The check value for ASCII "123456789" is 0x29B1.
 *
 * @param data Data to checksum.
 * @param len  Number of bytes in data.
 * @return The calculated CRC-16.
 */
uint16_t crc16_ccitt_false(const uint8_t *data, size_t len);

/**
 * @brief Update a CRC-16/CCITT-FALSE checksum with additional data.
 *
 * @param crc Current CRC (0xFFFF for a fresh calculation).
 * @param data Data to checksum.
 * @param len  Number of bytes in data.
 * @return The updated CRC-16.
 */
uint16_t crc16_ccitt_false_update(uint16_t crc, const uint8_t *data, size_t len);

#endif // CRC16_H