import 'dart:async';
import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/legacy.dart';
import 'package:universal_ble/universal_ble.dart';
import 'package:logger/logger.dart';
import 'package:tapdancer/models/device_settings.dart';
import 'package:tapdancer/models/tapdancer_device.dart';
import 'package:tapdancer/utils/backup_manager.dart';
import 'package:tapdancer/utils/ble_command.dart';
import 'package:tapdancer/utils/logger.dart';
import 'package:tapdancer/utils/preferences.dart';
import 'package:tapdancer/utils/utils.dart';

enum ConnectErrors {
  success,
  scanTimeout,
  serviceNotFound,
  connectionFailed,
  alreadyConnected,
  inProgress,
  deviceNotFound,
}

enum SendCommandErrors {
  success,
  deviceNotFound,
  deviceNotConnected,
  failedToWrite,
  retryFailed,
}

/* -------------------------------- SETTINGS -------------------------------- */
/// The maximum age of a ble scan result until it is no longer regarded as valid in ms.
const bleScanResultMaxAgeMs = 10000;

/// The maximum time to wait for a ble device to be scanned in ms.
const bleScanWaitTimeoutMs = 10000;

/// The name filter for the ble scan.
const bleScanNameFilter = "TapDancer ";

/// Advertised name of a device sitting in the Adafruit nRF52 bootloader.
const dfuAdvertisedNamePrefix = "AdaDFU";

/// How often to send a command to reset the auto off timer.
const periodicAutoOffTimerMs = 10000;

/// How often to read the live RSSI of connected devices.
const periodicRssiReadMs = 1500;

// ── State ─────────────────────────────────────────────────────────────────────

class BLEState {
  /// All known devices (saved + nearby), in stable insertion order.
  final List<TapDancerDevice> devices;

  /// Empty or the id of a connected device.
  final String selectedDeviceId;

  /// Latest Bluetooth adapter/permission state.
  final AvailabilityState availability;

  const BLEState({
    this.devices = const [],
    this.selectedDeviceId = '',
    this.availability = AvailabilityState.unknown,
  });

  /// Adapter is on and we're authorized — scanning/connecting is possible.
  bool get bleReady => availability == AvailabilityState.poweredOn;

  /// Bluetooth permission denied.
  bool get blePermissionDenied => availability == AvailabilityState.unauthorized;

  /// Bluetooth is supported & authorized but turned off.
  bool get bleOff => availability == AvailabilityState.poweredOff;

  /// This device has no Bluetooth LE support at all.
  bool get bleUnsupported => availability == AvailabilityState.unsupported;

  List<TapDancerDevice> get connectedDevices => devices.where((d) => d.connected).toList();
  int get connectionCount => connectedDevices.length;
  int get shouldConnectionCount => devices.where((d) => d.autoConnect).length;

  /// True while any device is mid connect+setup.
  bool get setupOngoing => devices.any((d) => d.setupOngoing);

  /// Case-insensitive lookup by id.
  TapDancerDevice? deviceById(String id) {
    final n = id.toLowerCase();
    for (final d in devices) {
      if (d.id.toLowerCase() == n) return d;
    }
    return null;
  }

  TapDancerDevice? get selectedDevice => deviceById(selectedDeviceId);
}

// ── Notifier ────────────────────────────────────────────────────────────────

class BLENotifier extends StateNotifier<BLEState> {
  final Logger _logger = Log.instance;

  // Send/receive commands.
  /// Response parser per device (lowercased id): each keeps its own chunk buffer.
  final Map<String, BLECommand> _parsers = {};

  /// All devices keyed by lowercased id; snapshotted into [BLEState] by [_emit].
  final Map<String, TapDancerDevice> _devices = {};

  String _selectedDeviceId = '';
  AvailabilityState _availability = AvailabilityState.unknown;
  Timer? _autoOffTimer;
  Timer? _rssiTimer;
  Timer? _scanRenewTimer;

  // Ble service and characteristic ids.
  static const String _uartService = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
  static const String _uartRxNotifyChar = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";
  static const String _uartTxWriteChar = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";

  // Standard Battery Service: one 0-100 byte, pushed via notifications.
  static const String _batteryService = "0000180f-0000-1000-8000-00805f9b34fb";
  static const String _batteryLevelChar = "00002a19-0000-1000-8000-00805f9b34fb";

  // Ble settings.
  static const int _bleMtu = 517;
  static const int _sendRetries = 3;
  static const int _sendDelayMs = 50;
  static const Duration _legacyProbeDelay = Duration(seconds: 3);

  /// Max wait for the disconnect confirmation (Windows may never send it).
  static const Duration _disconnectTimeout = Duration(seconds: 4);

  /// Max wait for service discovery (slow on some Android phones).
  static const Duration _discoverTimeout = Duration(seconds: 15);

  /// True while [connectAllDevices] runs, so startup and availability changes
  /// don't start overlapping passes.
  bool _autoConnectRunning = false;

