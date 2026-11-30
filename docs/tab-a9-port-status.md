# SM-X110 port status

Updated 2026-11-30. Development branch: `port/mt6789-sm-x110`; published fork:
`gemsmp8/OneiPadOS-SM-X110`.

## Authoritative device report

The user-provided APK report confirms Galaxy Tab A9 SM-X110, MT6789 / MT8781V/NA, ARM64,
Android 16 kernel 6.12.23, 4 KiB host pages, user VA of at least 39 bits, no visible PACA,
RWX mappings accepted, and SIGILL/SIGSEGV recovery. The old ARM64 return test and signal
delivery test failed due to flaws in their original probe designs; the updated executable
return and signal probes are compiled but still need a device retest.

KernelSU root is available at UID 0 in `u:r:ksu:s0`. `/dev/mali0` is read-write and
AHardwareBuffer allocation/CPU locking passed. DMA heaps are present but inaccessible to
the ordinary app. The report showed 3.68 GiB physical RAM, about 1.07 GiB MemAvailable,
and configured swap; swap is not counted as guest physical RAM.

## Implemented

- Host detection for SM-X110 / gta9wifi in xnuhost and oneios-tool, with the conservative
  existing 2D graphics path.
- Device probes for ARM64 AAPCS return values, instruction-cache flush, RW-to-RX transition,
  signals and alternate stacks, signal-context PC changes, VA reservation, page-size and
  process identity. Diagnostic messages include fault addresses and relevant error values.
- Runtime `--selftest` for native ARM64 memory execution, thread creation, shared memfd memory,
  host/guest page geometry, 39-bit VA reservation, task-factory setup and seccomp. It explicitly
  reports guest instructions and host-to-XNU entry as not run without a guest kernel.
- APK report includes Vulkan device/extension queries, offscreen triangle, checker texture
  sampling/readback, a fenced offscreen timing benchmark, and Android Surface rendering
  measurements. These are diagnostic code paths only until run on the tablet.
- APK can import the ARM64 runtime ZIP and invoke its self-test as the app UID or through
  KernelSU, staging under `/data/local/tmp/oneipados-sm-x110-runtime`. It does not change
  global SELinux or critical partitions.
- GitHub Actions provisions Rust, Android SDK/NDK and Gradle. Android builds require an
  explicit SDK license input; the user has accepted the terms.

## CI verified

GitHub Actions run [#15](https://github.com/gemsmp8/OneiPadOS-SM-X110/actions/runs/46410837726)
built commit `e6e75ac35fc7034730f234dd57740dc8037f804f`. All three jobs succeeded:
host Rust tests, ARM64 Android hosted-runtime package (2D baseline), and diagnostic APK.
This is CI compilation/testing only; no hosted XNU guest, Vulkan rendering, or Mali display
path has been device-verified.

- Diagnostic APK artifact ID `15375015538`, SHA-256
  `8699fa10ed36575c7403c8f1f216bd11d809cb9c74a3f16f45803c852c5263f6`.
- ARM64 runtime artifact ID `15373899983`, SHA-256
  `7961944d60e9dc7d157041f1764cc8f0d7846d987a803d5e597da47fe850ba6f`.
- Both artifacts expire 2027-02-28.

The run before this, #13, exposed a `u64` to `usize` conversion error for Android page-size
system calls. The checked conversion was added in commit #14 and compiled successfully in #15.

## Not yet verified / blockers

- The updated APK has not been rerun on the tablet. Its report must be returned to confirm
  corrected CPU probes, Vulkan enumeration/rendering/readback and runtime self-test output.
- Hardware PACA is not exposed. No software PAC translator or authenticated branch rewrite
  is implemented. The runtime refuses arm64e sessions without compatible PAC support; PAC
  instructions are not replaced with NOPs.
- Vulkan tests are not evidence of Mali execution until the device report records results.
  AHardwareBuffer Vulkan import/export, shared GPU buffers, external synchronization integration
  and the guest display compositor are not implemented.
- No XNU/iPadOS guest boot, launchd, SpringBoard, genuine iPad firmware profile, or iPadOS
  GPU pipeline has been demonstrated. The current guest page geometry is 4 KiB; a 16 KiB guest
  needs compatible host mapping support before use.
- At the reported 1.07 GiB available RAM, a large guest allocation may not be sustainable.
  Current planning uses physical available memory and does not treat swap as RAM.
- PanVK inspection found a custom Winlator/kbase Vulkan driver rather than an integrated guest
  Metal/display backend; keep stock Android Vulkan as the first diagnostic target.

## Next steps

1. Install the APK and runtime from run #15, run diagnostics, import the runtime and execute
   its self-test, then return the exported report.
2. Fix probe issues revealed by the new on-device report; do not claim GPU acceleration until
   triangle, texture readback, synchronization and presentation are observed on device.
3. Continue XNU/firmware compatibility investigation after the runtime self-test establishes
   the host-side boundary. Keep arm64e unsupported until authenticated control flow is handled.
4. Implement a Mali shared-buffer/display transport only after checking the stock driver’s actual
   external-memory and synchronization capabilities.

## Relevant commits

- `7dfe3f6a54888628107b9c95aeb7c1ece48a3b9b`
- `5c9dcaa1f1c649b5af98943aea02d8f3a569539e`
- `e6e75ac35fc7034730f234dd57740dc8037f804f`
