import 'dart:convert';
import 'dart:typed_data';
import 'package:logger/logger.dart';
import 'package:tapdancer/models/device_settings.dart';
import 'package:tapdancer/models/tapdancer_device.dart';
import 'package:tapdancer/utils/logger.dart';

// Binary command protocol: mirrors firmware/lib/proto/proto.h, see
// firmware/PROTOCOL.md for the payload of every opcode.
//
// Frame: | op:u8 | seq:u8 | len:u16 LE | payload[len] |
const int protoVersion = 1;
const int protoHeaderLen = 4;

/// Set in the op of a response.
const int protoResponse = 0x80;

/// Setters: also store the change as the saved state.
const int protoFlagCommit = 0x01;

/// SAVE: also write the saved state to flash.
const int protoFlagFlash = 0x01;

/// GET_CFGS: revert to the saved state before replying.
const int protoFlagRevert = 0x01;

/// Connection entry flags (GET_CONS, PUSH_CONS).
const int protoConBonded = 0x01;
const int protoConHid = 0x02;
const int protoConApp = 0x04;
const int protoConMe = 0x08;

/// The firmware stores names NUL-terminated in [maxConfigNameLen] bytes.
const int maxConfigNameBytes = maxConfigNameLen - 1;

enum Command {
  /* ---------------------------- DEVICE COMMANDS --------------------------- */
  cmdSetBlinkDevice(0x01),
  cmdSetAutoOffRefresh(0x02),
  cmdSetDeleteBond(0x03),
  cmdSetTurnOff(0x04),
  cmdSetSaveSettings(0x05),
  cmdSetLoadSettings(0x06),
  cmdSetReset(0x07),
  cmdSetFactoryReset(0x08),
  cmdSetStartAdvertising(0x09),

  /* --------------------------- SETTINGS COMMANDS -------------------------- */
  cmdSetConfigIndex(0x10),
  cmdSetMaxBleConnections(0x11),
  cmdSetTxPower(0x12),
  cmdSetAutoOffTime(0x13),
  cmdSetConfigName(0x14),
  cmdSetButtonClickTiming(0x15),
  cmdSetKeycodes(0x16),
  cmdDeleteConfig(0x17),

  /* ----------------------------- GET COMMANDS ----------------------------- */
  cmdGetInformation(0x20),
  cmdGetConfigurations(0x21),
  cmdGetBonds(0x22),
  cmdGetConnections(0x23),

  /* ---------------------------- PUSH MESSAGES ----------------------------- */
  cmdPushKeyclick(0x40),
  cmdPushKeypress(0x41),
  cmdPushConfig(0x42),
  cmdPushConfigurations(0x43),
  cmdPushConnections(0x44),

  cmdUnknown(-1);

  final int op;
  const Command(this.op);

  static Command fromOp(int op) => values.firstWhere((c) => c.op == op, orElse: () => cmdUnknown);
}

/// First payload byte of every response.
enum ProtoStatus {
  ok,
  badLength,
  outOfRange,
  unknownOp,
  failed,
  unknown;

  static ProtoStatus fromByte(int b) => b < unknown.index ? values[b] : unknown;
}

/// Little-endian frame builder.
class ByteWriter {
  final BytesBuilder _b = BytesBuilder();

  void u8(int v) => _b.addByte(v & 0xFF);
  void i8(int v) => u8(v);
  void u16(int v) => _b.add([v & 0xFF, (v >> 8) & 0xFF]);
  void u32(int v) => _b.add([v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, (v >> 24) & 0xFF]);
  void bytes(List<int> v) => _b.add(v);

  /// len:u8 + UTF-8 bytes, cut at a character boundary to fit [maxBytes].
  void str(String s, int maxBytes) {
    var encoded = utf8.encode(s);
    if (encoded.length > maxBytes) {
      final runes = s.runes.toList();
      while (encoded.length > maxBytes) {
        runes.removeLast();
        encoded = utf8.encode(String.fromCharCodes(runes));
      }
    }
    u8(encoded.length);
    bytes(encoded);
  }