  /// Serializes connection attempts (see connectDevice).
  Future<void> _connectQueue = Future.value();
  final Set<String> _connectQueued = {};

  /// How long startup waits for sightings to order devices by distance.
  static const Duration _autoConnectScanWindow = Duration(seconds: 3);

  /// After the first sighting, how long to wait for others before connecting.
  static const Duration _autoConnectSettleWindow = Duration(milliseconds: 300);

  /// Whether the current scan already logged its first result (diagnostics).
  bool _loggedFirstScanResult = false;

  /// When the running scan was started, to renew it before Android stops
  /// delivering its results (~30 min).
  DateTime? _scanStartedAt;
  static const Duration _scanMaxAge = Duration(minutes: 20);
  static const Duration _scanRenewInterval = Duration(minutes: 5);

  /// Backoff for scan-driven reconnects after failed attempts.
  static const Duration _reconnectBackoffBase = Duration(seconds: 2);
  static const Duration _reconnectBackoffMax = Duration(seconds: 60);

  /// Reconnect backoff state per device.
  final Map<String, ({int failures, DateTime nextAttempt})> _reconnectBackoff = {};

  /* ------------------------------ CONSTRUCTOR ----------------------------- */
  BLENotifier({required List<TapDancerDevice> devices}) : super(const BLEState()) {
    for (final d in devices) {
      d.resetTransient();
      _devices[d.id.toLowerCase()] = d;
    }
    _initBle();
    _emit();
  }

  @override
  void dispose() {
    _autoOffTimer?.cancel();
    _rssiTimer?.cancel();
    _scanRenewTimer?.cancel();
    super.dispose();
  }

  TapDancerDevice? _deviceById(String id) => _devices[id.toLowerCase()];

  String _dbg(TapDancerDevice d) => "${d.name} (${d.id})";

  /// Publishes the device map as a new [BLEState].
  void _emit() {
    _ensureValidSelection();
    state = BLEState(
      devices: List.of(_devices.values),
      selectedDeviceId: _selectedDeviceId,
      availability: _availability,
    );
  }

  /// Keeps [_selectedDeviceId] empty or pointing at a connected device.
  void _ensureValidSelection() {
    final sel = _deviceById(_selectedDeviceId);
    if (sel != null && sel.connected) return;
    TapDancerDevice? firstConnected;
    for (final d in _devices.values) {
      if (d.connected) {
        firstConnected = d;
        break;
      }
    }
    _selectedDeviceId = firstConnected?.id ?? '';
  }

  /* ----------------------------- BLE LIFECYCLE ---------------------------- */
  void _initBle() {
    UniversalBle.queueType = QueueType.global;
    UniversalBle.timeout = const Duration(seconds: 3);

    UniversalBle.onAvailabilityChange = _onAvailabilityChange;
    UniversalBle.onQueueUpdate = (id, remaining) => _logger.t("Queue: $id - $remaining");
    UniversalBle.onScanResult = _onScanResult;
    UniversalBle.onConnectionChange = _onConnectionChange;
    UniversalBle.onValueChange = _onValueChange;

    // Periodically refresh the auto-off timer on every connected device.
    _autoOffTimer = Timer.periodic(
      const Duration(milliseconds: periodicAutoOffTimerMs),
      (_) => _refreshAutoOff(),
    );

    // Periodically read the live RSSI of every connected device.
    _rssiTimer = Timer.periodic(
      const Duration(milliseconds: periodicRssiReadMs),
      (_) => _refreshRssi(),
    );

    // _startScan only restarts a scan once it is older than [_scanMaxAge].
    _scanRenewTimer = Timer.periodic(_scanRenewInterval, (_) {
      if (_availability == AvailabilityState.poweredOn && !_autoConnectRunning) _startScan();
    });
  }

  /// Resumes auto-connect when BLE powers back on.
  void _onAvailabilityChange(AvailabilityState s) {
    _logger.d("BLE availability: ${s.name}");
    final wasReady = _availability == AvailabilityState.poweredOn;
    _availability = s;
    _emit();
    if (s == AvailabilityState.poweredOn && !wasReady) {
      connectAllDevices();
    }
  }

  /// Requests permissions and starts auto-connect if BLE is on.
  Future<void> startConnection() async {
    if (!await _ensurePermissions()) return;

    _availability = await UniversalBle.getBluetoothAvailabilityState();
    _emit();

    if (_availability == AvailabilityState.poweredOff) {
      // Prompts on Android; elsewhere we resume via onAvailabilityChange.
      await UniversalBle.enableBluetooth(timeout: const Duration(minutes: 30));
      return;
    }
    if (_availability != AvailabilityState.poweredOn) return;

    await connectAllDevices();
  }

  /// Asks the OS to enable Bluetooth (Android only; no-op elsewhere).
  Future<void> enableBluetooth() async {
    try {
      await UniversalBle.enableBluetooth();
    } catch (e) {
      _logger.e("enableBluetooth failed: $e");
    }
  }

