import 'package:flutter/foundation.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';

/// Exercises WebView creation, movement, overlap and removal in a ten-second loop.
void main() => runApp(const MaterialApp(home: _WebViewProbe()));

class _WebViewProbe extends StatefulWidget {
  const _WebViewProbe();

  @override
  State<_WebViewProbe> createState() => _WebViewProbeState();
}

class _WebViewProbeState extends State<_WebViewProbe> with SingleTickerProviderStateMixin {
  late final AnimationController motion;

  @override
  void initState() {
    super.initState();
    motion = AnimationController(vsync: this, duration: const Duration(seconds: 10))..repeat();
  }

  @override
  void dispose() {
    motion.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      body: AnimatedBuilder(
        animation: motion,
        child: PlatformViewLink(
          viewType: 'plugins.flutter.io/webview',
          surfaceFactory: (BuildContext context, PlatformViewController controller) {
            return AndroidViewSurface(
              controller: controller as AndroidViewController,
              gestureRecognizers: const <Factory<OneSequenceGestureRecognizer>>{},
              hitTestBehavior: PlatformViewHitTestBehavior.opaque,
            );
          },
          onCreatePlatformView: (PlatformViewCreationParams params) {
            return PlatformViewsService.initExpensiveAndroidView(
                id: params.id,
                viewType: params.viewType,
                layoutDirection: TextDirection.ltr,
              )
              ..addOnPlatformViewCreatedListener(params.onPlatformViewCreated)
              ..create();
          },
        ),
        builder: (BuildContext context, Widget? browser) {
          final double progress = (motion.value * 10 % 2 - 1).abs();
          return Stack(
            children: <Widget>[
              if (motion.value >= 0.2 && motion.value < 0.8)
                Positioned.fill(
                  top: 60 + progress * 50,
                  bottom: 40,
                  child: ClipRect(child: browser),
                ),
              Align(alignment: Alignment(progress * 2 - 1, 0), child: const FlutterLogo(size: 96)),
            ],
          );
        },
      ),
    );
  }
}
