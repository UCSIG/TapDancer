# Command protocol

The app configures the TapDancer over the Nordic UART Service with a small binary protocol. The definitions live in [`lib/proto/proto.h`](lib/proto/proto.h) (firmware) and [`app/lib/utils/ble_command.dart`](../app/lib/utils/ble_command.dart) (app). Keep the two in sync.

## Frames

```text
 0      1      2      3      4 …
+------+------+------+------+---------------+
|  op  | seq  |  len (u16 LE)  |  payload[len] |
+------+------+------+------+---------------+
```

- **op** selects the message:
  - `0x00-0x3F` are requests from the app.
  - `0x40-0x7F` are pushes from the device.
  - `op | 0x80` is the response to a request.
- **seq** is chosen by the app (1-255) and echoed in the response. Pushes use 0.
- **len** is the payload length. Responses can span several BLE notifications, so the receiver reassembles frames by length.
- All integers are little-endian. `str` is `len:u8` followed by UTF-8 bytes, without a terminator.
- There is no checksum: the BLE link layer already protects every packet with a CRC (and a MIC when encrypted).

Every request gets exactly one response. Its payload starts with a status byte; the response data listed below follows only on `OK`.

| Status | Name | Meaning |
|---|---|---|
| `0x00` | `OK` | Done |
| `0x01` | `ERR_LEN` | Payload too short or too long |
| `0x02` | `ERR_RANGE` | A value or flag is out of range |
| `0x03` | `ERR_UNKNOWN_OP` | Opcode not supported |
| `0x04` | `ERR_FAILED` | Valid request, but the device could not do it |

The firmware is strict: a request must have exactly the documented length and only known flag bits. The app ignores trailing bytes in what it receives, so a newer firmware can append fields without breaking older apps. Incompatible changes bump `PROTO_VERSION`, which `GET_INFO` reports.

Requests are at most 64 bytes of payload. A partial frame is dropped after 1 s without data, so the receiver resyncs after garbage.

## Flags

Setters end with a `flags` byte:

| Bit | Used by | Meaning |
|---|---|---|
| `0x01` COMMIT | all `0x1X` setters, `RESET` | Also store the change as the saved state (RAM; written to flash at power off or by `SAVE` with FLASH) |
| `0x01` FLASH | `SAVE` | Also write the saved state to flash now |
| `0x01` REVERT | `GET_CFGS` | Revert to the saved state before replying |

## Requests

| Op | Name | Request payload | Response data |
|---|---|---|---|
| `0x01` | `BLINK` | – | – |
| `0x02` | `AUTO_OFF_REFRESH` | – | – |
| `0x03` | `DELETE_BONDS` | – | – |
| `0x04` | `TURN_OFF` | – | – (turns off after replying) |
| `0x05` | `SAVE` | `flags` | – |
| `0x06` | `LOAD` | – | – |
| `0x07` | `RESET` | `flags` | – (writes flash and resets after replying) |
| `0x08` | `FACTORY_RESET` | – | – (wipes settings and bonds after replying) |
| `0x09` | `START_ADV` | `timeout_s:u16` | – |
| `0x10` | `SET_CFG_IDX` | `cfg:u8 flags` | – |
| `0x11` | `SET_MAX_CONS` | `n:u8 (1-8) flags` | – |
| `0x12` | `SET_TX_POWER` | `dbm:i8 flags` | – |
| `0x13` | `SET_AUTO_OFF` | `cfg:u8 seconds:u32 flags` | – |
| `0x14` | `SET_NAME` | `cfg:u8 name:str (≤ 31 B) flags` | – |
| `0x15` | `SET_BTN_TIME` | `cfg:u8 btn:u8 double_ms:u16 long_ms:u16 flags` (≤ 60000 ms) | – |
| `0x16` | `SET_KEYS` | `cfg:u8 btn:u8 click:u8 report[7] flags` | – |
| `0x17` | `DELETE_CFG` | `cfg:u8 flags` | – |
| `0x20` | `GET_INFO` | – | `proto_ver:u8 mcu_id:str boot_ver:str soft_ver:str hard_ver:str` |
| `0x21` | `GET_CFGS` | `flags` | settings block |
| `0x22` | `GET_BONDS` | – | `count:u8`, then per bond `name:str mac:str` |
| `0x23` | `GET_CONS` | – | connection list |

Ranges: `cfg` 0-15, `btn` 0-2, `click` 0-3 (single, double, triple, long). TX power must be one of -40, -20, -16, -12, -8, -4, 0, 2-8 dBm.

`report[7]` is a HID keyboard report without its reserved byte: `modifier`, then `keycode[6]`. A consumer (media) key is stored as `[0, hi, lo, 0, 0, 0, 0xFF]`: the usage code in the first two keycodes, marked by `0xFF` in the last.

A successful setter (`0x1X`) also makes the device push `PUSH_CFGS` to the other connected apps, 300 ms after the last change.

## Pushes

| Op | Name | Payload |
|---|---|---|
| `0x40` | `PUSH_KEY_CLICK` | `btn:u8 click:u8` |
| `0x41` | `PUSH_KEY_PRESS` | `btn:u8 pressed:u8` |
| `0x42` | `PUSH_CFG_IDX` | `cfg:u8` |
| `0x43` | `PUSH_CFGS` | settings block |
| `0x44` | `PUSH_CONS` | connection list |

Pushes go to every connection that has sent a command, i.e. runs the app.

## Blocks

**Settings block** (`GET_CFGS`, `PUSH_CFGS`). Only configs in use, plus the active one, are sent. The app rebuilds the others as defaults.

```text
version:u8  cfg_cur:u8  max_cons:u8  tx_power:i8  count:u8
count × {
    idx:u8  in_use:u8  auto_off_s:u32  name:str
    3 × {                                   // buttons
        double_ms:u16  long_ms:u16
        4 × report[7]                       // single, double, triple, long
    }
}
```

**Connection list** (`GET_CONS`, `PUSH_CONS`). Each app gets its own list, so `ME` marks the receiver.

```text
count:u8
count × { conn:u8  flags:u8  addr[6]  name:str }
flags: 0x01 BONDED, 0x02 HID (receives key reports), 0x04 APP, 0x08 ME
```

## Example

Set config 3, button 1, long press to Shift+A and commit:

```text
request   16 07 0B 00  03 01 03  02 04 00 00 00 00 00  01
          op seq len   cfg btn click  report[7]         flags

response  96 07 01 00  00
          op seq len   OK
```

## Size compared to the old text protocol

| Message | Text | Binary |
|---|---|---|
| `SET_KEYS` | 33 B | 15 B |
| Response to a setter | 21 B | 5 B |
| `PUSH_KEY_CLICK` | 19 B | 6 B |
| `GET_CFGS` response, 1 config | 296 B | 120 B |
| `GET_CFGS` response, 16 configs | up to 5.8 KB | at most 2.2 KB |

## Old firmware

Firmware before this protocol spoke a text format (`S#…`, `G#…`, `P#…`). If a device doesn't answer `GET_INFO`, the app sends the old `G#INFO` text request once and reads only the firmware version from the reply, so it can offer the update.

## Debugging

The firmware logs every frame at debug level (`<- SET_KEYS seq 7, 15 B`) and adds a hex dump at trace level. Frames can also be sent over USB serial; their responses go to the connected apps.