  int get length => _b.length;
  Uint8List toBytes() => _b.toBytes();
}

/// Little-endian payload reader; throws [FormatException] past the end.
class ByteReader {
  final Uint8List _data;
  int _pos = 0;

  ByteReader(this._data);

  List<int> bytes(int n) {
    if (n > _data.length - _pos) throw const FormatException("payload too short");
    final out = _data.sublist(_pos, _pos + n);
    _pos += n;
    return out;
  }

  int u8() => bytes(1)[0];
  int i8() => u8().toSigned(8);
  int u16() {
    final b = bytes(2);
    return b[0] | (b[1] << 8);
  }

  int u32() {
    final b = bytes(4);
    return b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24);
  }

  String str() => utf8.decode(bytes(u8()), allowMalformed: true);
}

/// One decoded frame from the device.
class BleResponse {
  final Command command;
  final int seq;

  /// Answer to a request (as opposed to a push).
  final bool isResponse;
  final ProtoStatus status;
  final Map<String, dynamic> data;

  const BleResponse({required this.command, required this.seq, required this.isResponse, required this.status, this.data = const {}});

  @override
  String toString() => "${command.name}${isResponse ? ' rsp' : ''} seq $seq ${status.name} $data";
}

class BLECommand {
  static final Logger _logger = Log.instance;

  static int _seq = 0;

  /// 1-255; 0 is reserved for pushes.
  static int _nextSeq() => _seq = _seq % 255 + 1;

  static Uint8List _frame(Command command, [void Function(ByteWriter w)? payload]) {
    final body = ByteWriter();
    payload?.call(body);
    final w = ByteWriter()
      ..u8(command.op)
      ..u8(_nextSeq())
      ..u16(body.length)
      ..bytes(body.toBytes());
    return w.toBytes();
  }

  static int _commit(bool commit) => commit ? protoFlagCommit : 0;

  static int _configIdx(int idx) => idx.clamp(0, configNum - 1);

  /// "SET_KEYS seq 7: 16 07 0B 00 ..." for logs.
  static String describe(Uint8List frame) {
    final name = frame.isEmpty ? "?" : Command.fromOp(frame[0] & ~protoResponse).name;
    final seq = frame.length > 1 ? frame[1] : 0;
    final hex = frame.map((b) => b.toRadixString(16).padLeft(2, '0').toUpperCase()).join(' ');
    return "$name seq $seq: $hex";
  }

  // ----------------------------- SEND COMMANDS ---------------------------- //
  static Uint8List setBlinkDevice() {
    _logger.d("Sending: blink");
    return _frame(Command.cmdSetBlinkDevice);
  }

  static Uint8List setAutoOffRefresh() {
    _logger.t("Sending: auto-off refresh");
    return _frame(Command.cmdSetAutoOffRefresh);
  }

  static Uint8List setDeleteBond() {
    _logger.d("Sending: delete bonds");
    return _frame(Command.cmdSetDeleteBond);
  }

  static Uint8List setTurnOff() {
    _logger.d("Sending: turn off");
    return _frame(Command.cmdSetTurnOff);
  }

  /// [toFlash] also writes the settings to flash (otherwise done at power off).
  static Uint8List setSaveSettings({bool toFlash = false}) {
    _logger.d("Sending: save settings - to flash: $toFlash");
    return _frame(Command.cmdSetSaveSettings, (w) => w.u8(toFlash ? protoFlagFlash : 0));
  }

  static Uint8List setLoadSettings() {
    _logger.d("Sending: load settings");
    return _frame(Command.cmdSetLoadSettings);
  }

  /// [saveToFlash] keeps the unsaved changes; the saved state is always written to flash.
  static Uint8List setReset(bool saveToFlash) {
    _logger.d("Sending: reset - save: $saveToFlash");
    return _frame(Command.cmdSetReset, (w) => w.u8(_commit(saveToFlash)));
  }

  static Uint8List setFactoryReset() {
    _logger.d("Sending: factory reset");
    return _frame(Command.cmdSetFactoryReset);
  }

