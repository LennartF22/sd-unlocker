#pragma once

#include "hardware/spi.h"

#include <cstdint>
#include <optional>
#include <span>

#define SD_SUCCESS 0
#define SD_ERROR_INCORRECT_STATE (-1)
#define SD_ERROR_TIMEOUT (-2)
#define SD_ERROR_BUSY (-3)
#define SD_ERROR_WRONG_STATUS (-4)
#define SD_ERROR_WRONG_TOKEN (-5)
#define SD_ERROR_DATA_CRC_MISMATCH (-6)
#define SD_ERROR_WRITE_FAILED (-7)
#define SD_ERROR_INVALID_PARAMETER (-8)
#define SD_ERROR_INVALID_COMMAND (-9)
#define SD_ERROR_LOCK_UNLOCK_FAIL (-10)
#define SD_ERROR_INVALID_STUFF_BYTE (-11)
#define SD_ERROR_INVALID_BUSY_BYTE (-12)
#define SD_ERROR_UNSUPPORTED_VOLTAGE (-13)

#define SD_CSD_SIZE 16
#define SD_CID_SIZE 16

#define SD_PASSWORD_MAX_SIZE 16

#define SD_BLOCK_SIZE 512

enum SDState {
    SD_STATE_UNINITIALIZED,
    SD_STATE_INITIALIZED,
    SD_STATE_READING,
    SD_STATE_WRITING,
    SD_STATE_WRITING_FAILED
};

class SD {
public:
    SD(spi_inst_t *spi, uint sck_pin, uint mosi_pin, uint miso_pin, uint cs_pin);

    void setup();
    int initialize();

    int read_csd(std::span<uint8_t, SD_CSD_SIZE> csd);
    int read_cid(std::span<uint8_t, SD_CID_SIZE> cid);
    int get_full_status(uint16_t &full_status);

    int set_pwd(std::span<const uint8_t> pwd);
    int clear_pwd(std::span<const uint8_t> pwd);
    int erase_pwd();
    int lock(std::span<const uint8_t> pwd);
    int unlock(std::span<const uint8_t> pwd);

    int read_single(uint32_t pos, std::span<uint8_t, SD_BLOCK_SIZE> buffer);
    int read_multi_init(uint32_t pos);
    int read_multi_next(std::span<uint8_t, SD_BLOCK_SIZE> buffer);
    int read_multi_next_dma(std::span<uint8_t, SD_BLOCK_SIZE> buffer);
    int read_multi_stop();

    int write_single(uint32_t pos, std::span<const uint8_t, SD_BLOCK_SIZE> buffer);
    int write_multi_init(uint32_t pos);
    int write_multi_next(std::span<const uint8_t, SD_BLOCK_SIZE> buffer);
    int write_multi_stop();

    int erase(uint32_t pos, uint32_t count);

private:
    void cs_assert();
    void cs_deassert();

    uint8_t send(uint8_t value);
    uint8_t send_with_crc(uint8_t value, uint16_t &crc);
    void send_with_crc(std::span<const uint8_t> buffer, uint16_t &crc);
    void send_stuff();
    int wait_status(uint8_t &status);
    int wait_data(std::span<uint8_t> buffer);
    int wait_busy(uint32_t timeout_ms);
    int wait_bytes(uint8_t tx, uint8_t rx, uint8_t &value, uint32_t max_bytes);
    int wait_time(uint8_t tx, uint8_t rx, uint8_t &value, uint32_t timeout_ms);

    uint8_t send_data(std::span<const uint8_t> buffer, bool multi = false);

    void send_cmd_raw(uint8_t cmd, uint32_t param);
    int send_cmd_r1(uint8_t cmd, uint32_t param, uint8_t &status);
    int send_cmd_r1b(uint8_t cmd, uint32_t param, uint8_t &status, uint32_t busy_timeout_ms, bool stuff = false);
    int send_cmd_r2(uint8_t cmd, uint32_t param, uint8_t &status, uint8_t &status_ex);
    int send_cmd_r3(uint8_t cmd, uint32_t param, uint8_t &status, uint32_t &status_ex);
    int send_cmd_r7(uint8_t cmd, uint32_t param, uint8_t &status, uint32_t &status_ex);
    int send_acmd_r1(uint8_t acmd, uint32_t param, uint8_t &status);
    int send_acmd_r2(uint8_t acmd, uint32_t param, uint8_t &status, uint8_t &status_ex);

    int send_cmd0(uint8_t &status);
    int send_cmd8();
    int send_acmd41();
    int read_ocr(uint32_t &ocr);
    int set_crc(bool crc);
    int set_blocklen(uint32_t blocklen);
    int send_cmd42(uint8_t op, std::optional<std::span<const uint8_t>> pwd = std::nullopt);
    int prepare_data_access(uint32_t &pos);
    int prepare_data_erase(uint32_t &pos, uint32_t &count);

    spi_inst_t *spi;
    uint sck_pin;
    uint mosi_pin;
    uint miso_pin;
    uint cs_pin;
    uint32_t timeout_startup_ms;
    uint32_t timeout_read_ms;
    uint32_t timeout_write_ms;
    uint32_t timeout_erase_ms;

    SDState state;
    bool ver20;
    bool ccs;
};