  Future<bool> _ensurePermissions() async {
    try {
      await UniversalBle.requestPermissions();
      return true;
    } catch (e) {
      _logger.e("BLE permissions denied: $e");
      _availability = AvailabilityState.unauthorized;
      _emit();
      return false;
    }
  }

  /* -------------------------- CONNECTION HANDLING ------------------------- */
  Future<void> connectAllDevices() async {
    if (_autoConnectRunning) return;
    _autoConnectRunning = true;
    try {
      await _connectAllDevices();
    } finally {
      _autoConnectRunning = false;
    }
  }

  Future<void> _connectAllDevices() async {
    if (_availability != AvailabilityState.poweredOn) {
      _availability = await UniversalBle.getBluetoothAvailabilityState();
      if (_availability != AvailabilityState.poweredOn) {
        _logger.d("Bluetooth not powered on (${_availability.name}); skipping auto-connect.");
        _emit();
        return;
      }
    }

    final autoConnectCount = _devices.values.where((d) => d.autoConnect).length;
    _logger.d("Auto-connecting devices ($autoConnectCount / ${_devices.length}).");

    // Fresh scan: one left over from before (hot restart, or a scan Android
    // throttled after ~30 min) may report "scanning" but deliver nothing.
    await _startScan(restart: true);

    // Devices the OS is already connected to don't show up in scans. They
    // still need a regular connect() so the plugin attaches to them.
    final systemIds = <String>{};
    if (!kIsWeb)
      try {
        final systemDevices = await UniversalBle.getSystemDevices(withServices: []);
        for (final sys in systemDevices) {
          final name = sys.name;
          if (name == null || !name.contains(bleScanNameFilter)) continue;
          final key = sys.deviceId.toLowerCase();
          final d = _devices[key] ?? (_devices[key] = TapDancerDevice(id: sys.deviceId, name: name));
          d.bleDevice = sys;
          systemIds.add(key);
        }
        _emit();
      } catch (e) {
        _logger.e("getSystemDevices failed: $e");
      }

    // Connect one device at a time, closest first.
    bool wanted(TapDancerDevice d) => !d.connected && (d.autoConnect || systemIds.contains(d.id.toLowerCase()));
    bool seen(TapDancerDevice d) =>
        systemIds.contains(d.id.toLowerCase()) ||
        DateTime.now().millisecondsSinceEpoch - d.scantimeMs < bleScanResultMaxAgeMs;

    // Wait for all wanted devices, but only briefly once the first one shows up.
    var deadline = DateTime.now().add(_autoConnectScanWindow);
    var firstSeen = false;
    while (DateTime.now().isBefore(deadline) && !_devices.values.where(wanted).every(seen)) {
      if (!firstSeen && _devices.values.any((d) => wanted(d) && seen(d))) {
        firstSeen = true;
        final settle = DateTime.now().add(_autoConnectSettleWindow);
        if (settle.isBefore(deadline)) deadline = settle;
      }
      await Future.delayed(const Duration(milliseconds: 50));
    }

    final candidates = _devices.values.where((d) => wanted(d) && seen(d)).toList()
      ..sort((a, b) => b.rssi.compareTo(a.rssi));
    if (candidates.isEmpty) {
      _logger.d("No wanted device in range.");
      return;
    }
    for (final d in candidates) {
      _logger.d("Auto-connecting ${_dbg(d)} (${d.rssi} dBm).");
      await connectDevice(d.id);
    }

    _logger.d("Auto-connect pass finished.");
  }

  /// Web only: opens the browser's Bluetooth chooser and connects the picked
  /// device. Must be called directly from a user gesture (e.g. a button tap),
  /// otherwise Chrome rejects it with MissingUserGestureError.
  Future<void> pairWebDevice() async {
    try {
      // No awaits before this call: the user-gesture activation must still be valid.
      await UniversalBle.startScan(
        scanFilter: ScanFilter(withNamePrefix: [bleScanNameFilter, dfuAdvertisedNamePrefix]),
        // Web Bluetooth only grants access to services listed up front.
        platformConfig: PlatformConfig(web: WebOptions(optionalServices: [_uartService, _batteryService])),
      );
    } catch (e) {
      // Also thrown when the user just closes the chooser.
      _logger.w("Web pairing cancelled or failed: $e");
      return;
    }

    // The picked device arrives via onScanResult; connect it right away.
    for (final d in _devices.values.toList()) {
      if (d.scantimeMs != 0 && !d.connected && !d.setupOngoing) {
        if (DateTime.now().millisecondsSinceEpoch - d.scantimeMs < 5000) {
          await connectDevice(d.id);
        }
      }
    }
  }