  static Uint8List setStartAdvertising(int timeoutS) {
    _logger.d("Sending: start advertising - timeout: ${timeoutS}s");
    return _frame(Command.cmdSetStartAdvertising, (w) => w.u16(timeoutS.clamp(0, 0xFFFF)));
  }

  static Uint8List setConfigIndex(int index, bool saveToFlash) {
    _logger.d("Sending: config index $index - save: $saveToFlash");
    return _frame(Command.cmdSetConfigIndex, (w) {
      w.u8(_configIdx(index));
      w.u8(_commit(saveToFlash));
    });
  }

  static Uint8List setMaxBleConnections(int maxConnections, bool saveToFlash) {
    maxConnections = maxConnections.clamp(1, 8);
    _logger.d("Sending: max connections $maxConnections - save: $saveToFlash");
    return _frame(Command.cmdSetMaxBleConnections, (w) {
      w.u8(maxConnections);
      w.u8(_commit(saveToFlash));
    });
  }

  /// Supported BLE TX power levels (dBm) on the nRF52840. Keep in sync with
  /// is_tx_power_valid() in the firmware; the device rejects other values.
  static const List<int> supportedTxPowers = [-40, -20, -16, -12, -8, -4, 0, 2, 3, 4, 5, 6, 7, 8];

  static Uint8List setTxPower(int txPower, bool saveToFlash) {
    // Snap to the nearest supported level so the device doesn't reject the value.
    if (!supportedTxPowers.contains(txPower)) {
      txPower = supportedTxPowers.reduce((a, b) => (txPower - a).abs() < (txPower - b).abs() ? a : b);
    }
    _logger.d("Sending: tx power $txPower dBm - save: $saveToFlash");
    return _frame(Command.cmdSetTxPower, (w) {
      w.i8(txPower);
      w.u8(_commit(saveToFlash));
    });
  }

  static Uint8List setAutoOffTime(int configIdx, int seconds, bool saveToFlash) {
    _logger.d("Sending: auto-off [$configIdx] ${seconds}s - save: $saveToFlash");
    return _frame(Command.cmdSetAutoOffTime, (w) {
      w.u8(_configIdx(configIdx));
      w.u32(seconds);
      w.u8(_commit(saveToFlash));
    });
  }

  static Uint8List setConfigName(int configIdx, String name, bool saveToFlash) {
    _logger.d("Sending: name [$configIdx] '$name' - save: $saveToFlash");
    return _frame(Command.cmdSetConfigName, (w) {
      w.u8(_configIdx(configIdx));
      w.str(name, maxConfigNameBytes);
      w.u8(_commit(saveToFlash));
    });
  }

  static Uint8List setButtonClickTiming(
    int configIdx,
    ButtonType buttonType,
    int doubleClickMs,
    int longClickMs,
    bool saveToFlash,
  ) {
    _logger.d("Sending: click timing [$configIdx] $buttonType - double: $doubleClickMs ms - long: $longClickMs ms - save: $saveToFlash");
    return _frame(Command.cmdSetButtonClickTiming, (w) {
      w.u8(_configIdx(configIdx));
      w.u8(buttonType.index);
      w.u16(doubleClickMs.clamp(0, 0xFFFF));
      w.u16(longClickMs.clamp(0, 0xFFFF));
      w.u8(_commit(saveToFlash));
    });
  }

  static Uint8List setKeycodes(
    int configIdx,
    ButtonType buttonType,
    ClickType clickType,
    HIDKeyboardReport report,
    bool saveToFlash,
  ) {
    _logger.d("Sending: keys [$configIdx] $buttonType $clickType - $report - save: $saveToFlash");
    return _frame(Command.cmdSetKeycodes, (w) {
      w.u8(_configIdx(configIdx));
      w.u8(buttonType.index);
      w.u8(clickType.index);
      w.bytes(report.toWire());
      w.u8(_commit(saveToFlash));
    });
  }

