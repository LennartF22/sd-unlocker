# SD Unlocker

A Raspberry Pi Pico (RP2040) / Pico 2 (RP2350) firmware for locking, unlocking, force-erasing and inspecting SD cards using the SD SPI `CMD42` command.

I originally created this firmware in 2023 when working on Pioneer AVH/AVIC head units that use `CMD42` for their internal firmware SD card (see [my other repository](https://github.com/LennartF22/pioneer-firmware)).

## Features

- **USB serial console:** Interactive CLI over USB CDC.
- **SD card password management (`CMD42`):**
  - Set, clear, lock and unlock passwords.
  - Force-erase locked cards when the password is lost (removes the password, but also wipes all data).
- **Card inspection & diagnostics:**
  - Read the **CSD** and **CID** registers.
  - Read and dump individual 512-byte blocks.
- **Dual SD card slots:** Supports two independent SPI SD card slots (**Slot A** on `spi0`, **Slot B** on `spi1`), switchable at runtime.

## Supported & Unsupported

### Supported

- **SD cards** operating in 3.3 V SPI mode (including microSD cards):
  - SD v1.x (SDSC)
  - SD v2.0+ (SDSC, SDHC, SDXC)
- **Passwords:** Plain-text or arbitrary binary (entered as hex) up to 16 characters/bytes.
- **Boards:** Raspberry Pi Pico (RP2040) and Raspberry Pi Pico 2 (RP2350).

### Not Supported / Limitations

- **SDUC cards:** Not supported, as SDUC cards drop the SPI interface and require SDIO (SD bus mode) instead.
- **MMC cards:** Not supported, as they do not support `CMD42` anyways.
- **Recovering data without the password:** SD card password protection cannot be bypassed in general. If the password is forgotten, `erase` (force erase) is the only way to make the card usable again, but it **permanently erases all data**.
- **Cards without `CMD42` support:** Password locking is optional in the SD specification. Some SD cards do not implement `CMD42` and will reject these commands.
- **Block writing / filesystem access:** For now, the CLI only exposes basic card inspection, single-block reading and `CMD42` operations. It would be straightforward to add features for copying the contents of one SD card to another one, for example, if the need for it arises in the future.

## Wiring

Since SD cards are **3.3 V** devices, power them from the Pico's **3V3(OUT)** pin (physical pin 36), never from 5 V directly.

> **Recommendation:** Use a passive 3.3 V SD/microSD breakout board. Modules with onboard level shifters can cause issues during card initialization, if they do not have a pull-up on the `DO` pin, although the firmware should be able to cope with this. With passive breakout boards, the `DO` lines is pulled up automatically via an internal pull-up, and initialization should succeed on the first try.

### Slot A (`spi0`, default)

| Pico Pin | GPIO | Pico Description | SD Card Pin (SPI Mode) |
| -------- | ---- | ---------------- | ---------------------- |
| 21       | GP16 | MISO             | DO (DAT0)              |
| 22       | GP17 | CSn              | CS (CD/DAT3)           |
| 24       | GP18 | SCK              | SCLK (CLK)             |
| 25       | GP19 | MOSI             | DI (CMD)               |
| 36       | -    | 3V3(OUT)         | VDD                    |
| 38/23    | -    | GND              | VSS                    |

### Slot B (`spi1`)

| Pico Pin | GPIO | Pico Description | SD Card Pin (SPI Mode) |
| -------- | ---- | ---------------- | ---------------------- |
| 16       | GP12 | MISO             | DO (DAT0)              |
| 17       | GP13 | CSn              | CS (CD/DAT3)           |
| 19       | GP14 | SCK              | SCLK (CLK)             |
| 20       | GP15 | MOSI             | DI (CMD)               |
| 36       | -    | 3V3(OUT)         | VDD                    |
| 38/18    | -    | GND              | VSS                    |

## Flashing & Building

### Flash (Prebuilt Firmware)

1. Download the `.uf2` file for your board (`sd-unlocker-pico.uf2` or `sd-unlocker-pico2.uf2`) from the GitHub **Releases** page (or build it yourself below).
2. Hold the **BOOTSEL** button on the Raspberry Pi Pico while connecting it to your computer via USB.
3. Copy the `.uf2` file onto the Pico's emulated mass storage drive.
4. The Pico will reboot automatically and is ready for use.

### Building from Source

#### Prerequisites

- CMake
- ARM GNU Toolchain (`gcc-arm-none-eabi`, `libnewlib-arm-none-eabi`, `libstdc++-arm-none-eabi-newlib`)
- [Raspberry Pi Pico SDK](https://github.com/raspberrypi/pico-sdk) (v2.0.0+)

#### Build

For **Raspberry Pi Pico** (default):

```bash
export PICO_SDK_PATH=/path/to/pico-sdk
cmake -S . -B build
cmake --build build --parallel
```

For **Raspberry Pi Pico 2**:

```bash
export PICO_SDK_PATH=/path/to/pico-sdk
cmake -S . -B build -DPICO_BOARD=pico2
cmake --build build --parallel
```

This produces `build/sd-unlocker.uf2`.

## Usage

1. Connect to the Pico's USB serial port using any serial terminal (baud rate does not matter for USB CDC):
   ```bash
   # Examples on Linux:
   picocom /dev/ttyACM0
   minicom /dev/ttyACM0
   screen /dev/ttyACM0
   ```
2. Once the USB serial terminal connects, the Pico's onboard LED turns on and the console prompt appears:
   ```text
   SD unlocker console. Type "help" for commands.
   [Slot A]> 
   ```
3. Run `init` after inserting (or re-inserting) an SD card, or to recover after an error.

### Commands

| Command          | Description |
| ---------------- | ----------- |
| `help`           | Show the list of supported commands |
| `slot`           | Switch to the next SD card slot |
| `init`           | Initialize the SD card in the selected slot |
| `csd`            | Read and display the CSD register |
| `cid`            | Read and display the CID register |
| `status`         | Get and display the full status register |
| `read`           | Read and display a single block from the SD card |
| `set-password`   | Set a password on the SD card |
| `clear-password` | Clear the password on the SD card |
| `erase`          | Erase the password on the SD card (will also wipe all data!) |
| `lock`           | Lock the SD card with the set password |
| `unlock`         | Unlock the SD card with the set password |

### Example Session

```text
SD unlocker console. Type "help" for commands.
[Slot A]> init
SD card version 2.0 or higher detected
SD card starting ...
SD card started
SD card is SDHC or SDXC
SD card initialized successfully.
[Slot A]> csd
Raw CSD: 400e0032db790000edc87f800a4040e5
  CSD Version: 2.0 (SDHC/SDXC)
  Capacity: 29.72 GiB (31914983424 bytes, 62333952 blocks)
[Slot A]> cid
Raw CID: 03534453483332478000000000017a7f
[Slot A]> status
Status: 0001
[Slot A]> unlock
Enter password as [t]ext or [h]ex? t
Enter password as plain text: hello123
SD card unlocked successfully.
[Slot A]> status
Status: 0000
[Slot A]> clear-password
Enter password as [t]ext or [h]ex? t
Enter password as plain text: hello123
Password cleared on SD card successfully.
[Slot A]> set-password
Enter password as [t]ext or [h]ex? t
Enter password as plain text: 1234
The following password will be used:
  Plain text: "1234"
  Hex string: 31323334
Are you sure? ([y]es/[n]o) y
Password set on SD card successfully.
[Slot A]> lock
Enter password as [t]ext or [h]ex? t
Enter password as plain text: 1234
SD card locked successfully.
[Slot A]> status
Status: 0001
```

> **Note:** Status bit `0x0001` indicates the card is currently locked, while `0x0002` indicates a `CMD42` failure.
