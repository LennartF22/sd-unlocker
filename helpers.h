#pragma once

#include "sd.h"

#include <cstdint>
#include <cstddef>
#include <span>
#include <string_view>

uint8_t get_csd_version(std::span<const uint8_t, SD_CSD_SIZE> csd);

uint64_t get_capacity(std::span<const uint8_t, SD_CSD_SIZE> csd);

void decode_csd_version(uint8_t csd_version, const char **csd_version_str);

void bytes_to_human_readable(uint64_t bytes, float &value, const char **unit);

const char *get_error_name(int res);

bool hex_string_to_buffer(std::string_view hex, std::span<uint8_t> buffer);
