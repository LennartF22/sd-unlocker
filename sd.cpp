#include "sd.h"

#include "crc.h"

#include "hardware/gpio.h"
#include "hardware/dma.h"
#include "pico/time.h"

#include <cstdio>
#include <sys/types.h> // Include before cinttypes, see https://github.com/raspberrypi/pico-sdk/pull/1863
#include <cinttypes>

using std::printf;

#define SD_SPI_STUFF 0xff
#define SD_SPI_SPEED_INIT (400 * 1000) // 400 kHz
#define SD_SPI_SPEED (8 * 1000 * 1000) // 8 MHz, up to 25 MHz supported by all SD cards

#define SD_BLOCK_TOKEN_BUSY 0xff
#define SD_BLOCK_TOKEN 0xfe
#define SD_BLOCK_TOKEN_WRITE_MULTI 0xfc
#define SD_BLOCK_TOKEN_WRITE_STOP 0xfd

#define SD_CMD42_SET_PWD 0b0001
#define SD_CMD42_CLEAR_PWD 0b0010
#define SD_CMD42_LOCK 0b0100
#define SD_CMD42_UNLOCK 0b0000
#define SD_CMD42_ERASE 0b1000

#define SD_STATUS_PARAMETER_ERROR 0x40
#define SD_STATUS_IDLE 0x01
#define SD_STATUS_INVALID_COMMAND 0x04

#define SD_OCR_3V3_MASK ((1u << 20) | (1u << 21)) // 3.2-3.4 V

#define SD_FULL_STATUS_LOCK_UNLOCK_FAIL 0x0002

#define ensure_state(target_state) \
    do { \
        if (this->state != (target_state)) { \
            return SD_ERROR_INCORRECT_STATE; \
        } \
    } while (false)

SD::SD(spi_inst_t *spi, uint sck_pin, uint mosi_pin, uint miso_pin, uint cs_pin) :
    spi(spi),
    sck_pin(sck_pin),
    mosi_pin(mosi_pin),
    miso_pin(miso_pin),
    cs_pin(cs_pin),
    timeout_startup_ms(2000),
    timeout_read_ms(200),
    timeout_write_ms(500),
    timeout_erase_ms(60000),
    state(SD_STATE_UNINITIALIZED)
{

}

void SD::setup()
{
    spi_init(spi, SD_SPI_SPEED_INIT);

    gpio_put(cs_pin, 1);
    gpio_set_function(cs_pin, GPIO_FUNC_SIO);
    gpio_set_dir(cs_pin, GPIO_OUT);

    gpio_set_function(sck_pin, GPIO_FUNC_SPI);
    //gpio_set_dir(sck_pin, GPIO_OUT);

    gpio_set_function(mosi_pin, GPIO_FUNC_SPI);
    //gpio_set_dir(mosi_pin, GPIO_OUT);

    gpio_pull_up(miso_pin);
    gpio_set_function(miso_pin, GPIO_FUNC_SPI);
    //gpio_set_dir(miso_pin, GPIO_IN);
}

