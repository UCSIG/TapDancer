# Bootloader

TapDancer uses the [Adafruit nRF52 Bootloader](https://github.com/adafruit/Adafruit_nRF52_Bootloader) **0.9.2** with three patches on top, released as **0.9.4**. Without them, BLE OTA updates and USB uploads to the Seeed XIAO nRF52840 are unreliable.

## Why a custom bootloader?

### 1. BLE OTA updates fail

With the stock 0.9.2 bootloader, **every** OTA firmware update over BLE (Nordic Legacy DFU) failed. The root cause is the HCI RX buffer queue in `src/sdk_config.h`:

```c
#define HCI_RX_BUF_QUEUE_SIZE  8   // stock
#define HCI_RX_BUF_QUEUE_SIZE  16  // TapDancer
```

The DFU transfer sends packets faster than the bootloader can drain a queue of 8, so packets get dropped and the update aborts. With 16 buffers, OTA updates run reliably. The fix was found via upstream [issue #306](https://github.com/adafruit/Adafruit_nRF52_Bootloader/issues/306).

Patch: [`0001-Increase-HCI_RX_BUF_QUEUE_SIZE-from-8-to-16.patch`](patches/0001-Increase-HCI_RX_BUF_QUEUE_SIZE-from-8-to-16.patch)

### 2. Recovery over BLE when the app is broken

Stock, a device without a valid app waits in USB DFU mode. TapDancer starts BLE OTA DFU instead, so a device with a broken or half-written app can be recovered from the TapDancer app without a cable. USB DFU is still available via double-tap reset or the 1200 bps touch.

Patch: [`0002-Go-to-OTA-bootloader-if-app-is-invalid.patch`](patches/0002-Go-to-OTA-bootloader-if-app-is-invalid.patch)

### 3. USB uploads fail while the firmware runs

The firmware starts the hardware watchdog, which keeps running through the soft reset into the bootloader (only a pin or power reset stops it). Serial DFU erases the app in one blocking loop, about 85 ms per 4 KB page, so erasing a ~150 KB image takes longer than a 3 s watchdog. The chip resets mid-erase, the upload fails (`WriteFile failed ... The device does not recognize the command`) and, with patch 2, the device comes back up in BLE OTA mode. The patch feeds the watchdog after each erased page.

Patch: [`0003-Feed-watchdog-during-serial-DFU-app-erase.patch`](patches/0003-Feed-watchdog-during-serial-DFU-app-erase.patch)

The changes are kept as patches instead of a vendored copy of the bootloader, so it is easy to see what differs from upstream. The development fork is [UCSIG/Adafruit_nRF52_Bootloader-fork](https://github.com/UCSIG/Adafruit_nRF52_Bootloader-fork) (tag `v0.9.4`).

## Prebuilt binaries

Located in [`bin/`](bin/). The patched build is labeled `0.9.4` (set by the build script, not an upstream tag). It is not an official Adafruit release.

| File | Use |
|---|---|
| `xiao_nrf52840_ble_bootloader-0.9.4_s140_7.3.0.hex` | Bootloader + SoftDevice S140 7.3.0, flash via SWD |
| `update-xiao_nrf52840_ble_bootloader-0.9.4_nosd.uf2` | Bootloader self-update via drag and drop (UF2) |
| `xiao_nrf52840_ble_bootloader-0.9.4_s140_7.3.0.zip` | Bootloader + SoftDevice package for serial DFU (`adafruit-nrfutil`) |

## Flashing

**Option 1: UF2 (no debugger needed)**

1. Double-tap reset on the XIAO, a USB drive appears
2. Copy `update-xiao_nrf52840_ble_bootloader-0.9.4_nosd.uf2` onto it
3. The board flashes the new bootloader and restarts
4. Check: after another double-tap, `INFO_UF2.TXT` on the drive starts with `UF2 Bootloader 0.9.4`

**Option 2: PlatformIO "Burn Bootloader" (SWD debugger)**

The target `Burn Bootloader` in PlatformIO uses [`../tools/burn_bootloader.py`](../tools/burn_bootloader.py), which points `DFUBOOTHEX` to the `.hex` file in `bin/`.

## Building from source

```bash
pip install intelhex adafruit-nrfutil
./build_bootloader.sh
```

The script clones upstream at tag `0.9.2` (with submodules) into `_work/`, applies the patches and runs `make BOARD=xiao_nrf52840_ble GIT_VERSION=0.9.4 all`. If `arm-none-eabi-gcc` is not in your `PATH`, pass the toolchain prefix, e.g. the one PlatformIO installs:

```bash
CROSS_COMPILE=~/.platformio/packages/toolchain-gccarmnoneeabi/bin/arm-none-eabi- ./build_bootloader.sh
```

On Windows, run it from Git Bash or WSL. The upstream Makefile calls `python3`, so that command must exist.

## Future upgrade to upstream 0.11.0+

TapDancer stays on 0.9.2 for now because this combination is tested. Checked against upstream 0.11.0 (May 2026) and master (Dec 2026):

| Patch | Upstream status | Needed after upgrade? |
|---|---|---|
| 0001 HCI queue 8 → 16 | Fixed in 0.10.0 ([`d28c2e0`](https://github.com/adafruit/Adafruit_nRF52_Bootloader/commit/d28c2e0), also negotiates a larger MTU for faster BLE DFU) | No |
| 0002 OTA if app is invalid | Optional build flag `DEFAULT_TO_OTA_DFU` since 0.10.0 ([`87b8354`](https://github.com/adafruit/Adafruit_nRF52_Bootloader/commit/87b8354)), but it forces OTA on *every* DFU start (`!valid_app \|\| dfu_start`), so double-tap and the 1200 bps touch would no longer give USB DFU | Yes, keep our variant |
| 0003 Feed watchdog during erase | Not fixed; the blocking loop moved to `flash_nrf5x_erase()` in `src/flash_nrf5x.c` | Yes, rebase onto that function (or upstream the fix as a PR) |

Before switching: bump `UPSTREAM_TAG` and `TAPDANCER_VERSION` in `build_bootloader.sh`, drop patch 0001, rebase 0002 and 0003, then retest BLE OTA from the TapDancer app and a PlatformIO upload while the firmware runs.

## Licenses

- Adafruit nRF52 Bootloader: MIT, see [`bin/LICENSE-Adafruit_nRF52_Bootloader`](bin/LICENSE-Adafruit_nRF52_Bootloader)
- Nordic SoftDevice S140 (contained in the merged `.hex` and `.zip`): Nordic 5-clause license, see [`bin/LICENSE-Nordic_S140_SoftDevice.txt`](bin/LICENSE-Nordic_S140_SoftDevice.txt)
