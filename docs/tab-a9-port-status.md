# SM-X110 port status

Updated 2026-11-30. Development branch: `port/mt6789-sm-x110`; published fork:
`gemsmp8/OneiPadOS-SM-X110`.

## Device-verified on the Galaxy Tab A9

The user's latest diagnostic report is authoritative. On SM-X110 / MT6789 (MT8781V/NA),
Android 16 kernel 6.12.23:

- Native ARM64 code, RW-to-RX transition, calling convention, SIGILL/SIGSEGV recovery,
  SIGILL context modification, alternate signal stack, SIGUSR1 delivery and a 256 MiB
  address-space reservation all passed.
- KernelSU root execution passed. xnuhost started; pthread creation/join, 64 MiB shared
  guest-RAM backing, task-factory initialization and seccomp trapping passed.
- Host page size is 4096 bytes; user VA is at least 39 bits. PACA is absent.
- AHardwareBuffer allocation/CPU lock and read-write access to `/dev/mali0` passed.
  Android hardware Canvas presentation measured 62.7 FPS.
- The report did not include Vulkan triangle, texture readback or Vulkan benchmark results.
  The Canvas measurement is not a Vulkan or iPadOS GPU result.
- Available physical RAM was about 1.18 GiB during this run. Configured swap is not treated
  as physical guest memory.
- The earlier runtime self-test raised `vm.max_map_count` from 65530 to 1048576 and left it
  changed. The current branch adds scoped restoration; restoration on the tablet still needs
  to be confirmed with the updated runtime.

## Implemented in this stage

- Added `xh_core::pac`, a software reference model using independent IA/IB/DA/DB keys,
  a keyed 16-bit tag, modifier-bound sign/authentication, and canonical pointer validation.
  It models stack LR signing/authentication, authenticated branches/calls and authenticated
  returns. Fixed-form scanning recognizes PACIASP/AUTIASP, PACIBSP/AUTIBSP, RETAA/RETAB,
  XPACI and XPACD encodings.
- Unit tests reject modified pointers, wrong keys and wrong modifiers; verify high kernel
  pointer round trips, authenticated-call link semantics and the recognized hint encodings.
  CI run #20 passed these tests.
- This is a software semantics model, not a translator. It does not rewrite or execute
  arm64e guest instructions. PACIA/AUTIA variants, BRAA/BRAB/BLRAA/BLRAB opcode decoding,
  chained fixups, data-pointer signing, and exception-driven guest register/PC integration
  remain unsupported. The runtime still refuses an arm64e guest when hardware PAC is absent.
- `vm.max_map_count` is now raised under a guard and restored on normal return if it still
  has the value set by xnuhost. The guard avoids overwriting a later administrator change.
- GitHub Actions now builds the APK and ARM64 runtime on code pushes to this port branch.

## CI verified

Run [#20](https://github.com/gemsmp8/OneiPadOS-SM-X110/actions/runs/46424067509)
succeeded on commit `847068378d3a883c5024568a3200f42629dd0a77`. Host Rust tests and lints,
the Android-targeted runtime checks, ARM64 runtime packaging and diagnostic APK assembly
passed. No QEMU was used. This is CI evidence, not tablet execution of guest instructions.

- [Diagnostic APK ZIP](https://github.com/gemsmp8/OneiPadOS-SM-X110/actions/runs/46424067509/artifacts/15380257676) — SHA-256:
  `a8bea19c8d7230a0f939e4010325fc1f49a92afa8731cc7a38b8bc290d4874ba`.
- [ARM64 hosted runtime ZIP](https://github.com/gemsmp8/OneiPadOS-SM-X110/actions/runs/46424067509/artifacts/15379894485) — SHA-256:
  `6a4c88d62915944b3f463c06b7749a1cf3584eea87853b9e3fcb840c234dd727`.
- Both artifacts expire 2027-02-28.

The diagnostic APK's native suite includes Vulkan device/extension enumeration, offscreen
triangle rendering, checker-texture sampling/readback and fenced offscreen timing. The latest
tablet report did not include those results. The suite has not been demonstrated on the SM-X110.

## Not yet verified / blockers

- Guest ARM64 instruction execution and host-to-XNU entry have not been tested. The current
  runtime self-test explicitly reports these as not run without a kernel/image.
- The software PAC model has no instruction execution or text-rewrite backend. Do not treat it
  as ARM64e compatibility; retain the PAC gate.
- The source-built guest profile currently assumes 4 KiB pages. A 16 KiB Apple guest mapping
  strategy is not established.
- No genuine iOS/iPadOS kernel boot, launchd, SpringBoard, firmware profile, or native app
  launch has occurred on this tablet.
- No Vulkan triangle or texture result, AHardwareBuffer Vulkan import/export, GPU display
  presentation, shared guest GPU buffer, or Mali Metal transport has been verified.
- 62.7 FPS is Android hardware Canvas only. It does not demonstrate Vulkan, Metal, or
  iPadOS compositing.
- The runtime's low-memory policy still needs a device run under normal Android pressure.

## Device retest

1. Download and extract the two artifact ZIPs above. Install the APK with
   `adb install -r app-debug.apk`.
2. In the app, select **Run device checks**. Wait for the complete report, including
   `Vulkan diagnostic suite: END`, then copy or export the report. Expected GPU lines include
   `Vulkan device=`, `Vulkan triangle:`, `Vulkan texture render:`, and
   `Vulkan offscreen GPU benchmark:`. Record explicit FAIL lines too.
3. Import the runtime ZIP in the app and run the KernelSU self-test. Confirm it continues to
   say guest instruction execution and host-to-XNU transition were not run. Compare
   `vm.max_map_count` before and after the self-test; the expected restored value is the
   original value (previously 65530).
4. Return the exported report and any xnuhost log/crash output.

## Next implementation steps

1. Add a real selective instruction-rewrite/dispatch backend and executable guest-path fixtures
   before changing the arm64e gate.
2. Exercise Vulkan results on device; then implement actual AHardwareBuffer import/export and
   synchronization only against extensions the Mali driver reports.
3. Design the guest page-table/mapping split for the selected Apple firmware page geometry.
4. Only after controlled guest instruction tests pass, attempt a genuine iOS 16.5 XNU boot.

## Relevant commits

- `847068378d3a883c5024568a3200f42629dd0a77` — PAC call semantics and lint fix.
- `6fde847f36169a4f4a486b7585cd4f60bec5dab0` — scoped PAC model, map-limit guard and artifact workflow.
- `e6e75ac35fc7034730f234dd57740dc8037f804f` — source built in successful run #15.