int SD::initialize()
{
    int res;

    state = SD_STATE_UNINITIALIZED;
    cs_deassert();
    spi_set_baudrate(spi, SD_SPI_SPEED_INIT);

    // May need multiple attempts for initializing an SD card that is not in
    // SPI mode yet (i.e. after just powering up) with SD card modules that use
    // a buffer and leave MISO floating or use a pull-down instead of a
    // pull-up, because the SD card will only start driving MISO a couple of
    // cycles after receiving CMD0
    for (uint8_t attempt = 0;; ++attempt) {
        for (uint8_t i = 0; i < 50; ++i) {
            send_stuff();
        }

        uint8_t status;
        if ((res = send_cmd0(status)) < 0) {
            return res;
        }
        if (status != SD_STATUS_IDLE) {
            printf("CMD0 unexpected status: %02" PRIx8 "\n", status);
            if (attempt < 3) {
                continue;
            }
            return SD_ERROR_WRONG_STATUS;
        }

        break;
    }

    // A few SD cards behave weirdly when initializing after receiving their
    // first CMD0 after a power cycle, like having output that is not aligned
    // properly or rejecting commands. By waiting for some time and cycling the
    // clock for a few cycles after the internal initialization was performed
    // (with CS deasserted), the issue is mitigated
    sleep_ms(50);
    send_stuff();

    res = send_cmd8();
    if (res == SD_SUCCESS) {
        ver20 = true;
    } else if (res == SD_ERROR_INVALID_COMMAND) {
        ver20 = false;
    } else if (res < 0) {
        return res;
    }
    if (ver20) {
        printf("SD card version 2.0 or higher detected\n");
    } else {
        printf("SD card version 1.x or non-SD card detected\n");
    }

    uint32_t ocr;
    if ((res = read_ocr(ocr)) < 0) {
        return res;
    }
    if ((ocr & SD_OCR_3V3_MASK) != SD_OCR_3V3_MASK) {
        printf("SD card does not support 3.3 V (OCR: %08" PRIx32 ")\n", ocr);
        return SD_ERROR_UNSUPPORTED_VOLTAGE;
    }

    printf("SD card starting ...\n");
    absolute_time_t deadline = make_timeout_time_ms(timeout_startup_ms);
    while (true) {
        res = send_acmd41();
        if (res == SD_ERROR_INVALID_COMMAND) {
            printf("Not an SD card, probably MMC!\n");
        }
        if (res < 0) {
            return res;
        }
        if (res) {
            break;
        }
        if (time_reached(deadline)) {
            printf("SD card initialization timeout\n");
            return SD_ERROR_TIMEOUT;
        }

        sleep_ms(1);
    }
    printf("SD card started\n");

    // Some SD cards only accept CMD59 after ACMD41, although that violate SD spec?
    if ((res = set_crc(true)) < 0) {
        return res;
    }

    if ((res = read_ocr(ocr)) < 0) {
        return res;
    }
    if ((ocr & SD_OCR_3V3_MASK) != SD_OCR_3V3_MASK) {
        printf("SD card does not support 3.3 V (OCR: %08" PRIx32 ")\n", ocr);
        return SD_ERROR_UNSUPPORTED_VOLTAGE;
    }
    if (!(ocr & (1u << 31))) {
        printf("SD card busy unexpectedly\n");
        return SD_ERROR_BUSY;
    }

    if (ver20) {
        ccs = ocr & (1u << 30);
    } else {
        ccs = false;
    }
    if (ccs) {
        printf("SD card is SDHC or SDXC\n");
    } else {
        printf("SD card is standard capacity\n");
    }

    spi_set_baudrate(spi, SD_SPI_SPEED);

    state = SD_STATE_INITIALIZED;

    return SD_SUCCESS;
}

int SD::read_csd(std::span<uint8_t, SD_CSD_SIZE> csd)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    cs_assert();

    uint8_t status;
    if ((res = send_cmd_r1(9, 0, status)) < 0) { // CMD9
        goto out;
    }
    if (status != 0x00) {
        printf("CMD9 unexpected status: %02" PRIx8 "\n", status);
        res = SD_ERROR_WRONG_STATUS;
        goto out;
    }

    if ((res = wait_data(csd)) < 0) {
        goto out;
    }

    res = SD_SUCCESS;

out:
    cs_deassert();
    send_stuff();

    return res;
}

int SD::read_cid(std::span<uint8_t, SD_CID_SIZE> cid)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    cs_assert();

    uint8_t status;
    if ((res = send_cmd_r1(10, 0, status)) < 0) { // CMD10
        goto out;
    }
    if (status != 0x00) {
        printf("CMD10 unexpected status: %02" PRIx8 "\n", status);
        res = SD_ERROR_WRONG_STATUS;
        goto out;
    }

    if ((res = wait_data(cid)) < 0) {
        goto out;
    }

    res = SD_SUCCESS;

out:
    cs_deassert();
    send_stuff();

    return res;
}

int SD::get_full_status(uint16_t &full_status)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    cs_assert();

    uint8_t status, status_ex;
    res = send_cmd_r2(13, 0, status, status_ex); // CMD13

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if ((status & ~SD_STATUS_IDLE) != 0x00) {
        printf("CMD13 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    full_status = (status << 8) | (status_ex << 0);

    return SD_SUCCESS;
}

int SD::set_pwd(std::span<const uint8_t> pwd)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if ((res = send_cmd42(SD_CMD42_SET_PWD, pwd)) < 0) {
        return res;
    }

    uint16_t full_status;
    if ((res = get_full_status(full_status)) < 0) {
        return res;
    }
    return (full_status & SD_FULL_STATUS_LOCK_UNLOCK_FAIL) ? SD_ERROR_LOCK_UNLOCK_FAIL : SD_SUCCESS;
}

int SD::clear_pwd(std::span<const uint8_t> pwd)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if ((res = send_cmd42(SD_CMD42_CLEAR_PWD, pwd)) < 0) {
        return res;
    }

    uint16_t full_status;
    if ((res = get_full_status(full_status)) < 0) {
        return res;
    }
    return (full_status & SD_FULL_STATUS_LOCK_UNLOCK_FAIL) ? SD_ERROR_LOCK_UNLOCK_FAIL : SD_SUCCESS;
}

