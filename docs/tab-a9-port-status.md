# SM-X110 port status

Updated 2026-11-29. Development branch: `port/mt6789-sm-x110`, based on upstream OneiOS `184908ec4287a53ccc848edbd1bde9a61b9a079a`. Published fork: `gemsmp8/OneiPadOS-SM-X110`.

## Implemented in the working tree

- Host detection for `SM-X110` / `gta9wifi` in both xnuhost and `oneios-tool`; conservative defaults select the existing 2D path.
- Read-only shell survey at `tools/probe/tab-a9-probe.sh`.
- Separate Android diagnostic APK project at `diagnostic-app/android/`:
  - Native ARM64 CPU/PAC, VA, page-size, executable-map/return-instruction and signal/exception probes.
  - SELinux context/enforcement, `su -c id` on explicit tap, accessible Mali/DRM/dma-heap/udmabuf/KGSL node checks,
    RAM/cgroup/swap/memory-pressure report and `AHardwareBuffer` allocation/CPU-lock test.
  - Vulkan device/extension reporting, external memory and sync-fd capability checks, plus an offscreen Vulkan triangle
    and checker-texture sampling test with host-visible pixel readback. These graphics checks are implemented in source
    but have not been compiled or run on a device.
  - Hardware Canvas bitmap-texture and moving-triangle Surface presentation measurement, with measured frame count/FPS.
- GitHub Actions workflow has a license-free host-test path on pushes and a manual Android/NDK build path for the
  arm64-v8a APK and Android arm64 runtime in the existing 2D mode. The Android SDK terms must be explicitly accepted
  by the person dispatching the build; no CI job should accept them implicitly.
- Notes explain why current iPhone image/kernel bindings cannot be reused as an iPad mini 5 image profile.

## Verified

- Shell parser: `sh -n tools/probe/tab-a9-probe.sh` passed.
- `git diff --check` passed for the current source changes.
- Remote host tests in workflow run `46301592636`: Rust lint, port verification (23 checks), and network script passed.
  The workspace test first exposed the unsupported Tab A9 `scale=2` default, and then an outdated host-table test fixture
  still expected that value. Both source expectations have now been corrected locally; this latest test fix has not yet run.
- PanVK repository inspected at `e62405dbe3c9bea626a4afe534746180cea06586`. Its README lists Mali-G57 Helio G99 devices,
  but the repository checkout contains release documentation rather than source code. It is a Winlator/custom-driver
  Vulkan ICD with a kbase interface and explicitly non-conformant Vulkan behavior; that does not itself connect
  OneiOS's guest Metal/virtio-gpu transport to Android's Mali driver.

## Not yet verified

- Rust/Cargo host tests and ARM64 runtime build: no Rust toolchain is installed in this workspace. The remote host test
  above exercised the current tree before the latest host-table fixture correction.
- APK/CMake and ARM64 runtime builds: no Android SDK, NDK, Gradle, CMake or `glslangValidator` is installed here.
  The initial run `46300911380` failed before compilation because setup-android selected the removed `tools` package;
  its action also auto-accepted SDK terms. The workflow now gates Android jobs behind an explicit manual-dispatch
  checkbox. APK/runtime artifacts are not available until that build is dispatched with the license acceptance.
- All on-device results, including PAC behavior, root, SELinux, Mali Vulkan enumeration, AHardwareBuffer import,
  executable mappings, frame rate, boot and memory pressure.
- Hosted-XNU execution on MT8781, iPad mini IPSW/prelink/identity/display/HID bring-up, and Mali graphics transport.

## Current blockers and next actions

1. Push the `scale` correction and Vulkan texture test; inspect the new host-only workflow run.
2. The user can dispatch the Android/NDK workflow after explicitly accepting Google's Android SDK license terms; this
   generates the APK and runtime artifacts. Install the APK and return the exported report before selecting runtime paths.
3. Build a separate iPad mini profile only after selecting a supported iPadOS build and auditing its kernelcache,
   shared cache, device tree, guest product identity, display and HID dependencies.
4. Design the Mali backend against the actual Android Vulkan implementation and buffer/synchronization diagnostics.
   Keep runtime GPU selection on 2D until a hardware triangle, texture sharing, and compositor path are demonstrated.

## Repository commits

- Local source commit: `fe15eb1b3714e3a119e7fc41af22996fbf0e065e`.
- Published branch prior to these local changes: `e07d3f504b998079ac3d9b4df3756538192a2825`; the current uncommitted changes are not yet published.
- Workflow run `46300911380`: Android jobs failed in SDK setup before compilation; no APK/runtime artifacts produced.
- Workflow run `46301592636`: host config test failed at the Tab A9 scale assertion; other checks passed.
- Workflow run `46380501340`: workspace tests reached the host-table fixture and failed because it still expected `scale=2`; lint, 23 host checks and network script passed.
