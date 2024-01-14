#pragma once

#include <cstdint>
#include <cstddef>
#include <span>

void crc7_round(uint8_t *crc, uint8_t data);
void crc7_rounds(uint8_t *crc, std::span<const uint8_t> data);
uint8_t crc7(std::span<const uint8_t> data);

void crc16_round(uint16_t *crc, uint8_t data);
void crc16_rounds(uint16_t *crc, std::span<const uint8_t> data);
uint16_t crc16(std::span<const uint8_t> data);