int SD::erase_pwd()
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if ((res = send_cmd42(SD_CMD42_ERASE)) < 0) {
        return res;
    }

    uint16_t full_status;
    if ((res = get_full_status(full_status)) < 0) {
        return res;
    }
    return (full_status & SD_FULL_STATUS_LOCK_UNLOCK_FAIL) ? SD_ERROR_LOCK_UNLOCK_FAIL : SD_SUCCESS;
}

int SD::lock(std::span<const uint8_t> pwd)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if ((res = send_cmd42(SD_CMD42_LOCK, pwd)) < 0) {
        return res;
    }

    uint16_t full_status;
    if ((res = get_full_status(full_status)) < 0) {
        return res;
    }
    return (full_status & SD_FULL_STATUS_LOCK_UNLOCK_FAIL) ? SD_ERROR_LOCK_UNLOCK_FAIL : SD_SUCCESS;
}

int SD::unlock(std::span<const uint8_t> pwd)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if ((res = send_cmd42(SD_CMD42_UNLOCK, pwd)) < 0) {
        return res;
    }

    uint16_t full_status;
    if ((res = get_full_status(full_status)) < 0) {
        return res;
    }
    return (full_status & SD_FULL_STATUS_LOCK_UNLOCK_FAIL) ? SD_ERROR_LOCK_UNLOCK_FAIL : SD_SUCCESS;
}

int SD::read_single(uint32_t pos, std::span<uint8_t, SD_BLOCK_SIZE> buffer)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if ((res = prepare_data_access(pos)) < 0) {
        return res;
    }

    cs_assert();

    uint8_t status;
    if ((res = send_cmd_r1(17, pos, status)) < 0) { // CMD17
        goto out;
    }
    if (status != 0x00) {
        printf("CMD17 unexpected status: %02" PRIx8 "\n", status);
        res = SD_ERROR_WRONG_STATUS;
        goto out;
    }

    // Expect a stuff byte from the SD card before the token, because N_AC >= 1
    uint8_t stuff;
    stuff = send(SD_SPI_STUFF);
    if (stuff != SD_SPI_STUFF) {
        printf("Invalid stuff byte: %02" PRIx8 "\n", stuff);
        res = SD_ERROR_INVALID_STUFF_BYTE;
        goto out;
    }

    if ((res = wait_data(buffer)) < 0) {
        goto out;
    }

    res = SD_SUCCESS;

out:
    cs_deassert();
    send_stuff();

    return res;
}