  static Uint8List deleteConfig(int configIdx, bool saveToFlash) {
    _logger.d("Sending: delete config [$configIdx] - save: $saveToFlash");
    return _frame(Command.cmdDeleteConfig, (w) {
      w.u8(_configIdx(configIdx));
      w.u8(_commit(saveToFlash));
    });
  }

  static Uint8List getInfo() {
    _logger.d("Sending: get info");
    return _frame(Command.cmdGetInformation);
  }

  static Uint8List getConfigurations(bool loadSettingsFromFlash) {
    _logger.d("Sending: get configurations - revert: $loadSettingsFromFlash");
    return _frame(Command.cmdGetConfigurations, (w) => w.u8(loadSettingsFromFlash ? protoFlagRevert : 0));
  }

  static Uint8List getBonds() {
    _logger.d("Sending: get bonds");
    return _frame(Command.cmdGetBonds);
  }

  static Uint8List getConnections() {
    _logger.d("Sending: get connections");
    return _frame(Command.cmdGetConnections);
  }

  /// Info request of the old text protocol, to read the version of a device
  /// that still runs it, so it can be updated. The leading newline ends any
  /// binary bytes the old parser buffered.
  static Uint8List legacyGetInfo() => ascii.encode("\nG#INFO\n");

  // ---------------------------- RECEIVE FRAMES ---------------------------- //
  // Per instance: use one BLECommand per device so chunked frames don't mix.
  final List<int> _rx = [];
  DateTime _lastRx = DateTime.fromMillisecondsSinceEpoch(0);

  /// A partial frame is dropped after this much silence.
  static const Duration _rxTimeout = Duration(seconds: 2);
  static const int _maxFrameLen = 8192;

  /// Feed one notification; returns the frames it completed.
  List<BleResponse> feed(Uint8List data) {
    final now = DateTime.now();
    if (_rx.isNotEmpty && now.difference(_lastRx) > _rxTimeout) {
      _logger.w("Dropping ${_rx.length} B of an incomplete frame.");
      _rx.clear();
    }
    _lastRx = now;
    _rx.addAll(data);

    final responses = <BleResponse>[];
    while (_rx.length >= protoHeaderLen) {
      // The device only sends pushes and responses.
      if (_rx[0] < Command.cmdPushKeyclick.op) {
        final legacy = _parseLegacyInfo(_rx);
        if (legacy != null) responses.add(legacy);
        if (legacy != null || _rx.contains(0x0A)) {
          _rx.clear();
        } else if (_rx[0] != 0x24) {
          _logger.w("Dropping invalid data: ${describe(Uint8List.fromList(_rx))}");
          _rx.clear();
        }
        break;
      }

      final total = protoHeaderLen + (_rx[2] | (_rx[3] << 8));
      if (total > _maxFrameLen) {
        _logger.w("Dropping oversized frame of $total B.");
        _rx.clear();
        break;
      }
      if (_rx.length < total) break;

      final frame = Uint8List.fromList(_rx.sublist(0, total));
      _rx.removeRange(0, total);
      final response = decode(frame);
      if (response != null) responses.add(response);
    }
    return responses;
  }

  /// Decode one complete frame; null if it is malformed.
  static BleResponse? decode(Uint8List frame) {
    final op = frame[0];
    final seq = frame[1];
    final isResponse = (op & protoResponse) != 0;
    final command = Command.fromOp(op & ~protoResponse);
    final r = ByteReader(frame.sublist(protoHeaderLen));

    try {
      final status = isResponse ? ProtoStatus.fromByte(r.u8()) : ProtoStatus.ok;
      if (status != ProtoStatus.ok) {
        return BleResponse(command: command, seq: seq, isResponse: isResponse, status: status);
      }
      return BleResponse(command: command, seq: seq, isResponse: isResponse, status: status, data: _decodePayload(command, r));
    } on FormatException catch (e) {
      _logger.e("Malformed ${describe(frame)}: ${e.message}");
      return null;
    }
  }

