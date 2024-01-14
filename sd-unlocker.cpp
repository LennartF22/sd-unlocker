#include "sd.h"
#include "helpers.h"

#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <cstdio>
#include <cctype>
#include <charconv>
#include <optional>
#include <span>
#include <string_view>
#include <sys/types.h> // Include before cinttypes, see https://github.com/raspberrypi/pico-sdk/pull/1863
#include <cinttypes>

using std::getchar, std::putchar, std::printf;

#ifdef PICO_DEFAULT_LED_PIN
#define LED_PIN PICO_DEFAULT_LED_PIN
#endif

static std::array<SD, 2> sds = {{
    {spi0, 18, 19, 16, 17},
    {spi1, 14, 15, 12, 13}
}};

static int read_raw()
{
    static bool last_was_cr = false;

    while (true) {
        int c = getchar();
        if (last_was_cr && c == '\n') {
            last_was_cr = false;
            continue;
        }
        last_was_cr = (c == '\r');
        return c;
    }
}

std::string_view read_input(std::span<char> buffer)
{
    size_t pos = 0;
    while (true) {
        int c = read_raw();
        if (std::isprint(c)) {
            if (pos < buffer.size()) {
                buffer[pos++] = static_cast<char>(c);
                putchar(c);
            }
        } else if (c == '\b' || c == '\x7f') { // Backspace
            if (pos > 0) {
                --pos;
                putchar('\b');
                putchar(' ');
                putchar('\b');
            }
        } else if (c == '\r' || c == '\n' || c == EOF) {
            putchar('\r');
            putchar('\n');
            return {buffer.data(), pos};
        }
    }
}

char read_char()
{
    int c = read_raw();
    if (std::isprint(c)) {
        putchar(c);
    } else {
        c = 0;
    }
    putchar('\r');
    putchar('\n');
    return static_cast<char>(c);
}

bool read_uint32(uint32_t &value)
{
    char buffer[16];
    std::string_view input = read_input(buffer);

    uint32_t result;
    auto [ptr, ec] = std::from_chars(input.data(), input.data() + input.size(), result);
    if (ec != std::errc {} || ptr != input.data() + input.size()) {
        return false;
    }

    value = result;
    return true;
}

std::optional<std::span<uint8_t>> read_password(std::span<uint8_t, SD_PASSWORD_MAX_SIZE> buffer)
{
    printf("Enter password as [t]ext or [h]ex? ");
    char mode = read_char();

    if (mode == 't' || mode == 'T') {
        char buffer_text[SD_PASSWORD_MAX_SIZE];
        printf("Enter password as plain text: ");
        std::string_view text = read_input(buffer_text);
        if (text.empty()) {
            printf("No password entered.\n");
            return std::nullopt;
        }

        std::memcpy(buffer.data(), text.data(), text.size());
        return buffer.first(text.size());
    }

    if (mode == 'h' || mode == 'H') {
        char buffer_hex[SD_PASSWORD_MAX_SIZE * 2];
        printf("Enter password as hex string (e.g. 0123abcd): ");
        std::string_view hex = read_input(buffer_hex);
        if (hex.empty()) {
            printf("No password entered.\n");
            return std::nullopt;
        }
        if (hex.size() % 2 != 0) {
            printf("Hex string must have even length.\n");
            return std::nullopt;
        }
        std::span<uint8_t> pwd = buffer.first(hex.size() / 2);
        if (!hex_string_to_buffer(hex, pwd)) {
            printf("Invalid hex string.\n");
            return std::nullopt;
        }

        return pwd;
    }

    printf("Invalid mode selected.\n");
    return std::nullopt;
}

bool read_confirmation()
{
    printf("Are you sure? ([y]es/[n]o) ");
    char c = read_char();
    return (c == 'y' || c == 'Y');
}

void cmd_init(SD &sd)
{
    int res = sd.initialize();
    if (res < 0) {
        printf("SD card initialization failed: %d (%s)\n", res, get_error_name(res));
        return;
    }

    printf("SD card initialized successfully.\n");
}