int SD::read_multi_init(uint32_t pos)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if ((res = prepare_data_access(pos)) < 0) {
        return res;
    }

    cs_assert();

    uint8_t status;
    if ((res = send_cmd_r1(18, pos, status)) < 0) { // CMD18
        cs_deassert();
        send_stuff();

        return res;
    }
    if (status != 0x00) {
        cs_deassert();
        send_stuff();

        printf("CMD18 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    // Expect a stuff byte from the SD card before the token, because N_AC >= 1
    uint8_t stuff = send(SD_SPI_STUFF);
    if (stuff != SD_SPI_STUFF) {
        cs_deassert();
        send_stuff();

        printf("Invalid stuff byte: %02" PRIx8 "\n", stuff);
        return SD_ERROR_INVALID_STUFF_BYTE;
    }

    state = SD_STATE_READING;

    return SD_SUCCESS;
}

int SD::read_multi_next(std::span<uint8_t, SD_BLOCK_SIZE> buffer)
{
    int res;
    ensure_state(SD_STATE_READING);

    if ((res = wait_data(buffer)) < 0) {
        return res;
    }

    // Expect a stuff byte from the SD card before the token, because N_AC >= 1
    uint8_t stuff = send(SD_SPI_STUFF);
    if (stuff != SD_SPI_STUFF) {
        cs_deassert();
        send_stuff();

        printf("Invalid stuff byte: %02" PRIx8 "\n", stuff);
        return SD_ERROR_INVALID_STUFF_BYTE;
    }

    return SD_SUCCESS;
}

int SD::read_multi_next_dma(std::span<uint8_t, SD_BLOCK_SIZE> buffer)
{
    int res;
    ensure_state(SD_STATE_READING);

    uint8_t token;
    if ((res = wait_time(SD_SPI_STUFF, SD_BLOCK_TOKEN_BUSY, token, timeout_read_ms)) < 0) {
        return res;
    }
    if (token != SD_BLOCK_TOKEN) {
        printf("Wrong data token: %02" PRIx8 "\n", token);
        return SD_ERROR_WRONG_TOKEN;
    }

    const uint tx_ch = dma_claim_unused_channel(true);
    const uint rx_ch = dma_claim_unused_channel(true);

    constexpr uint8_t stuff = SD_SPI_STUFF;

    dma_channel_config tx_conf = dma_channel_get_default_config(tx_ch);
    channel_config_set_transfer_data_size(&tx_conf, DMA_SIZE_8);
    channel_config_set_dreq(&tx_conf, spi_get_dreq(spi, true));
    channel_config_set_read_increment(&tx_conf, false);
    channel_config_set_write_increment(&tx_conf, false);
    dma_channel_configure(tx_ch, &tx_conf, &spi_get_hw(spi)->dr, &stuff, SD_BLOCK_SIZE, false);

    dma_channel_config rx_conf = dma_channel_get_default_config(rx_ch);
    channel_config_set_transfer_data_size(&rx_conf, DMA_SIZE_8);
    channel_config_set_dreq(&rx_conf, spi_get_dreq(spi, false));
    channel_config_set_read_increment(&rx_conf, false);
    channel_config_set_write_increment(&rx_conf, true);
    channel_config_set_sniff_enable(&rx_conf, true);
    dma_sniffer_set_data_accumulator(0u);
    dma_sniffer_enable(rx_ch, DMA_SNIFF_CTRL_CALC_VALUE_CRC16, true);
    dma_channel_configure(rx_ch, &rx_conf, buffer.data(), &spi_get_hw(spi)->dr, buffer.size(), false);

    dma_start_channel_mask((1u << tx_ch) | (1u << rx_ch));
    dma_channel_wait_for_finish_blocking(rx_ch);
    if (dma_channel_is_busy(tx_ch)) {
        panic("DMA RX completed before TX");
    }

    uint16_t actual_crc = dma_sniffer_get_data_accumulator();
    dma_sniffer_disable();
    dma_channel_unclaim(tx_ch);
    dma_channel_unclaim(rx_ch);

    uint8_t crc_high, crc_low;
    spi_read_blocking(spi, SD_SPI_STUFF, &crc_high, 1);
    spi_read_blocking(spi, SD_SPI_STUFF, &crc_low, 1);
    uint16_t crc = (static_cast<uint16_t>(crc_high) << 8) | static_cast<uint16_t>(crc_low);

    if (crc != actual_crc) {
        printf("Data CRC mismatch: %04" PRIx16 " != %04" PRIx16 "\n", crc, actual_crc);
        return SD_ERROR_DATA_CRC_MISMATCH;
    }

    // Expect a stuff byte from the SD card before the token, because N_AC >= 1
    uint8_t stuff2 = send(SD_SPI_STUFF);
    if (stuff2 != SD_SPI_STUFF) {
        cs_deassert();
        send_stuff();

        printf("Invalid stuff byte: %02" PRIx8 "\n", stuff2);
        return SD_ERROR_INVALID_STUFF_BYTE;
    }

    return SD_SUCCESS;
}

int SD::read_multi_stop()
{
    int res;
    ensure_state(SD_STATE_READING);

    uint8_t status;
    res = send_cmd_r1b(12, 0, status, timeout_write_ms, true); // CMD12

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    // May get parameter error when issuing CMD12 after reading last block
    if ((status & ~SD_STATUS_PARAMETER_ERROR) != 0x00) {
        printf("CMD12 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    state = SD_STATE_INITIALIZED;

    return SD_SUCCESS;
}

int SD::write_single(uint32_t pos, std::span<const uint8_t, SD_BLOCK_SIZE> buffer)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if ((res = prepare_data_access(pos)) < 0) {
        return res;
    }

    cs_assert();

    uint8_t status;
    if ((res = send_cmd_r1(24, pos, status)) < 0) { // CMD24
        cs_deassert();
        send_stuff();

        return res;
    }
    if (status != 0x00) {
        cs_deassert();
        send_stuff();

        printf("CMD24 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    send_stuff();

    uint8_t result = send_data(buffer);
    res = wait_busy(timeout_write_ms);

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if (result != 0x05) {
        printf("CMD24 write error: %02" PRIx8 "\n", result);
        return SD_ERROR_WRITE_FAILED;
    }

    return SD_SUCCESS;
}

int SD::write_multi_init(uint32_t pos)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if ((res = prepare_data_access(pos)) < 0) {
        return res;
    }

    cs_assert();

    uint8_t status;
    if ((res = send_cmd_r1(25, pos, status)) < 0) { // CMD25
        cs_deassert();
        send_stuff();

        return res;
    }
    if (status != 0x00) {
        cs_deassert();
        send_stuff();

        printf("CMD25 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    send_stuff();

    state = SD_STATE_WRITING;

    return SD_SUCCESS;
}

int SD::write_multi_next(std::span<const uint8_t, SD_BLOCK_SIZE> buffer)
{
    int res;
    ensure_state(SD_STATE_WRITING);

    uint8_t result = send_data(buffer, true);
    res = wait_busy(timeout_write_ms);

    send_stuff();

    if (res < 0) {
        return res;
    }
    if (result != 0x05) {
        state = SD_STATE_WRITING_FAILED;
        printf("CMD25 write error: %02" PRIx8 "\n", result);
        return SD_ERROR_WRITE_FAILED;
    }

    return SD_SUCCESS;
}

int SD::write_multi_stop()
{
    if (state == SD_STATE_WRITING) {
        int res;

        send(SD_BLOCK_TOKEN_WRITE_STOP);
        send_stuff(); // 0 <= N_BR <= 1
        res = wait_busy(timeout_write_ms);

        cs_deassert();
        send_stuff();

        if (res < 0) {
            return res;
        }
    } else if (state == SD_STATE_WRITING_FAILED) {
        int res;

        uint8_t status;
        res = send_cmd_r1b(12, 0, status, timeout_write_ms); // CMD12

        cs_deassert();
        send_stuff();

        if (res < 0) {
            return res;
        }
        if (status != 0x00) {
            printf("CMD12 unexpected status: %02" PRIx8 "\n", status);
            return SD_ERROR_WRONG_STATUS;
        }
    } else {
        return SD_ERROR_INCORRECT_STATE;
    }

    state = SD_STATE_INITIALIZED;

    return SD_SUCCESS;
}

int SD::erase(uint32_t pos, uint32_t count)
{
    int res;
    ensure_state(SD_STATE_INITIALIZED);

    if (!count) {
        return SD_SUCCESS;
    }

    uint32_t last = pos + count - 1; // Overflows are checked below
    if ((res = prepare_data_erase(pos, last)) < 0) {
        return res;
    }

    uint8_t status;

    cs_assert();

    res = send_cmd_r1(32, pos, status); // CMD32

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if (status != 0x00) {
        printf("CMD32 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    cs_assert();

    res = send_cmd_r1(33, last, status); // CMD33

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if (status != 0x00) {
        printf("CMD33 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    cs_assert();

    res = send_cmd_r1b(38, 0, status, timeout_erase_ms); // CMD38

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if (status != 0x00) {
        printf("CMD38 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    return SD_SUCCESS;
}

void SD::cs_assert()
{
    gpio_put(cs_pin, 0);
}

void SD::cs_deassert()
{
    gpio_put(cs_pin, 1);
}

uint8_t SD::send(uint8_t value)
{
    uint8_t result;
    spi_write_read_blocking(spi, &value, &result, 1);
    return result;
}

uint8_t SD::send_with_crc(uint8_t value, uint16_t &crc)
{
    crc16_round(&crc, value);
    return send(value);
}

void SD::send_with_crc(std::span<const uint8_t> buffer, uint16_t &crc)
{
    if (buffer.empty()) {
        return;
    }

    spi_write_blocking(spi, buffer.data(), buffer.size());
    for (uint8_t byte : buffer) {
        crc16_round(&crc, byte);
    }
}

void SD::send_stuff()
{
    constexpr uint8_t stuff = SD_SPI_STUFF;
    spi_write_blocking(spi, &stuff, 1);
}

int SD::wait_status(uint8_t &status)
{
    int res;

    uint8_t _status;
    // While there is always one stuff byte for MMC, the SD specification allows
    // responses without delays (0 <= N_CR <= 8), so no stuffing is asserted
    if ((res = wait_bytes(SD_SPI_STUFF, 0xff, _status, 8)) < 0) {
        return res;
    }
    if (_status & 0x80) {
        printf("Abnormal status: %02" PRIx8 "\n", _status);
        return SD_ERROR_WRONG_STATUS;
    }

    status = _status;

    return SD_SUCCESS;
}

int SD::wait_data(std::span<uint8_t> buffer)
{
    int res;

    uint8_t token;
    if ((res = wait_time(SD_SPI_STUFF, SD_BLOCK_TOKEN_BUSY, token, timeout_read_ms)) < 0) {
        return res;
    }
    if (token != SD_BLOCK_TOKEN) {
        printf("Wrong data token: %02" PRIx8 "\n", token);
        return SD_ERROR_WRONG_TOKEN;
    }

    spi_read_blocking(spi, SD_SPI_STUFF, buffer.data(), buffer.size());

    uint8_t crc_high, crc_low;
    spi_read_blocking(spi, SD_SPI_STUFF, &crc_high, 1);
    spi_read_blocking(spi, SD_SPI_STUFF, &crc_low, 1);
    uint16_t crc = (static_cast<uint16_t>(crc_high) << 8) | static_cast<uint16_t>(crc_low);

    uint16_t actual_crc = crc16(buffer);
    if (crc != actual_crc) {
        printf("Data CRC mismatch: %04" PRIx16 " != %04" PRIx16 "\n", crc, actual_crc);
        return SD_ERROR_DATA_CRC_MISMATCH;
    }

    return SD_SUCCESS;
}

int SD::wait_busy(uint32_t timeout_ms)
{
    int res;

    uint8_t busy;
    if ((res = wait_time(SD_SPI_STUFF, 0x00, busy, timeout_ms)) < 0) {
        printf("SD card wait busy timeout\n");
        return res;
    }
    // First byte that is not 0x00 must be of form 2^k - 1
    if ((busy & (busy + 1)) != 0) {
        printf("SD card invalid busy release byte: %02" PRIx8 "\n", busy);
        return SD_ERROR_INVALID_BUSY_BYTE;
    }

    return SD_SUCCESS;
}

int SD::wait_bytes(uint8_t tx, uint8_t rx, uint8_t &value, uint32_t max_bytes)
{
    for (uint32_t i = 0; i <= max_bytes; ++i) {
        spi_read_blocking(spi, tx, &value, 1);
        if (value != rx) {
            return SD_SUCCESS;
        }
    }

    return SD_ERROR_TIMEOUT;
}

int SD::wait_time(uint8_t tx, uint8_t rx, uint8_t &value, uint32_t timeout_ms)
{
    absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
    while (true) {
        spi_read_blocking(spi, tx, &value, 1);
        if (value != rx) {
            return SD_SUCCESS;
        }
        if (time_reached(deadline)) {
            return SD_ERROR_TIMEOUT;
        }
    }
}

uint8_t SD::send_data(std::span<const uint8_t> buffer, bool multi)
{
    uint16_t crc = 0;
    send(multi ? SD_BLOCK_TOKEN_WRITE_MULTI : SD_BLOCK_TOKEN);
    send_with_crc(buffer, crc);
    send(crc >> 8);
    send(crc >> 0);

    uint8_t result = send(SD_SPI_STUFF);
    return result & 0x1f;
}

void SD::send_cmd_raw(uint8_t cmd, uint32_t param)
{
    uint8_t buffer[6] = {
        static_cast<uint8_t>(cmd | 0x40),
        static_cast<uint8_t>(param >> 24),
        static_cast<uint8_t>(param >> 16),
        static_cast<uint8_t>(param >> 8),
        static_cast<uint8_t>(param >> 0),
        0x01
    };
    buffer[5] |= crc7(std::span {buffer, 5}) << 1;
    spi_write_blocking(spi, buffer, 6);
}

int SD::send_cmd_r1(uint8_t cmd, uint32_t param, uint8_t &status)
{
    int res;

    send_cmd_raw(cmd, param);
    if ((res = wait_status(status)) < 0) {
        return res;
    }

    return SD_SUCCESS;
}

int SD::send_cmd_r1b(uint8_t cmd, uint32_t param, uint8_t &status, uint32_t busy_timeout_ms, bool stuff)
{
    int res;

    send_cmd_raw(cmd, param);
    if (stuff) {
        send_stuff(); // 2 bits can still be read data when issuing CMD12
    }
    if ((res = wait_status(status)) < 0) {
        return res;
    }
    if ((res = wait_busy(busy_timeout_ms)) < 0) {
        return res;
    }

    return SD_SUCCESS;
}

int SD::send_cmd_r2(uint8_t cmd, uint32_t param, uint8_t &status, uint8_t &status_ex)
{
    int res;

    send_cmd_raw(cmd, param);
    if ((res = wait_status(status)) < 0) {
        return res;
    }
    spi_read_blocking(spi, SD_SPI_STUFF, &status_ex, 1);

    return SD_SUCCESS;
}

int SD::send_cmd_r3(uint8_t cmd, uint32_t param, uint8_t &status, uint32_t &status_ex)
{
    int res;

    send_cmd_raw(cmd, param);
    if ((res = wait_status(status)) < 0) {
        return res;
    }
    uint8_t status_ex_24, status_ex_16, status_ex_8, status_ex_0;
    spi_read_blocking(spi, SD_SPI_STUFF, &status_ex_24, 1);
    spi_read_blocking(spi, SD_SPI_STUFF, &status_ex_16, 1);
    spi_read_blocking(spi, SD_SPI_STUFF, &status_ex_8, 1);
    spi_read_blocking(spi, SD_SPI_STUFF, &status_ex_0, 1);
    status_ex = (static_cast<uint32_t>(status_ex_24) << 24) | (static_cast<uint32_t>(status_ex_16) << 16) | (static_cast<uint32_t>(status_ex_8) << 8) | static_cast<uint32_t>(status_ex_0);

    return SD_SUCCESS;
}

int SD::send_cmd_r7(uint8_t cmd, uint32_t param, uint8_t &status, uint32_t &status_ex)
{
    int res;

    send_cmd_raw(cmd, param);
    if ((res = wait_status(status)) < 0) {
        return res;
    }
    uint8_t status_ex_24, status_ex_16, status_ex_8, status_ex_0;
    spi_read_blocking(spi, SD_SPI_STUFF, &status_ex_24, 1);
    spi_read_blocking(spi, SD_SPI_STUFF, &status_ex_16, 1);
    spi_read_blocking(spi, SD_SPI_STUFF, &status_ex_8, 1);
    spi_read_blocking(spi, SD_SPI_STUFF, &status_ex_0, 1);
    status_ex = (static_cast<uint32_t>(status_ex_24) << 24) | (static_cast<uint32_t>(status_ex_16) << 16) | (static_cast<uint32_t>(status_ex_8) << 8) | static_cast<uint32_t>(status_ex_0);

    return SD_SUCCESS;
}

int SD::send_acmd_r1(uint8_t acmd, uint32_t param, uint8_t &status)
{
    int res;

    if ((res = send_cmd_r1(55, 0, status)) < 0) { // CMD55
        return res;
    }
    if (status & SD_STATUS_INVALID_COMMAND) {
        return SD_ERROR_INVALID_COMMAND;
    }
    if ((status & ~SD_STATUS_IDLE) != 0x00) {
        printf("CMD55 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    send_stuff();

    if ((res = send_cmd_r1(acmd, param, status)) < 0) {
        return res;
    }

    return SD_SUCCESS;
}

int SD::send_acmd_r2(uint8_t acmd, uint32_t param, uint8_t &status, uint8_t &status_ex)
{
    int res;

    if ((res = send_cmd_r1(55, 0, status)) < 0) { // CMD55
        return res;
    }
    if (status & SD_STATUS_INVALID_COMMAND) {
        return SD_ERROR_INVALID_COMMAND;
    }
    if ((status & ~SD_STATUS_IDLE) != 0x00) {
        printf("CMD55 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    send_stuff();

    if ((res = send_cmd_r2(acmd, param, status, status_ex)) < 0) {
        return res;
    }

    return SD_SUCCESS;
}

int SD::send_cmd0(uint8_t &status)
{
    int res;

    cs_assert();

    if ((res = send_cmd_r1(0, 0, status)) < 0) { // CMD0
        goto out;
    }

    res = SD_SUCCESS;

out:
    cs_deassert();
    send_stuff();

    return res;
}

int SD::send_cmd8()
{
    constexpr uint8_t vhs = 0b0001; // 2.7V - 3.6V
    // Can be chosen arbitrarily, but apparently, some non-compliant controllers hardcode 0xaa
    constexpr uint8_t pattern = 0xaa;

    int res;

    cs_assert();

    uint32_t status_ex;
    uint8_t status;
    res = send_cmd_r7(8, (vhs << 8) | (pattern << 0), status, status_ex); // CMD8

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if (status & SD_STATUS_INVALID_COMMAND) {
        return SD_ERROR_INVALID_COMMAND; // Below SD 2.0
    }
    if (status != SD_STATUS_IDLE) {
        printf("CMD8 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }
    if (((status_ex >> 0) & 0xff) != pattern) {
        printf("CMD8 pattern mismatch\n");
        return SD_ERROR_WRONG_STATUS;
    }
    if (((status_ex >> 8) & 0xf) != vhs) {
        printf("CMD8 VHS not accepted\n");
        return SD_ERROR_WRONG_STATUS;
    }

    return SD_SUCCESS;
}

int SD::send_acmd41()
{
    int res;

    cs_assert();

    uint8_t status;
    res = send_acmd_r1(41, ver20 ? (1u << 30) : 0u, status); // ACMD41 (with HCS for SD v2.0+)

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if (status & SD_STATUS_INVALID_COMMAND) {
        return SD_ERROR_INVALID_COMMAND;
    }

    if (status == SD_STATUS_IDLE) {
        return false; // Not initialized yet
    }
    if (status == 0x00) {
        return true; // Initialized
    }

    printf("ACMD41 unexpected status: %02" PRIx8 "\n", status);
    return SD_ERROR_WRONG_STATUS;
}

int SD::read_ocr(uint32_t &ocr)
{
    int res;

    cs_assert();

    uint8_t status;
    uint32_t _ocr;
    res = send_cmd_r3(58, 0, status, _ocr); // CMD58

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if ((status & ~SD_STATUS_IDLE) != 0x00) {
        printf("CMD58 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }
    if (_ocr == 0x00000000u || _ocr == 0xffffffffu) {
        printf("CMD58 invalid OCR: %08" PRIx32 "\n", _ocr);
        return SD_ERROR_WRONG_STATUS;
    }

    ocr = _ocr;

    return SD_SUCCESS;
}

int SD::set_crc(bool crc)
{
    int res;

    cs_assert();

    uint8_t status;
    res = send_cmd_r1(59, (crc << 0), status); // CMD59

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if ((status & ~SD_STATUS_IDLE) != 0x00) {
        printf("CMD59 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    return SD_SUCCESS;
}

int SD::set_blocklen(uint32_t blocklen)
{
    int res;

    cs_assert();

    uint8_t status;
    res = send_cmd_r1(16, blocklen, status); // CMD16

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if (status != 0x00) {
        printf("CMD16 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    return SD_SUCCESS;
}

int SD::send_cmd42(uint8_t op, std::optional<std::span<const uint8_t>> pwd)
{
    int res;

    uint32_t blocklen = 1;
    if (pwd) {
        if (pwd->size() > SD_PASSWORD_MAX_SIZE) {
            return SD_ERROR_INVALID_PARAMETER;
        }
        blocklen += pwd->size() + 1;
    }
    if ((res = set_blocklen(blocklen)) < 0) {
        return res;
    }

    cs_assert();

    uint8_t status;
    res = send_cmd_r1(42, 0, status); // CMD42

    if (res < 0) {
        cs_deassert();
        send_stuff();

        return res;
    }

    if (status != 0x00) {
        cs_deassert();
        send_stuff();

        printf("CMD42 unexpected status: %02" PRIx8 "\n", status);
        return SD_ERROR_WRONG_STATUS;
    }

    send_stuff();

    uint16_t crc = 0;
    send(SD_BLOCK_TOKEN);
    send_with_crc(op, crc);
    if (pwd) {
        send_with_crc(pwd->size(), crc);
        send_with_crc(*pwd, crc);
    }
    send(crc >> 8);
    send(crc >> 0);

    uint8_t result = send(SD_SPI_STUFF) & 0x1f;
    res = wait_busy((op & SD_CMD42_ERASE) ? timeout_erase_ms : timeout_write_ms);

    cs_deassert();
    send_stuff();

    if (res < 0) {
        return res;
    }
    if (result != 0x05) {
        printf("CMD42 data error: %02" PRIx8 "\n", result);
        return SD_ERROR_WRITE_FAILED;
    }

    return SD_SUCCESS;
}

int SD::prepare_data_access(uint32_t &pos)
{
    int res;

    if (!ccs) {
        if (pos > static_cast<uint32_t>(-1) / SD_BLOCK_SIZE) {
            printf("Position out of range for standard capacity SD card\n");
            return SD_ERROR_INVALID_PARAMETER;
        }
        if ((res = set_blocklen(SD_BLOCK_SIZE)) < 0) {
            return res;
        }
        pos *= SD_BLOCK_SIZE;
    }

    return SD_SUCCESS;
}

int SD::prepare_data_erase(uint32_t &pos, uint32_t &last)
{
    int res;

    if (last < pos) {
        return SD_ERROR_INVALID_PARAMETER;
    }

    if (!ccs) {
        if (pos > static_cast<uint32_t>(-1) / SD_BLOCK_SIZE) {
            printf("Start position out of range for standard capacity SD card\n");
            return SD_ERROR_INVALID_PARAMETER;
        }
        if (last > (static_cast<uint32_t>(-1) - SD_BLOCK_SIZE + 1) / SD_BLOCK_SIZE) {
            printf("End position out of range for standard capacity SD card\n");
            return SD_ERROR_INVALID_PARAMETER;
        }
        if ((res = set_blocklen(SD_BLOCK_SIZE)) < 0) {
            return res;
        }
        pos *= SD_BLOCK_SIZE;
        last = last * SD_BLOCK_SIZE + SD_BLOCK_SIZE - 1;
    }

    return SD_SUCCESS;
}