  /// Unknown trailing bytes are ignored, so newer firmware can append fields.
  static Map<String, dynamic> _decodePayload(Command command, ByteReader r) {
    switch (command) {
      case Command.cmdGetInformation:
        return {
          'PROTO_VER': r.u8(),
          'MCU_ID': r.str(),
          'BOOT_VER': r.str(),
          'SOFT_VER': r.str(),
          'HARD_VER': r.str(),
        };
      case Command.cmdGetConfigurations:
      case Command.cmdPushConfigurations:
        return {'settings': decodeSettings(r)};
      case Command.cmdGetConnections:
      case Command.cmdPushConnections:
        return {'connections': decodeConnections(r)};
      case Command.cmdGetBonds:
        final count = r.u8();
        return {
          'bonds': [
            for (int i = 0; i < count; i++) {'name': r.str(), 'mac': r.str()}
          ]
        };
      case Command.cmdPushKeyclick:
      case Command.cmdPushKeypress:
        return {'button': r.u8(), 'value': r.u8()};
      case Command.cmdPushConfig:
        return {'config': r.u8()};
      default:
        return {};
    }
  }

  static DeviceSettings decodeSettings(ByteReader r) {
    final version = r.u8();
    final configIdx = r.u8();
    final maxConnections = r.u8();
    final txPower = r.i8();
    final count = r.u8();

    // One distinct instance per slot: unused slots are not sent, and must not
    // share a single mutable default.
    final configs = List<UserConfig>.generate(configNum, (_) => defaultUserConfig(), growable: false);
    for (int i = 0; i < count; i++) {
      final idx = r.u8();
      final inUse = r.u8() != 0;
      final timeAutoOffS = r.u32();
      final name = r.str();
      final buttons = List<ButtonConfig>.generate(buttonNum, (_) {
        final doubleClickMs = r.u16();
        final longClickMs = r.u16();
        final reports = List<HIDKeyboardReport>.generate(clickNum, (_) => HIDKeyboardReport.fromWire(r.bytes(7)));
        return ButtonConfig(keycodes: reports, timingDoubleClickMs: doubleClickMs, timingLongClickMs: longClickMs);
      });
      if (idx < configNum) {
        configs[idx] = UserConfig(timeAutoOffS: timeAutoOffS, configName: name, buttonConfigs: buttons, inUse: inUse);
      }
    }

    return DeviceSettings(
      timestamp: DateTime.now().millisecondsSinceEpoch,
      version: version,
      configIdx: configIdx,
      bleConfig: BLEConfig(maxConnections: maxConnections, txPower: txPower),
      configs: configs,
    );
  }

  static List<DeviceConnection> decodeConnections(ByteReader r) {
    final count = r.u8();
    return [
      for (int i = 0; i < count; i++) _decodeConnection(r),
    ];
  }

  static DeviceConnection _decodeConnection(ByteReader r) {
    r.u8(); // Connection handle.
    final flags = r.u8();
    final mac = r.bytes(6).map((b) => b.toRadixString(16).padLeft(2, '0').toUpperCase()).join();
    final name = r.str();
    return DeviceConnection(
      name: name,
      mac: mac,
      bonded: flags & protoConBonded != 0,
      hid: flags & protoConHid != 0,
      app: flags & protoConApp != 0,
      me: flags & protoConMe != 0,
    );
  }

  /// Reads `$G#INFO$...~SOFT_VER<x>*...\n` of the old text protocol, once complete.
  static BleResponse? _parseLegacyInfo(List<int> data) {
    if (data.isEmpty || data[0] != 0x24 || !data.contains(0x0A)) return null;
    final text = latin1.decode(data, allowInvalid: true);
    if (!text.startsWith("\$G#INFO\$")) return null;
    final values = {for (final m in RegExp(r"~(\w+)<([^>]*)>").allMatches(text)) m.group(1)!: m.group(2)!};
    if (!values.containsKey('SOFT_VER')) return null;
    return BleResponse(
      command: Command.cmdGetInformation,
      seq: 0,
      isResponse: true,
      status: ProtoStatus.ok,
      data: {'PROTO_VER': 0, ...values},
    );
  }
}