void cmd_csd(SD &sd)
{
    uint8_t csd[SD_CSD_SIZE];
    int res = sd.read_csd(csd);
    if (res < 0) {
        printf("Failed to read CSD: %d (%s)\n", res, get_error_name(res));
        return;
    }

    printf("Raw CSD: ");
    for (uint8_t byte : csd)
        printf("%02" PRIx8, byte);
    printf("\n");

    uint8_t csd_version = get_csd_version(csd);
    const char *csd_version_str;
    decode_csd_version(csd_version, &csd_version_str);
    printf("  CSD Version: %s\n", csd_version_str);

    uint64_t capacity = get_capacity(csd);
    float capacity_value;
    const char *capacity_unit;
    bytes_to_human_readable(capacity, capacity_value, &capacity_unit);
    printf("  Capacity: %.2f %s (%" PRIu64 " bytes, %" PRIu64 " blocks)\n", capacity_value, capacity_unit, capacity, capacity / SD_BLOCK_SIZE);
}

void cmd_cid(SD &sd)
{
    uint8_t cid[SD_CID_SIZE];
    int res = sd.read_cid(cid);
    if (res < 0) {
        printf("Failed to read CID: %d (%s)\n", res, get_error_name(res));
        return;
    }

    printf("Raw CID: ");
    for (uint8_t byte : cid)
        printf("%02" PRIx8, byte);
    printf("\n");
}

void cmd_status(SD &sd)
{
    uint16_t status;
    int res = sd.get_full_status(status);
    if (res < 0) {
        printf("Failed to get status: %d (%s)\n", res, get_error_name(res));
        return;
    }

    printf("Status: %04" PRIx16 "\n", status);
}

void cmd_read(SD &sd)
{
    printf("Enter block number to read: ");
    uint32_t block;
    if (!read_uint32(block)) {
        printf("Invalid block number.\n");
        return;
    }

    uint8_t buffer[SD_BLOCK_SIZE];
    int res = sd.read_single(block, buffer);
    if (res < 0) {
        printf("Failed to read block: %d (%s)\n", res, get_error_name(res));
        return;
    }

    /*int res;
    
    res = sd.read_multi_init(block);
    if (res < 0) {
        printf("Failed to read block: %d (%s)\n", res, get_error_name(res));
        return;
    }
    res = sd.read_multi_next_dma(buffer);
    if (res < 0) {
        printf("Failed to read block: %d (%s)\n", res, get_error_name(res));
        return;
    }
    res = sd.read_multi_stop();
    if (res < 0) {
        printf("Failed to read block: %d (%s)\n", res, get_error_name(res));
        return;
    }*/

    printf("Block %" PRIu32 " data:\n", block);
    for (size_t i = 0; i < SD_BLOCK_SIZE; ++i) {
        printf("%02" PRIx8, buffer[i]);
        if ((i + 1) % 32 == 0)
            printf("\n");
        else
            printf(" ");
    }
}

void cmd_set_pwd(SD &sd)
{
    uint8_t pwd_buf[SD_PASSWORD_MAX_SIZE];
    auto pwd = read_password(pwd_buf);
    if (!pwd) {
        return;
    }

    bool printable = std::ranges::all_of(*pwd, [](uint8_t c) { return std::isprint(c) != 0; });

    printf("The following password will be used:\n");
    if (printable) {
        printf("  Plain text: \"%.*s\"\n", static_cast<int>(pwd->size()), reinterpret_cast<const char *>(pwd->data()));
    }
    printf("  Hex string: ");
    for (uint8_t byte : *pwd) {
        printf("%02" PRIx8, byte);
    }
    printf("\n");

    if (!read_confirmation()) {
        printf("Operation cancelled by user.\n");
        return;
    }

    int res = sd.set_pwd(*pwd);
    if (res < 0) {
        printf("Failed to set password on SD card: %d (%s)\n", res, get_error_name(res));
        return;
    }

    printf("Password set on SD card successfully.\n");
}

void cmd_clear_pwd(SD &sd)
{
    uint8_t pwd_buf[SD_PASSWORD_MAX_SIZE];
    auto pwd = read_password(pwd_buf);
    if (!pwd) {
        return;
    }

    int res = sd.clear_pwd(*pwd);
    if (res < 0) {
        printf("Failed to clear password on SD card: %d (%s)\n", res, get_error_name(res));
        return;
    }

    printf("Password cleared on SD card successfully.\n");
}

void cmd_erase_pwd(SD &sd)
{
    printf("This will erase the password on the SD card, but also wipe ALL other data stored on it. This action cannot be undone.\n");
    if (!read_confirmation()) {
        printf("Operation cancelled by user.\n");
        return;
    }

    int res = sd.erase_pwd();
    if (res < 0) {
        printf("Failed to erase SD card: %d (%s)\n", res, get_error_name(res));
        return;
    }

    printf("Fully erased SD card successfully.\n");
}

