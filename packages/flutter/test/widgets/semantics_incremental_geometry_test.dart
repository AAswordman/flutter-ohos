// Copyright 2014 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

import 'package:flutter/rendering.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';

/// Checks that a text-only tail revision leaves unrelated history geometry alone.
void main() {
  testWidgets('live text updates do not recalculate unchanged history geometry', (
    WidgetTester tester,
  ) async {
    final SemanticsHandle semantics = tester.ensureSemantics();
    try {
      final tail = ValueNotifier<String>('Live 0000');
      addTearDown(tail.dispose);
      await tester.pumpWidget(
        Directionality(
          textDirection: TextDirection.ltr,
          child: Semantics(
            container: true,
            explicitChildNodes: true,
            child: SingleChildScrollView(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: <Widget>[
                  Semantics(
                    container: true,
                    explicitChildNodes: true,
                    child: Column(
                      children: <Widget>[
                        for (int index = 0; index < 80; index++)
                          _GeometryProbe(
                            child: Semantics(
                              container: true,
                              child: Text('Completed paragraph $index'),
                            ),
                          ),
                      ],
                    ),
                  ),
                  ValueListenableBuilder<String>(
                    valueListenable: tail,
                    builder: (BuildContext context, String value, Widget? child) =>
                        Semantics(container: true, child: Text(value)),
                  ),
                ],
              ),
            ),
          ),
        ),
      );
      final List<_ProbeBox> history = tester
          .renderObjectList<_ProbeBox>(find.byType(_GeometryProbe))
          .toList();
      for (final probe in history) {
        probe.transformQueries = 0;
      }
      final watch = Stopwatch()..start();
      for (var index = 1; index <= 40; index++) {
        tail.value = 'Live ${index.toString().padLeft(4, '0')}';
        await tester.pump(const Duration(milliseconds: 16));
      }
      watch.stop();
      final int queries = history.fold<int>(
        0,
        (int sum, _ProbeBox box) => sum + box.transformQueries,
      );
      debugPrint(
        'INCREMENTAL_GEOMETRY historyQueries=$queries frames=40 elapsedUs=${watch.elapsedMicroseconds}',
      );
      expect(queries, 0);
      expect(find.bySemanticsLabel('Live 0040'), findsOneWidget);
      expect(tester.takeException(), isNull);
      await tester.pumpWidget(const SizedBox.shrink());
    } finally {
      semantics.dispose();
    }
  });

  testWidgets('dirty descendants update within unchanged parent bounds', (
    WidgetTester tester,
  ) async {
    final SemanticsHandle semantics = tester.ensureSemantics();
    final moved = ValueNotifier<bool>(false);
    addTearDown(moved.dispose);
    try {
      await tester.pumpWidget(
        Directionality(
          textDirection: TextDirection.ltr,
          child: Align(
            alignment: Alignment.topLeft,
            child: Semantics(
              container: true,
              explicitChildNodes: true,
              label: 'parent',
              child: SizedBox(
                width: 200,
                height: 200,
                child: Align(
                  alignment: Alignment.topLeft,
                  child: ValueListenableBuilder<bool>(
                    valueListenable: moved,
                    builder: (BuildContext context, bool value, Widget? child) => Padding(
                      padding: EdgeInsets.only(left: value ? 60 : 10),
                      child: Semantics(
                        container: true,
                        label: 'moving',
                        child: SizedBox(width: value ? 80 : 40, height: 20),
                      ),
                    ),
                  ),
                ),
              ),
            ),
          ),
        ),
      );
      final SemanticsNode before = tester.getSemantics(find.bySemanticsLabel('moving'));
      final int id = before.id;
      expect(before.rect.size, const Size(40, 20));
      expect(before.transform!.storage[12], 10);
      moved.value = true;
      await tester.pump();
      final SemanticsNode after = tester.getSemantics(find.bySemanticsLabel('moving'));
      expect(after.id, id);
      expect(after.rect.size, const Size(80, 20));
      expect(after.transform!.storage[12], 60);
      expect(tester.getSemantics(find.bySemanticsLabel('parent')).rect.size, const Size(200, 200));
      expect(tester.takeException(), isNull);
      await tester.pumpWidget(const SizedBox.shrink());
    } finally {
      semantics.dispose();
    }
  });
}

/// Counts geometry queries without changing the child's layout or semantics.
class _GeometryProbe extends SingleChildRenderObjectWidget {
  const _GeometryProbe({required super.child});

  /// Creates a transparent observation point in each completed paragraph.
  @override
  _ProbeBox createRenderObject(BuildContext context) => _ProbeBox();
}

/// Observes geometry traversal through an otherwise unchanged render object.
class _ProbeBox extends RenderProxyBox {
  int transformQueries = 0;

  /// Counts semantic geometry walks through the paragraph's parent transform.
  @override
  void applyPaintTransform(RenderBox child, Matrix4 transform) {
    transformQueries++;
    super.applyPaintTransform(child, transform);
  }
}
