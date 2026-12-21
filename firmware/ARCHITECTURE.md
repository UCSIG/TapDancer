# Firmware architecture

TapDancer runs on a Seeed XIAO nRF52840 with the Adafruit nRF52 Arduino core, the Bluefruit BLE library and Nordic's SoftDevice S140. This document explains how the firmware is put together and why.

## Modules

| Module | Responsibility |
|---|---|
| `src/main.cpp` | `setup()` and `loop()`: buttons, LEDs, battery, config jumpers, auto-off, power, watchdog |
| `src/ble_svc.cpp` | BLE services (HID, Battery, UART, DFU, Device Info), connections, pairing prompt, sending key reports |
| `src/command.cpp` | Text command protocol of the companion app (`S#…` set, `G#…` get, `P#…` push), deferred tasks, multi-app sync |
| `src/settings.cpp` | Settings in RAM and in flash: defaults, load, CRC check, commit, flush |
| `lib/keyreport` | Combining the keys of all held buttons into one HID keyboard report |
| `lib/levels` | Jumper ADC reading to config index, battery voltage to percent |
| `lib/parse` | Strict integer parsing of command arguments |
| `lib/soft_timer` | Polled software timers on `millis()`, safe across wraparound |
| `lib/crc` | CRC-16/ARC (generated with pycrc) |
| `lib/debug` | Log macros with compile-time levels |

