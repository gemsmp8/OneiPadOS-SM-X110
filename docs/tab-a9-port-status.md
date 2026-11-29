# SM-X110 port status

Updated 2026-11-29. Development branch: `port/mt6789-sm-x110`, based on upstream OneiOS `184908ec4287a53ccc848edbd1bde9a61b9a079a`.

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
- GitHub Actions workflow builds the arm64-v8a APK and the Android arm64 runtime in the existing 2D mode, and runs
  host runtime tests without a QEMU boot.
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
- APK/CMake build: no Android SDK, NDK, Gradle, CMake or `glslangValidator` is installed here. The workflow has been
  added but cannot run until it is pushed to a GitHub repository.
- All on-device results, including PAC behavior, root, SELinux, Mali Vulkan enumeration, AHardwareBuffer import,
  executable mappings, frame rate, boot and memory pressure.
- Hosted-XNU execution on MT8781, iPad mini IPSW/prelink/identity/display/HID bring-up, and Mali graphics transport.

## Current blockers and next actions

1. Create `gemsmp8/OneiPadOS-SM-X110`, push this branch, and let the workflow build APK/runtime artifacts. The connected
   GitHub API can modify repositories but does not expose a create-repository operation; the local `gh` CLI is not
   authenticated. Finish repository creation through the authenticated GitHub browser session, then publish this exact
   branch and run Actions.
2. Install the APK and return the exported report before selecting the host runtime's ARM64/PAC/mapping path.
3. Build a separate iPad mini profile only after selecting a supported iPadOS build and auditing its kernelcache,
   shared cache, device tree, guest product identity, display and HID dependencies.
4. Design the Mali backend against the actual Android Vulkan implementation and buffer/synchronization diagnostics.
   Keep runtime GPU selection on 2D until a hardware triangle, texture sharing, and compositor path are demonstrated.
