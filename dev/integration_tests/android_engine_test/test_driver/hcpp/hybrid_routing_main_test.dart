// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'dart:convert';

import 'package:android_driver_extensions/native_driver.dart';
import 'package:android_driver_extensions/skia_gold.dart';
import 'package:flutter_driver/flutter_driver.dart';
import 'package:test/test.dart';

import '../_luci_skia_gold_prelude.dart';

void main() async {
  late final FlutterDriver flutterDriver;
  late final NativeDriver nativeDriver;

  setUpAll(() async {
    if (isLuci) {
      await enableSkiaGoldComparator(namePrefix: 'android_engine_test$goldenVariant');
    }
    flutterDriver = await FlutterDriver.connect();
    nativeDriver = await AndroidNativeDriver.connect(flutterDriver);
    await nativeDriver.configureForScreenshotTesting();
    await flutterDriver.waitUntilFirstFrameRasterized();
  });

  tearDownAll(() async {
    await nativeDriver.close();
    await flutterDriver.close();
  });

  test('verify that HCPP is supported and enabled', () async {
    expect(jsonDecode(await flutterDriver.requestData('supported')), isTrue);
  }, timeout: Timeout.none);

  test('hybrid and fallback requests use the view hierarchy', () async {
    expect(jsonDecode(await flutterDriver.requestData('hybrid')), isTrue);
    expect(jsonDecode(await flutterDriver.requestData('fallback')), isTrue);
  });

  test('texture-only callers still receive a texture', () async {
    expect(jsonDecode(await flutterDriver.requestData('texture')), isFalse);
  });
}
