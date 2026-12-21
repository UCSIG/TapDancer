# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Changed

- The device list shows devices in range first, and no signal bars for devices out of range.

### Fixed

- Devices no longer flip between "out of range" and connectable with the slower advertising.

## [1.3.0] - 2026-12-21

### Added

- While nothing is connected, the battery LEDs fade in and out, and the pedal turns off after 5 minutes (or the configured auto-off time, if shorter).
- A low battery blinks its LED at power-on.
- Delete saved devices from the devices screen.
- Disconnect reasons and pairing failures are logged as readable text.

### Changed

- Saving, deleting or switching a configuration, and importing configs, write the settings to flash right away, so they survive a power cycle.
- Binary command protocol between app and firmware, replacing the text format: about a third of the bytes on air, a status code for every request, and sequence numbers. App and firmware must be updated together; the app still reads the version of old firmware to offer the update.
- Much lower power use: 680 µA instead of 4.5 mA while connected, so a charge lasts about 73 days instead of 11. The CPU now sleeps between loop passes, advertising slows down after 15 s, and the pedal skips idle connection events.

## [1.2.5] - 2026-12-13

### Fixed

- App version number (1.2.4 still reported 1.2.3).

## [1.2.4] - 2026-12-13

### Added

- Turning a device on also sends the keypress configured for that button.
- Direct mode: long press turns the device off.

### Changed

- Faster auto-connect on app startup.
- Reliable reconnection when using multiple devices.
- Config export dialog enforces the `.tdcfg` extension on desktop.
- Bootloader 0.9.4: falls back to OTA update mode if the firmware is invalid.
- Updated dependencies (incl. nordic_dfu 8.1.1); iOS 12 is now required.

### Fixed

- Two devices connecting at the same time on startup.
- Layout overflow in the device list.

## [1.2.3] - 2026-12-11

### Fixed

- Windows build.

## [1.2.2] - 2026-12-11

### Added

- Web support (Chrome).
- Config changes and connection status sync across all connected apps.
- Button config opens right after connecting.
- Auto-off time shown in the config card.
- Device list shows more connection details, incl. which device is the HID device.

### Changed

- Settings are written to flash only on power down.
- More reliable BLE scanning.
- Improved config card and last input display.

### Fixed

- Windows HID bug (universal_ble 3.4.2).

## [1.2.1] - 2026-11-25

### Added

- Initial public release.

## [1.1.0] - 2024-05-05

### Changed

- The auto-off process can be aborted if the main button is pressed while the battery indicator leds are blinking.

## [1.0.0] - 2024-04-25

### Added

- Initial release.
