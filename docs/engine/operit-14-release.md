# Operit.14 SDK release

Release: `3.41.10-ohos-0.0.2-beta.operit.14` (2026-12-03).

## Windows shared D3D11 device synchronization

Enable D3D11 immediate-context multithread protection before creating EGL
contexts. ANGLE can share the same D3D11 device across Flutter engines; native
composition now uses that device's lock for swapchain creation, backbuffer
access and presentation. The lock is released before entering EGL drawing to
preserve the lock order across engines.

This addresses the concurrent device access observed while reproducing an AMD
driver crash during native composition. Application-level reproduction with
the rebuilt engine is still required to confirm the driver crash is resolved.

## Distribution and verification

Windows x64 Debug, Profile and Release engine archives are built from this tag.
The publishing job verifies their source revision, engine ABI revision and file
hashes, and requires passing common and Windows native-composition/resize test
reports before publishing. The Windows artifact pin in `flutter_tools` selects
Operit.14 so SDK consumers download the rebuilt binaries.

Linux and other platform artifact pins retain their existing versions. The
SDK engine ABI revision remains unchanged.

## Consumer update

Select this SDK tag with FVM using
`flutterUrl: https://github.com/AAswordman/flutter-ohos.git`, download the Windows
artifacts and rebuild the Windows application bundle. The installed application
must include the new `flutter_windows.dll`; hot reload cannot replace it.
