# Firmware architecture

TapDancer runs on a Seeed XIAO nRF52840 with the Adafruit nRF52 Arduino core, the Bluefruit BLE library and Nordic's SoftDevice S140. This document explains how the firmware is put together and why.

## Modules

| Module | Responsibility |
|---|---|
| `src/main.cpp` | `setup()` and `loop()`: buttons, LEDs, battery, config jumpers, auto-off, power, watchdog |
| `src/ble_svc.cpp` | BLE services (HID, Battery, UART, DFU, Device Info), connections, pairing prompt, sending key reports |
| `src/command.cpp` | Binary command protocol of the companion app ([PROTOCOL.md](PROTOCOL.md)): handler table, deferred tasks, multi-app sync |
| `src/settings.cpp` | Settings in RAM and in flash: defaults, load, CRC check, commit, flush |
| `lib/keyreport` | Combining the keys of all held buttons into one HID keyboard report |
| `lib/ble_reason` | Readable text for BLE status codes in the log (disconnect reasons, pairing failures) |
| `lib/levels` | Jumper ADC reading to config index, battery voltage to percent |
| `lib/proto` | Protocol definitions, frame reader/writer and the frame assembler |
| `lib/soft_timer` | Polled software timers on `millis()`, safe across wraparound |
| `lib/crc` | CRC-16/ARC (generated with pycrc) |
| `lib/debug` | Log macros with compile-time levels |

Everything in `lib/` except `debug` builds without Arduino and is unit tested on the host (see [Testing](#testing)).

## Execution model

Three FreeRTOS tasks matter:

```
SoftDevice events ──► Bluefruit BLE task ──► Bluefruit callback task ──► loop() task
                                             (connect, pairing,         (everything else)
                                              UART RX callbacks)
```

- **`loop()`** is a polled super loop. Each pass feeds the watchdog, then runs the prompts, buttons, battery, config jumpers, command parsing and deferred tasks, and then sleeps for `LOOP_SLEEP_MS` (10 ms). Nothing in it waits for long.
- **The callback task** runs Bluefruit's deferred callbacks. It only records events (counters, queue entries, the pairing request) for `loop()` to act on.
- The only data shared between tasks:
  - `g_uart_rx_queue`, a FreeRTOS queue of complete command frames.
  - `g_pairing_state`, `volatile`, written by both sides as a handshake.
  - Counters and epochs (`g_conn_change_count`, `g_uart_rx_epoch`), `volatile` and only ever compared for change.

### BLE UART receive path

Several centrals (for example a phone and a PC running the app) can be connected at once, and BLE writes can split a command anywhere.

1. `uart_rx_cb` (callback task) feeds the bytes to a per-connection frame assembler (`proto_rx`), which uses the length in the header. A complete frame is pushed, tagged with its connection handle, onto the queue.
2. `loop()` drains the queue with `ble_uart_process` and passes each frame to `cmd_handle_frame`. While a frame is handled, `ble_uart_reply_conn()` names its sender.
3. `cmd_handle_frame` looks the opcode up in a handler table. A handler reads its payload, checks the exact length and every range before it changes anything, and returns a status. The response (status plus data) is built in one buffer and sent with `cmd_send_chunked`, which splits it into MTU-sized notifications to that sender only. Pushes go to every connection that has sent a command, i.e. runs the app.

A disconnect bumps the connection's *epoch*, so a half-received frame from a previous connection with the same handle is dropped instead of being completed by the next one. A partial frame is also dropped after 1 s without data, and an oversized one is skipped by its length, so the stream resyncs after garbage.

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
                   │ settings_commit()      (setters with COMMIT, SAVE)
                   ▼
                g_saved (RAM, saved)  ──► settings_revert() restores it
                   │ settings_flush()       (power-off, reset, SAVE with FLASH)
                   ▼
                settings.bin (flash)
```

- **Why flush at power-off.** Flash writes are slow and wear the flash, and the app sends many small changes while the user edits. They are collected in RAM and written once, when the pedal powers off or restarts, or when the app asks for it explicitly. The write is deferred to the main loop and only happens while no button is held, so it never delays a key press.
- **Load checks.** On boot, the file's size, CRC and `SETTINGS_VERSION` are checked. On any mismatch only `settings.bin` is removed and defaults are used. The Bluefruit bonding keys live on the same filesystem and are kept, so hosts don't have to pair again.
- **Layout guard.** A `static_assert` on the struct size makes a layout change fail to compile until `SETTINGS_VERSION` and the expected size are updated together.

## Power

- The board holds its own power on through `PIN_POWER_EN`. Releasing it switches the pedal off (0.16 µA). On USB power the MCU keeps running, so the firmware notices that and carries on.
- The DC-DC converter is enabled and the onboard LEDs are kept off. The battery voltage divider can be switched off with `PIN_VOLT_DIV_EN`.
- The CPU sleeps whenever no task is ready: `idle.cpp` overrides the FreeRTOS idle hook to wait for the next event. Without it, FreeRTOS only sleeps for idle periods of 2+ ticks and the idle task spins through shorter ones. The hook also clears pending FPU exceptions, which would otherwise wake the CPU immediately after float math.
- Radio: fast advertising (20 ms) only for 15 s after power-on, a connect or a disconnect, then 417.5 ms. The pedal requests a peripheral latency of 4, so it skips connection events while it has nothing to send; key presses still go out at the next event.
- Measured connected to one host at +8 dBm (4 connections allowed), each step on top of the previous one:

  | Change | Current |
  |---|---|
  | Before (CPU spinning in `loop()`) | 4.5 mA |
  | `delay(1)` per loop pass | 4.16 mA |
  | Sleep in the idle hook | 1.46 mA |
  | Slow advertising after 15 s | 1.0 mA |
  | Peripheral latency 16 | 822 µA |
  | Loop pass every 10 ms | 560 µA |
  | Peripheral latency 4, for faster app sync | 680 µA |

  That is about 1750 h (about 73 days) connected on a 1200 mAh cell, up from about 270 h. Advertising with fading LEDs has not been re-measured.
- Auto-off (15 min by default, per config) blinks a warning for 6.4 s, which any button press aborts. While nothing is connected it turns off after 5 min at the latest. Below 2.9 V the pedal disconnects and powers off.
- LEDs: the battery level for 3 s after power-on (a low battery blinks its single LED, faster below 3.1 V). While nothing is connected, the battery LEDs fade in and out (hardware PWM); once connected they are off.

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
| Binary command protocol with length-prefixed frames | About a third of the bytes of the old text format, exact length and range checks, request/response matching by `seq` | Not human-readable: needs the frame logs or a decoder to debug |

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