  Future<void> _startScan({bool restart = false}) async {
    // Web can't scan in the background; devices are picked via pairWebDevice().
    if (kIsWeb) return;
    if (_availability != AvailabilityState.poweredOn) return;
    try {
      // Android throttles frequent scan starts, so normally don't restart a
      // running scan.
      if (await UniversalBle.isScanning()) {
        // Android silently stops delivering results of a scan running for
        // ~30 min while still reporting it as running: renew it before that.
        final started = _scanStartedAt;
        final aged = started != null && DateTime.now().difference(started) > _scanMaxAge;
        if (!restart && !aged) return;
        _logger.d("Restarting running scan${aged ? ' (aged)' : ''}.");
        await UniversalBle.stopScan();
      }
      _loggedFirstScanResult = false;
      await UniversalBle.startScan(
        scanFilter: ScanFilter(withNamePrefix: [bleScanNameFilter, dfuAdvertisedNamePrefix]),
      );
      _scanStartedAt = DateTime.now();
      _logger.d("Scan started.");
    } catch (e) {
      _logger.e("startScan failed: $e");
    }
  }

  void _onScanResult(BleDevice result) {
    final name = result.name;
    if (name == null) return;

    final key = result.deviceId.toLowerCase();
    var d = _devices[key];
    if (d == null) {
      d = TapDancerDevice(id: result.deviceId, name: name);
      _devices[key] = d;
    } else if (name.isNotEmpty) {
      d.name = name;
    }
    d.bleDevice = result;
    d.scantimeMs = DateTime.now().millisecondsSinceEpoch;
    _emit();

    if (!_loggedFirstScanResult) {
      _loggedFirstScanResult = true;
      _logger.d("First scan result: ${d.name} - ${d.id} - ${result.rssi}dBm");
    }
    _logger.t("Scan: ${d.name} - ${d.id} - ${result.rssi}dBm");

    // Auto-(re)connect a wanted device when it reappears, one connection attempt at a time.
    if (d.autoConnect && d.reconnect && !d.connected && !_autoConnectRunning && _connectQueued.isEmpty) {
      reconnectDevice(d.id);
    }
  }

  void _onConnectionChange(BleConnectionChange change) {
    final deviceId = change.deviceId;
    final isConnected = change.isConnected;
    final error = change.error;
    final d = _deviceById(deviceId);
    if (d == null) {
      // Untracked device (e.g. other OS-bonded device).
      _logger.d("Connection change for untracked device $deviceId (ignored).");
      return;
    }

    _logger.d(
      '${_dbg(d)}: ${isConnected ? "connected" : "disconnected"}'
      '${error != null ? ' - error: $error' : ''}',
    );

    d.connected = isConnected;
    if (!isConnected) {
      d.setupOngoing = false;
      d.disconnecting = false;
      d.liveRssi = null;
      d.settings = null;
      d.connections = const [];
      d.info = TapDancerDevice.defaultInfo();
    }
    _emit();

    // Keep scanning so we reconnect when a wanted device reappears.
    if (!isConnected && d.autoConnect && d.reconnect) {
      _startScan();
    }
  }

  /// Connects one device at a time: later calls wait for the running one.
  Future<ConnectErrors> connectDevice(String deviceId) async {
    final key = deviceId.toLowerCase();
    if (!_connectQueued.add(key)) return ConnectErrors.inProgress;
    final previous = _connectQueue;
    final done = Completer<void>();
    _connectQueue = done.future;
    try {
      await previous;
      return await _connectDeviceNow(deviceId);
    } finally {
      _connectQueued.remove(key);
      done.complete();
    }
  }

  Future<ConnectErrors> _connectDeviceNow(String deviceId) async {
    final d = _deviceById(deviceId);
    if (d == null) {
      _logger.e("connectDevice: untracked device $deviceId");
      return ConnectErrors.deviceNotFound;
    }

    if (d.connected) {
      _logger.d("Already connected to ${_dbg(d)}");
      d.setupOngoing = false;
      _emit();
      return ConnectErrors.alreadyConnected;
    }
    if (d.setupOngoing || d.disconnecting) {
      _logger.d("Connect/disconnect already in progress for ${_dbg(d)}");
      return ConnectErrors.inProgress;
    }

    d.reconnect = true;
    d.setupOngoing = true;
    _emit();

    // System-connected devices don't advertise to us; everything else must
    // have been seen recently so we only connect to devices in range.
    if (d.bleDevice?.isSystemDevice != true) {
      final scan = await _checkScanResult(d);
      if (scan != ConnectErrors.success) {
        _logger.e("Failed to find ${_dbg(d)}: $scan");
        d.setupOngoing = false;
        _emit();
        return scan;
      }
    }

    try {
      _logger.d("Connecting to ${_dbg(d)}...");
      await UniversalBle.connect(d.id);
      d.connected = true;
      _emit();
      _logger.d("Connected to ${_dbg(d)}");

      if (!await setupDevice(d.id)) {
        // UART service unusable: drop the half-open connection.
        d.setupOngoing = false;
        _logger.e("Service setup failed for ${_dbg(d)}; disconnecting.");
        await disconnectDevice(d.id, stopReconnect: false);
        return ConnectErrors.serviceNotFound;
      }

      // New devices default to auto-connect; known devices keep their setting.
      if (!d.saved) {
        d.saved = true;
        d.autoConnect = true;
        d.reconnect = true;
        await _persistDevices();
      }

      d.setupOngoing = false;
      _emit();
      return ConnectErrors.success;
    } catch (e) {
      d.connected = false;
      d.setupOngoing = false;
      _emit();
      _logger.e("Failed to connect to ${_dbg(d)}: $e");
      return ConnectErrors.connectionFailed;
    }
  }

