# OpenHarmony native platform views

Hybrid platform views are ArkUI display nodes. `PlatformViewLayer` supplies the
geometry to `OHOSExternalViewEmbedder`; `PlatformViewsController` retains the
plugin's real `BuilderNode` with `NodeRenderType.RENDER_TYPE_DISPLAY`. No
`TextureRegistry` entry is allocated for that platform view, and its touch,
mouse, wheel and pinch events are delivered by ArkUI directly to its component.

The composition order is the root Flutter surface, followed by each native view
and a transparent Flutter overlay surface. The overlay contains the display-list
slice painted after that platform view. It preserves Flutter menus, dialogs and
other content above the native view without exporting the native view to a
texture. ArkUI response regions on the overlay are limited to that slice's
painted regions. Empty container nodes do not join hit testing. The legacy
mouse-wheel pan recognizer belongs to the root Flutter surface, so it cannot
claim a native Web component's drag gestures.

ArkUI dimensions and clip paths use vp. `matrix4` translations use physical
pixels. The compositor accounts for Flutter's device pixel ratio separately
from the native display density and sets the transform anchor to the top left.
Layer offsets, ancestor transforms, opacity and intersecting clips are retained.
The raster runner submits the Flutter buffers and posts a complete composition
description to the platform runner. Unchanged descriptions do not produce
additional ArkTS callbacks. The implementation does not merge or synchronously
wait for the platform and raster task runners.

Overlay windows are reference counted separately from their XComponent owner.
They are never attached as root Flutter rendering surfaces. Removing an old
surface only releases the matching window, so stale lifecycle callbacks cannot
detach its replacement. Root context teardown releases GPU objects on the raster
runner, retaining windows for GPU resource recreation when rendering resumes.
Views absent from a committed frame stop displaying and receiving input.

## Build and verification

Use `engine/scripts/ohos-native.gclient` for the matching OpenHarmony Dart,
Skia, zlib, ANGLE and Vulkan dependency revisions. The default `DEPS` graph
remains available for the other platforms. The native graph uses Dart 3.11.5;
do not combine its runtime with snapshots from an independently built Dart VM.
The build applies checked dependency patches for OHOS ARM CRC detection and
Dart's native log formatting. The latter formats printf arguments before
passing text to HiLog, whose format language differs from printf.

Set `OHOS_NATIVE_SDK` to the extracted native SDK and run:

```sh
bash tools/build_ohos_native_engine.sh arm64 release
bash tools/build_ohos_native_engine.sh x64 debug
node --test engine/src/flutter/shell/platform/ohos/tests/native_composition.test.mjs
```

The ArkTS embedding project compiles with OpenHarmony SDK 26 and Hvigor 6.26.
Its minimum compatible API remains 12. Native compositor geometry tests are in
`//flutter/shell/platform/ohos/tests:native_view_geometry_unittests`. The shared
layer-offset regression is in `PlatformViewLayerTest` in `flow_unittests`.

`tools/check_ohos_native_composition.ps1` provides ARM64 C++ syntax checks using
an OHOS sysroot, LLVM 20, the pinned OHOS Vulkan headers and generated Impeller
FlatBuffers headers. These checks and the ArkTS state tests do not establish
device frame rate, input latency or presentation synchronization. Device checks
must exercise scrolling, pinch zoom, text selection and keyboard entry; Flutter
overlays; clipping and app zoom; multiple WebViews; window resize; and foreground,
background and close/reopen transitions.

## Versioned artifacts

`bin/internal/engine.ohos.har.version` selects one published fork release.
`OHOSInternalBuildArtifacts` downloads six versioned assets named
`ohos-<cpu>[-<mode>]-artifacts.zip`. Each asset must contain the native library HAR
and the ArkTS embedding HAR built from the same source. Publishing only source,
changing a tag, or rebuilding the embedding HAR does not update the native
compositor used by applications.
