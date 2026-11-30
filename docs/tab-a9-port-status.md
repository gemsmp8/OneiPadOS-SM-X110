# SM-X110 port status

Updated 2026-11-30. Development branch: `port/mt6789-sm-x110`, based on upstream OneiOS. Published fork: `gemsmp8/OneiPadOS-SM-X110`.

## SM-X110 hardware report (user-provided device run)

The attached report at `oneipados-sm-x110-diagnostics.txt` is authoritative for the tablet: `mt6789` / MT8781V/NA,
ARM64, Android 16 kernel 6.12.23, 4 KiB pages, at least 39-bit user VA, no PACA, RWX accepted, SIGILL and SIGSEGV
recovery passed, ordinary signal delivery and the old ARM64 return check failed. `/dev/mali0` is read-write; the app
can allocate and CPU-lock an `AHardwareBuffer`; DMA heaps are present but inaccessible in the app context. KernelSU
can grant UID 0 in `u:r:ksu:s0`. At capture time the device had 3.68 GiB physical RAM and about 1.07 GiB
`MemAvailable`; 8 GiB of configured swap is not counted as physical guest RAM. The prior export did not include
Vulkan results, so GPU enumeration/rendering must be rerun with the updated APK.

## Current implementation from those results

- The previous ARM64 test called a bare `RET` and compared unspecified X0 to zero. The new probe emits `ADD X0,X0,#1; RET`,
  calls it with 41, expects 42, flushes the instruction cache, and reports the entry address, mapping/protection errno,
  and actual return. It separates synchronous SIGILL/SIGSEGV recovery from SIGUSR1 delivery, records `si_code`, fault
  address and PC, tests an alternate signal stack, and verifies editing the SIGILL `ucontext` PC to skip one instruction.
- The runtime `--selftest` now checks host/guest page geometry (current guest profile is 4 KiB), the 39-bit VA bound,
  native ARM64 RW-to-RX execution/cache synchronization and AAPCS64 return, thread create/join, shared memfd-backed
  guest RAM, task-factory setup, and seccomp. It explicitly says guest instruction execution and host-to-XNU entry
  were not run without a kernel image. It refuses an arm64e XNU session when shared hardware PAC keys are unavailable;
  no PAC software translator or authenticated-branch rewrite is claimed.
- The APK's complete report now includes a Vulkan suite marker even on native exceptions, an offscreen Vulkan triangle,
  optimal-tiled checker-texture staging/upload/sampling/readback test, and a 30-frame fenced offscreen GPU timing run.
  It also records process UID/EUID. A separate Android Hardware Canvas surface benchmark runs after device checks and is
  appended to the exported/copied report. That Surface FPS is not Vulkan or iPadOS presentation performance.
- The APK can import the ARM64 runtime artifact ZIP, perform a user-UID `xnuhost --selftest` attempt, then request
  KernelSU only to stage files under `/data/local/tmp/oneipados-sm-x110-runtime` and run the same self-test. It does not
  change global SELinux mode or system partitions.

## Implemented in the working tree

- Host detection for `SM-X110` / `gta9wifi` in both xnuhost and `oneios-tool`; conservative defaults select the existing 2D path.
- Read-only shell survey at `tools/probe/tab-a9-probe.sh`.
- Separate Android diagnostic APK project at `diagnostic-app/android/`:
  - Native ARM64 CPU/PAC, VA, page-size, executable-map/return-instruction and signal/exception probes. The initial
    user report is device-tested; the corrected probes below await a new APK/device run.
  - SELinux context/enforcement, `su -c id` on explicit tap, accessible Mali/DRM/dma-heap/udmabuf/KGSL node checks,
    RAM/cgroup/swap/memory-pressure report and `AHardwareBuffer` allocation/CPU-lock test.
  - Vulkan device/extension reporting, external-memory and sync-fd capability queries, plus an offscreen Vulkan triangle,
    optimal-tiled checker-texture staging/readback, and an offscreen GPU timing test. Source is updated; nothing here yet
    proves Android Mali Vulkan execution, AHardwareBuffer import/export, shared GPU buffers, or a display compositor path.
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
- New executable ARM64, corrected signal, app-UID versus KernelSU runtime tests, Vulkan tests, and frame benchmark are
  unbuilt/unverified until the next CI artifact is installed and run. The user-provided report is actual device evidence
  only for the previous APK's results listed above.
- Workflow run `46408742455` (11) successfully provisioned SDK/NDK and Rust, then its host test found an `E0282`
  annotation error for the non-AArch64 self-test branch and a `cargo fmt --check` diff. Both are fixed in the follow-up
  source change. Review also corrected the texture upload barrier's source stage from HOST to TRANSFER before the
  next APK build. The APK and runtime jobs from run 11 are still in progress and target the earlier source commit.
- PACA is absent. The current arm64e guest requirement remains a hard blocker; blindly removing PAC checks or replacing
  authenticated control-flow instructions with NOPs is unsafe. Native non-PAC ARM64 probes do not solve this.
- No Mali Vulkan physical-device/render/readback result is present yet, despite `/dev/mali0` and AHardwareBuffer working.
  External memory report fields are capability queries; AHardwareBuffer Vulkan import/export is not implemented yet.
- No XNU or iPadOS boot, firmware/profile compatibility, SpringBoard, touch-in-guest or iPad GPU pipeline has been
  demonstrated.
- Hosted-XNU execution on MT8781, iPad mini IPSW/prelink/identity/display/HID bring-up, and Mali graphics transport.

## Current blockers and next actions

1. Build and run the updated host tests, APK and ARM64 runtime through GitHub Actions. Install both artifacts and use
   the APK's new import/self-test action; return its exported report including Vulkan outputs.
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