  /// Waits for a fresh scan sighting so we only connect to devices in range.
  Future<ConnectErrors> _checkScanResult(TapDancerDevice d) async {
    final start = DateTime.now().millisecondsSinceEpoch;
    // No recent sighting: the scan may have stopped delivering results (or
    // never ran, e.g. after a manual disconnect), so start a fresh one.
    if (start - d.scantimeMs > bleScanResultMaxAgeMs) {
      await _startScan(restart: true);
    }
    while (DateTime.now().millisecondsSinceEpoch - d.scantimeMs > bleScanResultMaxAgeMs) {
      if (DateTime.now().millisecondsSinceEpoch - start > bleScanWaitTimeoutMs) {
        return ConnectErrors.scanTimeout;
      }
      await Future.delayed(const Duration(milliseconds: 50));
    }
    _logger.d("Found device: ${_dbg(d)}");
    return ConnectErrors.success;
  }

  /// Discovers services and requests the initial state. Returns false if the
  /// UART service can't be set up.
  Future<bool> setupDevice(String deviceId) async {
    final d = _deviceById(deviceId);
    if (d == null || !d.connected) return false;

    _logger.d("Setting up ${_dbg(d)}...");
    d.backupPendingOnConnect = true;
    try {
      // Discovery can take several seconds on some Android phones, far longer
      // than the global command timeout.
      final sw = Stopwatch()..start();
      await UniversalBle.discoverServices(d.id, timeout: _discoverTimeout);
      _logger.d("Service discovery for ${_dbg(d)} took ${sw.elapsedMilliseconds} ms.");
      await UniversalBle.subscribeNotifications(d.id, _uartService, _uartRxNotifyChar);
    } catch (e) {
      _logger.e("Setup failed for ${_dbg(d)}: $e");
      return false;
    }

    // A bigger MTU is only an optimization. Some Android stacks report an
    // error (e.g. status 4) even though an MTU was negotiated, so don't fail
    // the connection over it.
    if (!kIsWeb && defaultTargetPlatform == TargetPlatform.android) {
      try {
        final mtu = await UniversalBle.requestMtu(d.id, _bleMtu);
        _logger.d("MTU for ${_dbg(d)}: $mtu");
      } catch (e) {
        _logger.w("MTU request failed for ${_dbg(d)}, continuing: $e");
      }
    }

    await _setupBatteryService(d);

    await _sendRetry(d.id, BLECommand.setAutoOffRefresh());
    await _sendRetry(d.id, BLECommand.getInfo());
    await _sendRetry(d.id, BLECommand.getConfigurations(false));
    await _sendRetry(d.id, BLECommand.getConnections());
    _probeLegacyFirmware(d);
    return true;
  }

  /// Firmware older than the binary protocol never answers GET_INFO. Ask it in
  /// the old text format, so its version shows and a firmware update is offered.
  Future<void> _probeLegacyFirmware(TapDancerDevice d) async {
    await Future.delayed(_legacyProbeDelay);
    if (!d.connected || d.disconnecting || d.info['SOFT_VER'] != TapDancerDevice.defaultInfo()['SOFT_VER']) return;
    _logger.w("${_dbg(d)} did not answer GET_INFO, asking with the old text protocol.");
    await _sendRetry(d.id, BLECommand.legacyGetInfo());
  }

  /// Subscribes to battery notifications and reads the initial level (optional).
  Future<void> _setupBatteryService(TapDancerDevice d) async {
    try {
      await UniversalBle.subscribeNotifications(d.id, _batteryService, _batteryLevelChar);
      final initial = await UniversalBle.read(d.id, _batteryService, _batteryLevelChar);
      _updateBatteryLevel(d, initial);
    } catch (e) {
      _logger.d("Battery service unavailable for ${_dbg(d)}: $e");
    }
  }

  /// Parses a battery level (one 0-100 byte).
  void _updateBatteryLevel(TapDancerDevice d, Uint8List value) {
    if (value.isEmpty) return;
    final level = value[0];
    if (level > 100) return;
    if (d.batteryLevel == level) return;
    d.batteryLevel = level;
    _logger.d("${d.name} battery: $level%");
    _emit();
  }

  /// Best-effort automatic backup on connect, if enabled.
  Future<void> _backupOnConnect(TapDancerDevice d, DeviceSettings settings) async {
    if (!PreferencesManager.getAutoBackupEnabled()) return;
    try {
      final file = await saveBackup(d.backupKey, settings, appVersion: PackageInformation.getAppVersionString());
      if (file != null) _logger.d("Backed up config for ${_dbg(d)} to ${file.path}");
    } catch (e) {
      _logger.e("Auto-backup failed for ${_dbg(d)}: $e");
    }
  }

