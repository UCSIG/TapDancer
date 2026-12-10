import 'package:flutter_riverpod/flutter_riverpod.dart';

/// Indices of the main shell's bottom navigation tabs.
abstract final class NavTab {
  static const devices = 0;
  static const config = 1;
  static const settings = 2;
}

/// Currently shown tab of the main shell. Lets screens switch tabs, e.g. the
/// devices screen jumps to the button configurations after a connect.
class NavIndexNotifier extends Notifier<int> {
  @override
  int build() => NavTab.devices;

  void select(int index) => state = index;
}

final navIndexProvider = NotifierProvider<NavIndexNotifier, int>(NavIndexNotifier.new);
