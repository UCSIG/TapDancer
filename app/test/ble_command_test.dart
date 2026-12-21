import 'dart:convert';
import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:tapdancer/models/device_settings.dart';
import 'package:tapdancer/utils/ble_command.dart';

/// A frame as the firmware builds it.
Uint8List deviceFrame(int op, int seq, void Function(ByteWriter w) payload) {
  final body = ByteWriter();
  payload(body);
  final w = ByteWriter()
    ..u8(op)
    ..u8(seq)
    ..u16(body.length)
    ..bytes(body.toBytes());
  return w.toBytes();
}

/// Writes one config entry of GET_CFGS like cmd_put_configurations().
void writeConfig(ByteWriter w, int idx, String name, {List<int>? keys}) {
  w
    ..u8(idx)
    ..u8(1)
    ..u32(600)
    ..str(name, maxConfigNameBytes);
  for (int b = 0; b < buttonNum; b++) {
    w
      ..u16(250 + b)
      ..u16(4000 + b);
    for (int c = 0; c < clickNum; c++) {
      w.bytes(keys ?? [0x02, 0x04 + c, 0, 0, 0, 0, 0]);
    }
  }
}

List<int> payloadOf(Uint8List frame) => frame.sublist(protoHeaderLen);

void main() {
  group('encode', () {
    test('SET_KEYS matches the spec example', () {
      final frame = BLECommand.setKeycodes(3, ButtonType.secondary, ClickType.long, HIDKeyboardReport(modifier: 0x02, keycodes: [0x04]), true);
      expect(frame[0], 0x16);
      expect(frame[1], isNot(0), reason: 'seq 0 is reserved for pushes');
      expect(frame.sublist(2), [0x0B, 0x00, 0x03, 0x01, 0x03, 0x02, 0x04, 0, 0, 0, 0, 0, 0x01]);
    });

    test('sequence numbers advance', () {
      final a = BLECommand.getInfo();
      final b = BLECommand.getInfo();
      expect(b[1], a[1] % 255 + 1);
    });

    test('negative TX power is a signed byte', () {
      expect(payloadOf(BLECommand.setTxPower(-40, false)), [0xD8, 0x00]);
    });

    test('auto-off time is u32 little-endian', () {
      expect(payloadOf(BLECommand.setAutoOffTime(2, 86400, true)), [0x02, 0x80, 0x51, 0x01, 0x00, 0x01]);
    });

    test('names are UTF-8 cut at a character boundary', () {
      final name = '${'a' * 30}ü'; // 30 + 2 bytes: one too many.
      final payload = payloadOf(BLECommand.setConfigName(0, name, false));
      expect(payload[1], 30);
      expect(utf8.decode(payload.sublist(2, 2 + 30)), 'a' * 30);
      expect(payload.last, 0);
    });

    test('key reports are padded to 6 keycodes', () {
      expect(HIDKeyboardReport(modifier: 1, keycodes: [4, 5]).toWire(), [1, 4, 5, 0, 0, 0, 0]);
    });
  });

  group('decode', () {
    test('configurations with a consumer key', () {
      final frame = deviceFrame(0xA1, 9, (w) {
        w
          ..u8(0) // status
          ..u8(3) // settings version
          ..u8(5) // current config
          ..u8(2)
          ..i8(-4)
          ..u8(2);
        writeConfig(w, 0, 'Gig');
        writeConfig(w, 5, 'Media', keys: [0, 0x00, 0xCD, 0, 0, 0, 0xFF]);
      });

      final response = BLECommand.decode(frame)!;
      expect(response.command, Command.cmdGetConfigurations);
      expect(response.isResponse, isTrue);
      expect(response.seq, 9);

      final settings = response.data['settings'] as DeviceSettings;
      expect(settings.version, 3);
      expect(settings.configIdx, 5);
      expect(settings.bleConfig.maxConnections, 2);
      expect(settings.bleConfig.txPower, -4);
      expect(settings.configs[0].configName, 'Gig');
      expect(settings.configs[0].buttonConfigs[2].timingLongClickMs, 4002);
      expect(settings.configs[0].buttonConfigs[0].keycodes[1].keycodes, [0x05], reason: 'empty slots are dropped');
      expect(settings.configs[5].buttonConfigs[1].keycodes[0].keycodes, [0x00, 0xCD, 0, 0, 0, 0xFF], reason: 'consumer keys keep all 6 bytes');
      expect(settings.configs[1].inUse, isFalse, reason: 'unsent slots are defaults');
    });

    test('connections', () {
      final frame = deviceFrame(0x44, 0, (w) {
        w
          ..u8(1)
          ..u8(0)
          ..u8(protoConBonded | protoConHid | protoConMe)
          ..bytes([0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45])
          ..str('iPad', 63);
      });

      final response = BLECommand.decode(frame)!;
      expect(response.command, Command.cmdPushConnections);
      expect(response.isResponse, isFalse);
      final c = (response.data['connections'] as List).single;
      expect(c.name, 'iPad');
      expect(c.mac, 'ABCDEF012345');
      expect([c.bonded, c.hid, c.app, c.me], [true, true, false, true]);
    });

    test('info', () {
      final frame = deviceFrame(0xA0, 1, (w) {
        w
          ..u8(0)
          ..u8(protoVersion)
          ..str('F00D', 255)
          ..str('0.9.2', 255)
          ..str('1.6.0.12', 255)
          ..str('1.2.0', 255);
      });
      final data = BLECommand.decode(frame)!.data;
      expect(data['PROTO_VER'], protoVersion);
      expect(data['SOFT_VER'], '1.6.0.12');
    });

    test('error status carries no data', () {
      final response = BLECommand.decode(deviceFrame(0x96, 4, (w) => w.u8(2)))!;
      expect(response.command, Command.cmdSetKeycodes);
      expect(response.status, ProtoStatus.outOfRange);
      expect(response.data, isEmpty);
    });

    test('trailing bytes are ignored, missing bytes are an error', () {
      expect(BLECommand.decode(deviceFrame(0x40, 0, (w) => w.bytes([1, 2, 3])))!.data, {'button': 1, 'value': 2});
      expect(BLECommand.decode(deviceFrame(0x40, 0, (w) => w.u8(1))), isNull);
    });
  });

  group('feed', () {
    test('reassembles a frame split over notifications', () {
      final frame = deviceFrame(0x41, 0, (w) => w.bytes([2, 1]));
      final rx = BLECommand();
      expect(rx.feed(frame.sublist(0, 3)), isEmpty);
      final responses = rx.feed(frame.sublist(3));
      expect(responses.single.data, {'button': 2, 'value': 1});
    });

    test('two frames in one notification', () {
      final a = deviceFrame(0x40, 0, (w) => w.bytes([0, 0]));
      final b = deviceFrame(0x42, 0, (w) => w.u8(7));
      final responses = BLECommand().feed(Uint8List.fromList([...a, ...b]));
      expect(responses.map((r) => r.command), [Command.cmdPushKeyclick, Command.cmdPushConfig]);
    });

    test('reads the version of old text firmware', () {
      final rx = BLECommand();
      expect(rx.feed(ascii.encode('\$G#INFO\$~MCU_ID<F00D>*~SOFT_')), isEmpty);
      final responses = rx.feed(ascii.encode('VER<1.5.6.3>*~HARD_VER<1.2.0>*\n'));
      expect(responses.single.data['SOFT_VER'], '1.5.6.3');
      expect(responses.single.data['PROTO_VER'], 0);
    });

    test('drops garbage and recovers', () {
      final rx = BLECommand();
      expect(rx.feed(Uint8List.fromList([0x01, 0x02, 0x03, 0x04])), isEmpty);
      expect(rx.feed(deviceFrame(0x42, 0, (w) => w.u8(1))).single.command, Command.cmdPushConfig);
    });
  });
}