  Future<void> disconnectDevice(String deviceId, {bool stopReconnect = true}) async {
    final d = _deviceById(deviceId);
    if (d == null) return;

    if (stopReconnect) d.reconnect = false;
    if (d.disconnecting) return;

    // Mark disconnected immediately to stop periodic traffic to the device.
    d.disconnecting = true;
    d.connected = false;
    d.setupOngoing = false;
    d.liveRssi = null;
    _emit();

    try {
      await UniversalBle.disconnect(d.id, timeout: _disconnectTimeout);
      _logger.d("Disconnected from ${_dbg(d)}");
    } catch (e) {
      _logger.e("Failed to disconnect from ${_dbg(d)}: $e");
    }

    d.connected = false;
    d.setupOngoing = false;
    d.disconnecting = false;
    d.settings = null;
    d.connections = const [];
    d.info = TapDancerDevice.defaultInfo();
    _emit();

    if (d.autoConnect && d.reconnect) _startScan();
  }

  /// Scan-driven reconnect with exponential backoff after failures.
  /// [resetBackoff] skips the wait (user-initiated).
  Future<void> reconnectDevice(String deviceId, {bool resetBackoff = false}) async {
    final d = _deviceById(deviceId);
    if (d == null || d.connected || d.setupOngoing || d.disconnecting || !d.reconnect) {
      return;
    }
    final key = d.id.toLowerCase();
    if (resetBackoff) _reconnectBackoff.remove(key);
    final backoff = _reconnectBackoff[key];
    if (backoff != null && DateTime.now().isBefore(backoff.nextAttempt)) return;

    _logger.d("Reconnecting to ${_dbg(d)}");
    final result = await connectDevice(d.id);
    if (result == ConnectErrors.success || result == ConnectErrors.alreadyConnected) {
      _reconnectBackoff.remove(key);
    } else if (result != ConnectErrors.inProgress) {
      final failures = (backoff?.failures ?? 0) + 1;
      final delayMs = (_reconnectBackoffBase.inMilliseconds * (1 << (failures - 1).clamp(0, 16))).clamp(0, _reconnectBackoffMax.inMilliseconds);
      _reconnectBackoff[key] = (
        failures: failures,
        nextAttempt: DateTime.now().add(Duration(milliseconds: delayMs)),
      );
      _logger.d("Reconnect to ${_dbg(d)} failed ($result); next attempt in ${delayMs ~/ 1000}s.");
    }
  }

  /* ----------------------------- BLE MESSAGES ----------------------------- */
  Future<SendCommandErrors> sendCommand(String deviceId, Uint8List command, bool withResponse) async {
    final d = _deviceById(deviceId);
    if (d == null) {
      _logger.e("Failed to send ${BLECommand.describe(command)} to '$deviceId': device not found.");
      return SendCommandErrors.deviceNotFound;
    }
    if (!d.connected || d.disconnecting) {
      return SendCommandErrors.deviceNotConnected;
    }

    try {
      await UniversalBle.write(
        d.id,
        _uartService,
        _uartTxWriteChar,
        command,
        withoutResponse: !withResponse,
      );
      return SendCommandErrors.success;
    } on UniversalBleException catch (e) {
      // Link is down: the connection-change event updates state, no retry.
      if (e.code == UniversalBleErrorCode.deviceDisconnected || e.code == UniversalBleErrorCode.operationCancelled) {
        return SendCommandErrors.deviceNotConnected;
      }
      _logger.e("Failed to send ${BLECommand.describe(command)} to ${_dbg(d)}: $e");
      return SendCommandErrors.failedToWrite;
    } catch (e) {
      _logger.e("Failed to send ${BLECommand.describe(command)} to ${_dbg(d)}: $e");
      return SendCommandErrors.failedToWrite;
    }
  }

  /// Sends [command] with bounded retries.
  Future<SendCommandErrors> _sendRetry(String deviceId, Uint8List command) async {
    for (int i = 0; i < _sendRetries; i++) {
      final r = await sendCommand(deviceId, command, true);
      if (r == SendCommandErrors.success) return r;
      if (r == SendCommandErrors.deviceNotFound || r == SendCommandErrors.deviceNotConnected) return r;
      await Future.delayed(const Duration(milliseconds: _sendDelayMs));
    }
    return SendCommandErrors.retryFailed;
  }

  /// Re-reads the configurations (from flash) and connections of [deviceId].
  /// Completes once the configurations arrived, or after [timeout].
  Future<void> refreshDevice(String deviceId, {Duration timeout = const Duration(seconds: 4)}) async {
    final d = _deviceById(deviceId);
    if (d == null || !d.connected) return;

    final before = d.settings;
    if (await _sendRetry(d.id, BLECommand.getConfigurations(true)) != SendCommandErrors.success) return;
    await _sendRetry(d.id, BLECommand.getConnections());

    // Parsing a response always creates a new settings object.
    final deadline = DateTime.now().add(timeout);
    while (d.connected && identical(d.settings, before) && DateTime.now().isBefore(deadline)) {
      await Future.delayed(const Duration(milliseconds: 50));
    }
  }

