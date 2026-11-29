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
    render pass with host-visible pixel readback.
  - Hardware Canvas bitmap-texture and moving-triangle Surface presentation measurement, with measured frame count/FPS.
- GitHub Actions workflow has a license-free host-test path on pushes and a manual Android/NDK build path for the
  arm64-v8a APK and Android arm64 runtime in the existing 2D mode. The Android SDK terms must be explicitly accepted
  by the person dispatching the build; no CI job should accept them implicitly.
- Notes explain why current iPhone image/kernel bindings cannot be reused as an iPad mini 5 image profile.

## Verified

- Shell parser: `sh -n tools/probe/tab-a9-probe.sh` passed.
- `git diff --check` passed for the source changes.
- PanVK repository inspected at `e62405dbe3c9bea626a4afe534746180cea06586`. Its README lists Mali-G57 Helio G99 devices,
  but the repository checkout contains release documentation rather than source code. It is a Winlator/custom-driver
  Vulkan ICD with a kbase interface and explicitly non-conformant Vulkan behavior; that does not itself connect
  OneiOS's guest Metal/virtio-gpu transport to Android's Mali driver.

## Not yet verified

- Rust/Cargo host tests and ARM64 runtime build: no Rust toolchain is installed in this workspace.
- APK/CMake and ARM64 runtime builds: no Android SDK, NDK, Gradle, CMake or `glslangValidator` is installed here.
  The first remote workflow run failed during Android SDK setup because setup-android tried to install the removed
  `tools` package. That action also auto-accepted Android SDK licenses. The workflow has been changed so future Android
  builds run only on manual dispatch with explicit license acknowledgement. The corrected workflow is pending push.
- All on-device results, including PAC behavior, root, SELinux, Mali Vulkan enumeration, AHardwareBuffer import,
  executable mappings, frame rate, boot and memory pressure.
- Hosted-XNU execution on MT8781, iPad mini IPSW/prelink/identity/display/HID bring-up, and Mali graphics transport.

## Current blockers and next actions

1. Push the license-gated workflow correction and run the host-only tests. After the user explicitly accepts Google's
   Android SDK terms, dispatch the Android/NDK build to generate the APK and runtime artifacts.
2. Install the APK and return the exported report before selecting the host runtime's ARM64/PAC/mapping path.
3. Build a separate iPad mini profile only after selecting a supported iPadOS build and auditing its kernelcache,
   shared cache, device tree, guest product identity, display and HID dependencies.
4. Design the Mali backend against the actual Android Vulkan implementation and buffer/synchronization diagnostics.
   Keep runtime GPU selection on 2D until a hardware triangle, texture sharing, and compositor path are demonstrated.

## Repository commits

- Local source commit: `fe15eb1b3714e3a119e7fc41af22996fbf0e065e`.
- Published branch commit: `07844f6227b3245d4dd50e036b15bd5f796a05b3` (same source tree; GitHub API commit metadata differs).
- Workflow run `46300911380`: both jobs failed in Android SDK setup before compilation; no APK/runtime artifacts produced.
