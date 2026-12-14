import 'dart:convert';

import 'package:android_driver_extensions/extension.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_driver/driver_extension.dart';

import '../src/allow_list_devices.dart';

void main() {
  enableFlutterDriverExtension(
    handler: (String? command) async {
      if (command == 'supported') {
        return jsonEncode(await HybridAndroidViewController.checkIfSupported());
      }
      final int id = platformViewsRegistry.getNextPlatformViewId();
      final AndroidViewController controller = switch (command) {
        'hybrid' => PlatformViewsService.initExpensiveAndroidView(
          id: id,
          viewType: 'blue_orange_gradient_platform_view',
          layoutDirection: TextDirection.ltr,
        ),
        'fallback' => PlatformViewsService.initSurfaceAndroidView(
          id: id,
          viewType: 'blue_orange_gradient_surface_view_platform_view',
          layoutDirection: TextDirection.ltr,
        ),
        'texture' => PlatformViewsService.initAndroidView(
          id: id,
          viewType: 'blue_orange_gradient_platform_view',
          layoutDirection: TextDirection.ltr,
        ),
        _ => throw ArgumentError.value(command),
      };
      try {
        await controller.create(size: const Size(100, 100));
        return jsonEncode(controller.requiresViewComposition);
      } finally {
        await controller.dispose();
      }
    },
    commands: <CommandExtension>[nativeDriverCommands],
  );
  ensureAndroidDevice();
  runApp(const MaterialApp(home: SizedBox.expand()));
}
