# SM-X110 device diagnostics APK

This Android-only diagnostic app collects process-visible CPU, PAC, address-space, page-size, executable-mapping,
signal, SELinux, memory-pressure, DMA-BUF node and Vulkan information. It runs an offscreen Vulkan graphics pipeline
that draws a triangle and samples a checkerboard Vulkan texture into an RGBA image, copies the result back to
host-visible memory, and verifies both non-black triangle pixels and multiple sampled texture colors. The button test
allocates/locks an `AHardwareBuffer`. A separate Surface Canvas benchmark draws a checkerboard bitmap
texture and a moving triangle for three seconds, then reports its measured frame rate. This last measurement is Android
host presentation; it is not iPadOS performance or proof of Vulkan composition.

The optional root check invokes `su -c id` only after the user taps its button and may show a prompt from the installed
root manager. It times out after 15 seconds. Reports can be copied or exported through Android's document picker.

## Build

Use JDK 17, Android SDK platform 35, NDK 28.2.13676358, CMake 3.22.1, Gradle 8.9, and `glslangValidator`:

```sh
cd diagnostic-app/android
gradle --no-daemon :app:assembleDebug
```

The debug APK is `app/build/outputs/apk/debug/app-debug.apk`. GitHub Actions runs host-only checks on pushes. To build
and upload this APK and an ARM64 Android runtime package, manually dispatch **Tab A9 port build** and check the input
confirming acceptance of Google's Android SDK license terms. The APK is arm64-v8a only and has no runtime permissions beyond ordinary app
execution and the explicit `su` request.

## Device test

```sh
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb shell am start -n org.oneipados.diagnostics/.MainActivity
```

Tap **Run device checks**, **Run texture + presentation benchmark**, and optionally **Check root**. Export or copy the
report and share the resulting text. Expected successful Vulkan output includes `Vulkan triangle: PASS` and
`Vulkan texture render: PASS` with nonzero pixel counts and at least two distinct texture colors. A Vulkan device or
extension listing without those lines means rendering was not verified. `PASS` for the Canvas test means Surface Canvas
reports hardware acceleration and accepted at least one frame; it does not establish iPadOS presentation or prove that
Android's Mali GPU rendered the Canvas frames. No Tab A9 runtime boot is attempted by this app.

## Current verification state

- Source includes native ARM64 probes and a Vulkan offscreen triangle with pixel readback.
- The APK has not yet been compiled in this workspace (Android SDK/NDK and Gradle are unavailable here).
- No Vulkan output, texture benchmark or host limit has been verified on an SM-X110.
