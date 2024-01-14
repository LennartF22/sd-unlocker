#include "helpers.h"

#include <array>
#include <charconv>

uint8_t get_csd_version(std::span<const uint8_t, SD_CSD_SIZE> csd)
{
    return (csd[0] >> 6) & 0x3;
}

uint64_t get_capacity(std::span<const uint8_t, SD_CSD_SIZE> csd)
{
    uint8_t version = get_csd_version(csd);
    uint64_t capacity = 0;
    if (version == 0x0) { // 1.0 (standard capacity)
        uint32_t c_size = ((csd[6] & 0x03) << 10) | (csd[7] << 2) | ((csd[8] >> 6) & 0x03);
        uint8_t c_size_mult = ((csd[9] & 0x03) << 1) | ((csd[10] >> 7) & 0x01);
        uint8_t read_bl_len = csd[5] & 0x0f;
        capacity = static_cast<uint64_t>(c_size + 1) << (c_size_mult + 2) << read_bl_len;
    } else if (version == 0x1) { // 2.0 (SDHC and SDXC)
        uint32_t c_size = ((csd[7] & 0x3f) << 16) | (csd[8] << 8) | (csd[9] << 0);
        capacity = static_cast<uint64_t>(c_size + 1) << 19;
    } else if (version == 0x2) { // 3.0 (SDUC)
        uint32_t c_size = ((csd[6] & 0x0f) << 24) | (csd[7] << 16) | (csd[8] << 8) | (csd[9] << 0);
        capacity = static_cast<uint64_t>(c_size + 1) << 19;
    }
    return capacity;
}

void decode_csd_version(uint8_t csd_version, const char **csd_version_str)
{
    switch (csd_version) {
    case 0x0:
        *csd_version_str = "1.0 (Standard Capacity)";
        break;
    case 0x1:
        *csd_version_str = "2.0 (SDHC/SDXC)";
        break;
    case 0x2:
        *csd_version_str = "3.0 (SDUC)";
        break;
    default:
        *csd_version_str = "Unknown";
        break;
    }
}

void bytes_to_human_readable(uint64_t bytes, float &value, const char **unit)
{
    constexpr std::array units = {"B", "KiB", "MiB", "GiB", "TiB"};

    value = static_cast<float>(bytes);
    size_t unit_index = 0;
    while (value >= 1024 && unit_index + 1 < units.size()) {
        value /= 1024;
        ++unit_index;
    }
    *unit = units[unit_index];
}

const char *get_error_name(int res) {
    switch (res) {
    case SD_ERROR_INCORRECT_STATE:
        return "INCORRECT_STATE";
    case SD_ERROR_TIMEOUT:
        return "TIMEOUT";
    case SD_ERROR_BUSY:
        return "BUSY";
    case SD_ERROR_WRONG_STATUS:
        return "WRONG_STATUS";
    case SD_ERROR_WRONG_TOKEN:
        return "WRONG_TOKEN";
    case SD_ERROR_DATA_CRC_MISMATCH:
        return "DATA_CRC_MISMATCH";
    case SD_ERROR_WRITE_FAILED:
        return "WRITE_FAILED";
    case SD_ERROR_INVALID_PARAMETER:
        return "INVALID_PARAMETER";
    case SD_ERROR_INVALID_COMMAND:
        return "INVALID_COMMAND";
    case SD_ERROR_LOCK_UNLOCK_FAIL:
        return "LOCK_UNLOCK_FAIL";
    case SD_ERROR_INVALID_STUFF_BYTE:
        return "INVALID_STUFF_BYTE";
    case SD_ERROR_INVALID_BUSY_BYTE:
        return "INVALID_BUSY_BYTE";
    case SD_ERROR_UNSUPPORTED_VOLTAGE:
        return "UNSUPPORTED_VOLTAGE";
    default:
        return "UNKNOWN";
    }
}

bool hex_string_to_buffer(std::string_view hex, std::span<uint8_t> buffer)
{
    if (hex.size() != 2 * buffer.size()) {
        return false;
    }

    for (size_t i = 0; i < buffer.size(); ++i) {
        const char *p = hex.data() + 2 * i;
        auto [ptr, ec] = std::from_chars(p, p + 2, buffer[i], 16);
        if (ec != std::errc {} || ptr != p + 2) {
            return false;
        }
    }

    return true;
}