  Future<void> _refreshAutoOff() async {
    for (final d in _devices.values.toList()) {
      if (d.connected && !d.disconnecting && !d.setupOngoing) {
        await sendCommand(d.id, BLECommand.setAutoOffRefresh(), true);
      }
    }
  }

  /// Polls live RSSI (Android/iOS/macOS only).
  Future<void> _refreshRssi() async {
    if (kIsWeb || (defaultTargetPlatform == TargetPlatform.windows)) return;

    for (final d in _devices.values.toList()) {
      if (!d.connected || d.disconnecting) continue;

      try {
        final rssi = await UniversalBle.readRssi(d.id);
        if (d.liveRssi != rssi) {
          d.liveRssi = rssi;
          _emit();
        }
      } catch (e) {
        _logger.t("readRssi failed for ${_dbg(d)}: $e");
      }
    }
  }

  /* ---------------------------- CONFIG IMPORT ----------------------------- */
  /// Writes [config] into slot [configIdx] using the editor's setter commands.
  /// Pass [save]/[refresh] = false when batching (see [applyUserConfigs]).
  Future<bool> applyUserConfig(
    String deviceId,
    int configIdx,
    UserConfig config, {
    bool save = true,
    bool refresh = true,
  }) async {
    final d = _deviceById(deviceId);
    if (d == null || !d.connected) return false;
    if (configIdx < 0 || configIdx >= configNum) return false;

    Future<bool> send(Uint8List cmd) async => await _sendRetry(deviceId, cmd) == SendCommandErrors.success;

    if (!await send(BLECommand.setConfigName(configIdx, config.configName, false))) return false;
    if (!await send(BLECommand.setAutoOffTime(configIdx, config.timeAutoOffS, false))) return false;

    for (int b = 0; b < config.buttonConfigs.length && b < buttonNum; b++) {
      final btn = config.buttonConfigs[b];
      final buttonType = ButtonType.values[b];
      if (!await send(BLECommand.setButtonClickTiming(configIdx, buttonType, btn.timingDoubleClickMs, btn.timingLongClickMs, false))) {
        return false;
      }
      for (int c = 0; c < btn.keycodes.length && c < clickNum; c++) {
        // Pad to the 6-slot HID report the firmware expects.
        final padded = [...btn.keycodes[c].keycodes, 0, 0, 0, 0, 0, 0].sublist(0, 6);
        final report = HIDKeyboardReport(modifier: btn.keycodes[c].modifier, keycodes: padded);
        if (!await send(BLECommand.setKeycodes(configIdx, buttonType, ClickType.values[c], report, false))) {
          return false;
        }
      }
    }

    if (save) await send(BLECommand.setSaveSettings(toFlash: true));
    if (refresh) await _sendRetry(deviceId, BLECommand.getConfigurations(false));
    return true;
  }

  /// Writes several configs, then saves and refreshes once.
  Future<bool> applyUserConfigs(String deviceId, Map<int, UserConfig> configsByIndex) async {
    final d = _deviceById(deviceId);
    if (d == null || !d.connected) return false;

    var ok = true;
    for (final entry in configsByIndex.entries) {
      final applied = await applyUserConfig(deviceId, entry.key, entry.value, save: false, refresh: false);
      ok = ok && applied;
    }
    await _sendRetry(deviceId, BLECommand.setSaveSettings(toFlash: true));
    await _sendRetry(deviceId, BLECommand.getConfigurations(false));
    return ok;
  }

  void _onValueChange(BleCharacteristicValue event) {
    final deviceId = event.deviceId;
    final characteristicId = event.characteristicId;
    final value = event.value;
    final timestamp = event.timestamp;
    final d = _deviceById(deviceId);
    if (d == null) return;

    // Battery Service notifications are raw level bytes, not UART responses.
    if (BleUuidParser.compareStrings(characteristicId, _batteryLevelChar)) {
      _updateBatteryLevel(d, value);
      return;
    }

    for (final response in (_parsers[d.id.toLowerCase()] ??= BLECommand()).feed(value)) {
      _handleResponse(d, response, timestamp);
    }
  }