void cmd_lock(SD &sd)
{
    uint8_t pwd_buf[SD_PASSWORD_MAX_SIZE];
    auto pwd = read_password(pwd_buf);
    if (!pwd) {
        return;
    }

    int res = sd.lock(*pwd);
    if (res < 0) {
        printf("Failed to lock SD card: %d (%s)\n", res, get_error_name(res));
        return;
    }

    printf("SD card locked successfully.\n");
}

void cmd_unlock(SD &sd)
{
    uint8_t pwd_buf[SD_PASSWORD_MAX_SIZE];
    auto pwd = read_password(pwd_buf);
    if (!pwd) {
        return;
    }

    int res = sd.unlock(*pwd);
    if (res < 0) {
        printf("Failed to unlock SD card: %d (%s)\n", res, get_error_name(res));
        return;
    }

    printf("SD card unlocked successfully.\n");
}

struct Command {
    std::string_view name;
    const char *description;
    void (*handler)(uint8_t &slot);
};

void cmd_help(uint8_t &);

void cmd_slot(uint8_t &slot)
{
    slot = (slot + 1) % sds.size();
    printf("Slot %c is now selected.\n", 'A' + slot);
}

constexpr std::array<Command, 12> commands = {{
    {"help",           "Show this help message",                                       cmd_help},
    {"slot",           "Switch to the next SD card slot",                              cmd_slot},
    {"init",           "Initialize the SD card in the selected slot",                  [](uint8_t &s) { cmd_init(sds[s]); }},
    {"csd",            "Read and display the CSD register",                            [](uint8_t &s) { cmd_csd(sds[s]); }},
    {"cid",            "Read and display the CID register",                            [](uint8_t &s) { cmd_cid(sds[s]); }},
    {"status",         "Get and display the full status register",                     [](uint8_t &s) { cmd_status(sds[s]); }},
    {"read",           "Read and display a single block from the SD card",             [](uint8_t &s) { cmd_read(sds[s]); }},
    {"set-password",   "Set a password on the SD card",                                [](uint8_t &s) { cmd_set_pwd(sds[s]); }},
    {"clear-password", "Clear the password on the SD card",                            [](uint8_t &s) { cmd_clear_pwd(sds[s]); }},
    {"erase",          "Erase the password on the SD card (will also wipe all data!)", [](uint8_t &s) { cmd_erase_pwd(sds[s]); }},
    {"lock",           "Lock the SD card with the set password",                       [](uint8_t &s) { cmd_lock(sds[s]); }},
    {"unlock",         "Unlock the SD card with the set password",                     [](uint8_t &s) { cmd_unlock(sds[s]); }},
}};

void cmd_help(uint8_t &)
{
    printf("Supported commands:\n");
    for (const auto &c : commands) {
        printf("  %-15.*s - %s\n", static_cast<int>(c.name.size()), c.name.data(), c.description);
    }
}

[[noreturn]] void console()
{
    printf("SD unlocker console. Type \"help\" for commands.\n");

    uint8_t slot = 0;
    while (true) {
        printf("[Slot %c]> ", 'A' + slot);

        constexpr size_t cmd_len = 32;
        char cmd_buf[cmd_len];
        std::string_view cmd = read_input(cmd_buf);
        if (cmd.empty()) {
            continue;
        }

        auto it = std::ranges::find(commands, cmd, &Command::name);
        if (it != commands.end()) {
            it->handler(slot);
        } else {
            printf("Unknown command.\n");
        }
    }
}

int main()
{
    stdio_init_all();
    //stdio_set_translate_crlf(&stdio_usb, false);

#ifdef LED_PIN
    gpio_init(LED_PIN);
    gpio_set_dir(LED_PIN, GPIO_OUT);
#endif

    for (auto &sd : sds) {
        sd.setup();
    }

    while (!stdio_usb_connected()) {
        tight_loop_contents();
    }

    // Wait for host setup and drain input buffer
    sleep_ms(100);
    while (getchar_timeout_us(0) != PICO_ERROR_TIMEOUT);

#ifdef LED_PIN
    gpio_put(LED_PIN, 1);
#endif

    console();
}
