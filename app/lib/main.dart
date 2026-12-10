import 'package:flutter/foundation.dart';
import 'package:cupertino_ui/cupertino_ui.dart';
import 'package:material_ui/material_ui.dart';
import 'package:flutter/services.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:logger/logger.dart';
import 'package:tapdancer/providers/ble_provider.dart';
import 'package:tapdancer/providers/nav_provider.dart';
import 'package:tapdancer/screens/config_screen.dart';
import 'package:tapdancer/screens/devices_screen.dart';
import 'package:tapdancer/screens/settings_screen.dart';
import 'package:tapdancer/utils/utils.dart';
import 'package:tapdancer/widgets/bottom_navigation_bar.dart';
import 'package:window_manager/window_manager.dart';
import 'package:permission_handler/permission_handler.dart';
import 'package:tapdancer/utils/app_theme.dart';
import 'package:tapdancer/utils/logger.dart';
import 'package:tapdancer/utils/preferences.dart';

void main() async {
  WidgetsFlutterBinding.ensureInitialized();

  if (defaultTargetPlatform != TargetPlatform.android) {
    await SystemChrome.setPreferredOrientations([
      DeviceOrientation.portraitUp,
      DeviceOrientation.portraitDown,
    ]);
  }

  // Initialize logger.
  final Logger logger = Log.instance;

  // Initialize shared preferences key value storage.
  await PreferencesManager.init();

  // Initialize package information.
  await PackageInformation.init();

  // Set windows specific settings.
  if (!kIsWeb && defaultTargetPlatform == TargetPlatform.windows) {
    final window = WindowManager.instance.getCurrent();
    if (window != null) {
      final windowSize = const Size(AppColor.windowWidth, AppColor.windowHeightRegularWindows).toNative();
      window.title = "TapDancer";
      window.setSize(windowSize, false);
      window.minimumSize = windowSize;
      window.center();
      window.show();
      window.focus();
    }
  }

  // Check required permissions.
  if (!kIsWeb && (await Permission.bluetoothScan.request().isDenied || await Permission.bluetoothConnect.request().isDenied)) {
    logger.e("BLE permissions denied!");
  }

  runApp(
    ProviderScope(
      child: TapDancerController(),
    ),
  );
}

class TapDancerController extends StatelessWidget {
  const TapDancerController({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      debugShowCheckedModeBanner: false,
      title: 'TapDancer',
      darkTheme: ThemeData.dark(),
      themeMode: ThemeMode.dark,
      localizationsDelegates: const [
        DefaultMaterialLocalizations.delegate,
        DefaultWidgetsLocalizations.delegate,
        DefaultCupertinoLocalizations.delegate,
      ],
      builder: (context, child) {
        return Theme(
          data: AppTheme.getAppTheme(context),
          child: child!,
        );
      },
      home: MainShell(),
    );
  }
}

class MainShell extends ConsumerStatefulWidget {
  const MainShell({super.key});

  @override
  ConsumerState<MainShell> createState() => _MainShellState();
}

class _MainShellState extends ConsumerState<MainShell> {
  final List<Widget> _pages = [
    DevicesScreen(),
    ConfigScreen(),
    SettingsScreen(),
  ];

  /// Set once the first device finished connecting (auto or manual), so only
  /// that first connection jumps to the button configurations.
  bool _firstConnectHandled = false;

  void _onNavSelected(int index) {
    if (index >= _pages.length) index = _pages.length - 1;
    ref.read(navIndexProvider.notifier).select(index);
  }

  @override
  Widget build(BuildContext context) {
    // Start ble provider.
    final _ = ref.read(bleProvider.notifier);
    final currentIndex = ref.watch(navIndexProvider);

    // Switch to the button configurations when the first device is ready,
    // unless the user already navigated away from the devices screen.
    ref.listen(bleProvider, (_, next) {
      if (_firstConnectHandled) return;
      if (!next.devices.any((d) => d.connected && !d.setupOngoing)) return;
      _firstConnectHandled = true;
      if (ref.read(navIndexProvider) == NavTab.devices) {
        ref.read(navIndexProvider.notifier).select(NavTab.config);
      }
    });

    return Scaffold(
      resizeToAvoidBottomInset: false,
      body: IndexedStack(
        index: currentIndex,
        children: _pages,
      ),
      bottomNavigationBar: BottomNavigationBarWidget(
        currentIndex: currentIndex,
        onItemSelected: _onNavSelected,
      ),
    );
  }
}