Everything in `lib/` except `SerialCommand` and `debug` builds without Arduino and is unit tested on the host (see [Testing](#testing)).

## Execution model

Three FreeRTOS tasks matter:

```
SoftDevice events ──► Bluefruit BLE task ──► Bluefruit callback task ──► loop() task
                                             (connect, pairing,         (everything else)
                                              UART RX callbacks)
```

- **`loop()`** is a polled super loop. Each pass feeds the watchdog, then runs the prompts, buttons, battery, config jumpers, command parsing and deferred tasks. Nothing in it waits for long.
- **The callback task** runs Bluefruit's deferred callbacks. It only records events (counters, queue entries, the pairing request) for `loop()` to act on.
- The only data shared between tasks:
  - `g_uart_rx_queue`, a FreeRTOS queue of complete command lines.
  - `g_pairing_state`, `volatile`, written by both sides as a handshake.
  - Counters and epochs (`g_conn_change_count`, `g_uart_rx_epoch`), `volatile` and only ever compared for change.

### BLE UART receive path

Several centrals (for example a phone and a PC running the app) can be connected at once, and BLE writes can split a command anywhere.

1. `uart_rx_cb` (callback task) appends the bytes to a per-connection line buffer. On `\n` it pushes the line, tagged with its connection handle, onto the queue.
2. `loop()` drains the queue with `ble_uart_process`, feeding each line to the `SerialCommand` parser. While a line is processed, `ble_uart_reply_conn()` names its sender.
3. Handlers reply with `cmd_send_chunked`, which splits the reply into MTU-sized notifications to that sender only. Pushed messages (`P#…`, config sync) go to every connection that has sent a command, i.e. runs the app.

A disconnect bumps the connection's *epoch*, so a half-received line from a previous connection with the same handle is dropped instead of being completed by the next one.

### Pairing

Pairing requires a button press on the pedal (passkey with MITM protection, no display).

1. Bluefruit calls `ble_pair_passkey_cb` in the callback task. It sets `g_pairing_state = PAIRING_REQUEST` and waits.
2. `ble_pairing_process()` in `loop()` blinks the LEDs, waits until all buttons are released and then pressed, and sets `PAIRING_CONFIRMED` (or `PAIRING_TIMEOUT` after 30 s).
3. The callback returns the answer to the SoftDevice.

While the prompt runs, `loop()` skips everything else. Afterwards, buttons are ignored until released, so the confirming press is not sent as a key.

## Watchdog policy

The nRF52 watchdog is started at the end of `setup()` with a 3 s timeout and keeps running through sleep and soft resets.

- It is fed **once at the top of `loop()`**, so a hang anywhere in the loop resets the device.
- Waits that have to block are bounded and may feed it: BLE disconnect (at most 2 s), chunked replies (bounded retries per packet) and `setup()`.
- The long user prompts (pairing, auto-off warning) are non-blocking state machines and never feed it themselves.
- The bootloader is patched to feed it while erasing flash for a USB update (see [`bootloader/README.md`](bootloader/README.md)).

## Settings and flash

`struct settings` holds the BLE options and 16 user configs (2568 bytes). It is stored as raw bytes in `settings.bin` on the internal LittleFS, followed by a CRC.

There are three copies of the settings:

```
app command ──► settings (RAM, live)
                   │ settings_commit()      (S#…, "save")
                   ▼
                g_saved (RAM, saved)  ──► settings_revert() restores it
                   │ settings_flush()       (power-off, reset, S#S_FLE 1)
                   ▼
                settings.bin (flash)
```

- **Why flush at power-off.** Flash writes are slow and wear the flash, and the app sends many small changes while the user edits. They are collected in RAM and written once, when the pedal powers off or restarts, or when the app asks for it explicitly. The write is deferred to the main loop and only happens while no button is held, so it never delays a key press.
- **Load checks.** On boot, the file's size, CRC and `SETTINGS_VERSION` are checked. On any mismatch only `settings.bin` is removed and defaults are used. The Bluefruit bonding keys live on the same filesystem and are kept, so hosts don't have to pair again.
- **Layout guard.** A `static_assert` on the struct size makes a layout change fail to compile until `SETTINGS_VERSION` and the expected size are updated together.

## Power

- The board holds its own power on through `PIN_POWER_EN`. Releasing it switches the pedal off (0.16 µA). On USB power the MCU keeps running, so the firmware notices that and carries on.
- The DC-DC converter is enabled and the onboard LEDs are kept off. The battery voltage divider can be switched off with `PIN_VOLT_DIV_EN`.
- Measured: 3.2 mA connected, about 10 mA advertising with LEDs, so about 370 h connected on a 1200 mAh cell.
- Auto-off (15 min by default, per config) blinks a warning for 6.4 s, which any button press aborts. Below 2.9 V the pedal disconnects and powers off.

## Inputs

- **Buttons** use the Button2 library. Each config chooses per button between *click mode* (single, double and triple click, long press, each mapped to a key) and *direct mode* (key down on press, key up on release). A long press with no key assigned powers the pedal off.
- **Startup key.** The button that powered the pedal on is remembered, and its click is sent once a host has enabled keyboard reports (or dropped after 10 s).
- **Key reports.** The keys of all held buttons are merged by `lib/keyreport`, so holding two buttons in direct mode sends both keys. Media keys go out as separate consumer-control reports.
- **Config jumpers.** An R2R ladder gives 16 voltage levels. The ADC reading is low-pass filtered (EMA) and must hold steady for 250 ms before the config changes. The jumpers are only used while the stored config index is `CONFIG_MAGIC` (255); otherwise the config chosen in the app applies.

## Design decisions

| Decision | Why | Trade-off |
|---|---|---|
| Arduino core + Bluefruit instead of Zephyr / nRF Connect SDK | Mature HID, DFU and bonding support on the XIAO; fast to iterate | Less control over the BLE stack; some Bluefruit internals had to be reached through a subclass (`BLEHidTapDancer`) |
| Polled super loop with callbacks that only record | Simple to reason about: one task owns the state, the others hand over data | Every step in `loop()` has to stay short |
| Deferred flash writes | Speed, flash wear, no key latency | Changes not yet flushed are lost on a crash or battery pull |
| Raw struct in flash | Small, fast, trivially versioned | No migration between versions: a layout change resets the settings |
| Text command protocol | Easy to debug over USB serial and from the app | More bytes on air than a binary protocol |

## Known limitations

- Settings changes are lost if the pedal resets (watchdog, battery pulled) before they are flushed.
- A new `SETTINGS_VERSION` resets all user configs, because there is no migration code yet.
- Releasing one held key clears its modifiers even if another held key uses the same modifier.
- Only one pairing prompt runs at a time; a second request waits for the first.

## Testing

Pure logic lives in `lib/` and is tested on the host with Unity:

```sh
pio test -e native
```

The [firmware tests workflow](../.github/workflows/firmware-tests.yml) runs the tests on every push and pull request that touches the firmware, and release builds run them before building. BLE behavior, pairing and power are tested by hand on hardware.