  void _handleResponse(TapDancerDevice d, BleResponse response, int? timestamp) {
    final r = response.data;
    _logger.t("${d.name}: $response");

    if (response.status != ProtoStatus.ok) {
      _logger.w("${d.name}: ${response.command.name} failed: ${response.status.name}");
      return;
    }

    switch (response.command) {
      /* -------------------------- PUSH MESSAGES ------------------------- */
      case Command.cmdPushKeyclick:
        _logger.d("Keyclick received. $r");
        final clickBtn = r["button"] as int;
        final click = r["value"] as int;
        if (clickBtn < ButtonType.values.length && click < ClickType.values.length) {
          d.lastKeyEvent = LastKeyEvent(
            button: ButtonType.values[clickBtn],
            click: ClickType.values[click],
            timeMs: timestamp ?? DateTime.now().millisecondsSinceEpoch,
          );
          _emit();
        }
        break;
      case Command.cmdPushKeypress:
        _logger.d("Keypress received. $r");
        final pressBtn = r["button"] as int;
        if (pressBtn < ButtonType.values.length) {
          d.lastKeyEvent = LastKeyEvent(
            button: ButtonType.values[pressBtn],
            pressed: r["value"] == 1,
            timeMs: timestamp ?? DateTime.now().millisecondsSinceEpoch,
          );
          _emit();
        }
        break;
      case Command.cmdPushConfig:
        _logger.d("Config index received. $r");
        break;

      /* ----------------------- GET RESPONSES / SYNC ---------------------- */
      case Command.cmdGetInformation:
        _logger.d("Information received. $r");
        if (r['PROTO_VER'] != protoVersion) {
          _logger.w("${d.name} speaks protocol ${r['PROTO_VER']}, the app $protoVersion: update the firmware.");
        }
        d.info = r;
        _emit();
        break;

      case Command.cmdGetConfigurations:
      case Command.cmdPushConfigurations:
        _logger.d("Configuration received.");
        final settings = r["settings"] as DeviceSettings;
        d.settings = settings;
        _emit();

        if (d.backupPendingOnConnect) {
          d.backupPendingOnConnect = false;
          _backupOnConnect(d, settings);
        }
        break;

      case Command.cmdGetConnections:
      case Command.cmdPushConnections:
        _logger.d("Connections received. $r");
        d.connections = r["connections"] as List<DeviceConnection>;
        _emit();
        break;

      default:
        if (response.isResponse) _logger.d("OK: ${response.command.name}");
    }
  }

  /* ---------------------------- STATE HANDLING ---------------------------- */
  void setSelectedDeviceId(String deviceId) {
    final d = _deviceById(deviceId);
    if (d == null) return;
    _logger.d("Selected device: ${_dbg(d)}");
    _selectedDeviceId = d.id;
    _emit();
  }

  Future<void> setAutoConnectFlag(String deviceId, bool autoConnect) async {
    final d = _deviceById(deviceId);
    if (d == null) return;
    d.autoConnect = autoConnect;
    if (autoConnect) {
      d.reconnect = true;
      // Auto-connect implies the device is remembered.
      d.saved = true;
    }
    await _persistDevices();
    _emit();
    if (autoConnect && !d.connected) {
      reconnectDevice(d.id, resetBackoff: true);
    }
  }

  Future<void> toggleAutoConnectFlag(String deviceId) async {
    final d = _deviceById(deviceId);
    if (d == null) return;
    await setAutoConnectFlag(deviceId, !d.autoConnect);
  }

  bool getAutoConnectFlag(String deviceId) => _deviceById(deviceId)?.autoConnect ?? false;

  /// Bookmark / forget a device. Forgetting also clears auto-connect.
  Future<void> setSavedFlag(String deviceId, bool saved) async {
    final d = _deviceById(deviceId);
    if (d == null) return;
    d.saved = saved;
    if (!saved) d.autoConnect = false;
    await _persistDevices();
    _emit();
  }

  Future<void> toggleSavedFlag(String deviceId) async {
    final d = _deviceById(deviceId);
    if (d == null) return;
    await setSavedFlag(deviceId, !d.saved);
  }

  bool getSavedFlag(String deviceId) => _deviceById(deviceId)?.saved ?? false;

  /// Deletes a known device: disconnects it and drops everything stored about
  /// it (name, auto-connect). If it is still nearby, the scan lists it again
  /// as available. Config backups are kept.
  Future<void> deleteDevice(String deviceId) async {
    final d = _deviceById(deviceId);
    if (d == null) return;
    _logger.d("Deleting ${_dbg(d)}");

    d.autoConnect = false;
    d.reconnect = false;
    if (d.connected || d.setupOngoing) {
      await disconnectDevice(d.id);
    }

    final key = d.id.toLowerCase();
    _devices.remove(key);
    _parsers.remove(key);
    _reconnectBackoff.remove(key);
    await _persistDevices();
    _emit();
  }

  /// Sets or clears a custom name. Naming a device also saves it.
  Future<void> setCustomName(String deviceId, String? name) async {
    final d = _deviceById(deviceId);
    if (d == null) return;
    final trimmed = name?.trim();
    d.customName = (trimmed == null || trimmed.isEmpty) ? null : trimmed;
    if (d.customName != null) d.saved = true;
    await _persistDevices();
    _emit();
  }

  String? getCustomName(String deviceId) => _deviceById(deviceId)?.customName;

  /// Persists only saved devices.
  Future<void> _persistDevices() async {
    await PreferencesManager.setDevices(_devices.values.where((d) => d.saved).toList());
  }
}

/* -------------------------------- PROVIDER -------------------------------- */
final bleProvider = StateNotifierProvider<BLENotifier, BLEState>((ref) {
  final bleNotifier = BLENotifier(devices: PreferencesManager.getDevices());
  bleNotifier.startConnection();
  return bleNotifier;
});
