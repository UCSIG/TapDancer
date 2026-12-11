import 'dart:async';

import 'package:material_ui/material_ui.dart';
import 'package:tapdancer/models/device_settings.dart';
import 'package:tapdancer/models/tapdancer_device.dart';
import 'package:tapdancer/utils/app_theme.dart';
import 'package:tapdancer/utils/ble_hid.dart';

const _clickAbbrev = ['S', 'D', 'T', 'L'];

/// Last button event as "B1  S Arrow Right", styled like the config cards.
/// Fades out a few seconds after the event.
class LastInput extends StatefulWidget {
  final LastKeyEvent? event;

  /// Config used to resolve the event to its key; null shows no key.
  final UserConfig? config;

  const LastInput({super.key, required this.event, required this.config});

  @override
  State<LastInput> createState() => _LastInputState();
}

class _LastInputState extends State<LastInput> {
  static const _freshFor = Duration(seconds: 2);
  static const _fade = Duration(milliseconds: 500);
  static const _staleOpacity = 0.4;

  bool _fresh = false;
  Timer? _timer;

  @override
  void initState() {
    super.initState();
    // Only light up an event that's still recent, e.g. when the editor opens.
    final e = widget.event;
    if (e != null) {
      final left = _freshFor - Duration(milliseconds: DateTime.now().millisecondsSinceEpoch - e.timeMs);
      if (left > Duration.zero) _markFresh(left);
    }
  }

  @override
  void didUpdateWidget(LastInput old) {
    super.didUpdateWidget(old);
    // Each event is a new object, so a repeated press also counts.
    if (widget.event != null && !identical(widget.event, old.event)) _markFresh();
  }

  void _markFresh([Duration duration = _freshFor]) {
    _fresh = true;
    _timer?.cancel();
    _timer = Timer(duration, () {
      if (mounted) setState(() => _fresh = false);
    });
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final e = widget.event;
    if (e == null) return const SizedBox.shrink();

    // Press/release events fire the single-click binding.
    final click = (e.click ?? ClickType.single).index;
    final config = widget.config;
    final key = config != null ? hidReportLabel(config.buttonConfigs[e.button.index].keycodes[click]) : null;
    final color = AppColor.clickType[click];

    return AnimatedOpacity(
      // Jump to full on a new event, fade slowly when it gets stale.
      opacity: _fresh ? 1 : _staleOpacity,
      duration: _fresh ? Duration.zero : _fade,
      child: Text.rich(
        TextSpan(children: [
          TextSpan(
            text: 'B${e.button.index + 1}  ',
            style: AppTextStyles.bodyLarge.copyWith(color: AppColor.textTertiary, fontWeight: FontWeight.w600),
          ),
          TextSpan(
            text: _clickAbbrev[click],
            style: AppTextStyles.bodyLarge.copyWith(
              color: color,
              fontWeight: FontWeight.w700,
              shadows: _fresh ? [Shadow(color: color, blurRadius: 8)] : null,
            ),
          ),
          if (key != null) TextSpan(text: ' $key', style: AppTextStyles.bodyLarge.copyWith(color: AppColor.textSecondary)),
        ]),
        overflow: TextOverflow.ellipsis,
      ),
    );
  }
}
