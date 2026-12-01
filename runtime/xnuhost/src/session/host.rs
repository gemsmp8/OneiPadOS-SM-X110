// SPDX-License-Identifier: MIT
//! main.c's host facts (the page size, the user address space, the counter, pointer authentication) and the selftest.

use xh_core::logi;
#[cfg(all(target_arch = "aarch64", any(target_os = "linux", target_os = "android")))]
use xnuhost_abi::XH_FEATURE_PAC_KEYS_OFF;
use xnuhost_abi::{XH_ABI_VERSION, XH_FEATURE_PAC};

use crate::config::Config;
use crate::{cpu, hostcalls, mem, task};

/// The currently source-built hosted XNU profile uses PAGE_SHIFT=12. Keep the runtime check tied to that profile;
/// a future 16 KiB guest build must change this along with its XNU `PAGE_SHIFT`, not infer it from Android's page size.
const GUEST_PAGE_SIZE: u32 = 4096;

#[cfg(target_arch = "aarch64")]
mod pac {
    use std::arch::asm;

    /// pacia1716: a NOP without PAC.
    pub fn sign(value: u64) -> u64 {
        let mut x17 = value;
        // SAFETY: hint #8 (pacia1716) only changes x17, from x17 and x16; no memory.
        unsafe { asm!("hint #8", inout("x17") x17, in("x16") 0x1234u64, options(nomem, nostack, preserves_flags)) };
        x17
    }

    const PROBE: u64 = 0x0000_0012_3456_7000;

    /// One key set for the kernel and every task: a pointer signed here must come out the same in a forked child (it
    /// would not after an exec, which is why nothing in the tree of xnuhost execs).
    pub fn shared_by_fork() -> bool {
        let mut fds = [0i32; 2];
        // SAFETY: pipe fills the two descriptors.
        if unsafe { libc::pipe(fds.as_mut_ptr()) } != 0 {
            return false;
        }
        let mine = sign(PROBE);
        // SAFETY: the child does only async-signal-safe work (a signature, a write, _exit).
        let pid = unsafe { libc::fork() };
        if pid == 0 {
            let v = sign(PROBE);
            // SAFETY: 8 bytes from v to the pipe, then the child ends without running anything of the parent's.
            unsafe {
                libc::write(fds[1], &v as *const u64 as *const libc::c_void, 8);
                libc::_exit(0);
            }
        }
        let mut theirs = 0u64;
        // SAFETY: closing our write end; reading 8 bytes into theirs; reaping the child.
        let ok = unsafe {
            libc::close(fds[1]);
            let ok =
                pid > 0 && libc::read(fds[0], &mut theirs as *mut u64 as *mut libc::c_void, 8) == 8 && theirs == mine;
            libc::close(fds[0]);
            if pid > 0 {
                libc::waitpid(pid, std::ptr::null_mut(), 0);
            }
            ok
        };
        // Signing must also do something. One signature can be all zero bits by chance (1 in 128 with the 7 signature
        // bits of a 47-bit address space), so several values are tried.
        let signs = (0..16u64).any(|i| sign(PROBE + (i << 12)) != PROBE + (i << 12));
        ok && signs
    }

    /// The same must hold for xnuhost's own threads: the kernel's code runs on the vCPU threads and signs pointers that
    /// every other vCPU and every task authenticates. Linux copies the keys to a new thread, but bionic's pthread start
    /// resets the thread's APIA key (prctl PR_PAC_RESET_KEYS) for programs whose target SDK is 31 or later, which a
    /// static binary is by default. The session lowers the target SDK first; this checks that it worked.
    pub fn shared_by_threads() -> bool {
        std::thread::spawn(|| sign(PROBE)).join().is_ok_and(|theirs| theirs == sign(PROBE))
    }
}

/// The top of the user address space: the largest of the usual sizes with a free page just below it.
#[cfg(all(target_arch = "aarch64", any(target_os = "linux", target_os = "android")))]
fn user_va_bits() -> u32 {
    for bits in [52u32, 48, 47, 42, 39, 36] {
        let want = ((1u64 << bits) - 0x1000_0000) as *mut libc::c_void;
        // SAFETY: a PROT_NONE probe mapping that may not replace anything; unmapped at once.
        let p = unsafe {
            libc::mmap(
                want,
                4096,
                libc::PROT_NONE,
                libc::MAP_PRIVATE | libc::MAP_ANONYMOUS | crate::mem::MAP_FIXED_NOREPLACE,
                -1,
                0,
            )
        };
        if p != libc::MAP_FAILED {
            // SAFETY: the page just mapped.
            unsafe { libc::munmap(p, 4096) };
            if p == want {
                return bits;
            }
        }
    }
    0
}

/// main.c's host_facts: what the hosted kernel is told of this host (XhInfo), and its line.
pub fn host_facts() {
    #[cfg(all(target_arch = "aarch64", any(target_os = "linux", target_os = "android")))]
    {
        const HWCAP_PACA: u64 = 1 << 30;
        const PR_PAC_SET_ENABLED_KEYS: i32 = 60;
        let va_bits = user_va_bits();
        // SAFETY: getauxval has no preconditions.
        let paca = unsafe { libc::getauxval(libc::AT_HWCAP) } & HWCAP_PACA != 0;
        // Seed before the task factory forks, so every task inherits the same software keys and
        // arm64e pointers remain interoperable across the hosted process tree.
        let software_pac_keys = !paca && xh_core::pac::software_keys().is_some();
        let by_fork = paca && pac::shared_by_fork();
        let by_thread = paca && pac::shared_by_threads();
        // SAFETY: a no-op call (no keys named): it only asks whether per-thread key control exists.
        let keys_off = unsafe { libc::prctl(PR_PAC_SET_ENABLED_KEYS, 0, 0, 0, 0) } == 0;
        hostcalls::update_info(|i| {
            i.abi = XH_ABI_VERSION;
            i.host_page_size = xh_core::sys::page_size() as u32;
            i.user_va_bits = va_bits;
            i.timebase_hz = cpu::counter_hz();
            if by_fork && by_thread {
                i.features |= XH_FEATURE_PAC;
            }
            if keys_off {
                i.features |= XH_FEATURE_PAC_KEYS_OFF;
            }
        });
        let info = hostcalls::info();
        logi!(
            "host: software PAC keys={} (kernel CSPRNG, initialized before task factory fork)",
            if software_pac_keys { "ready" } else { "not available" }
        );
        let pac = if !paca {
            "no"
        } else if info.features & XH_FEATURE_PAC != 0 {
            "yes, keys shared across fork and threads"
        } else if !by_fork {
            "present but keys differ after fork"
        } else {
            "present but keys differ between threads"
        };
        logi!(
            "host: page {}, user VA {} bits, counter {} Hz, PAC {}{}",
            info.host_page_size,
            info.user_va_bits,
            info.timebase_hz,
            pac,
            if keys_off { ", per-thread key control" } else { "" }
        );
    }
    #[cfg(not(all(target_arch = "aarch64", any(target_os = "linux", target_os = "android"))))]
    {
        hostcalls::update_info(|i| {
            i.abi = XH_ABI_VERSION;
            i.host_page_size = xh_core::sys::page_size() as u32;
            i.timebase_hz = cpu::counter_hz();
        });
        logi!("host: not AArch64 Linux: the kernel cannot be entered here");
    }
}

/// Emit a tiny A64 function to anonymous RW memory, perform the architecture's data/instruction cache maintenance,
/// switch the page to RX, and call it through AAPCS64. This tests native instruction execution and the W^X transition;
/// it does not pretend to execute the hosted XNU image.
#[cfg(target_arch = "aarch64")]
fn native_wx_probe() -> Result<(u64, usize), String> {
    use std::arch::asm;
    let page = usize::try_from(xh_core::sys::page_size())
        .map_err(|_| "host page size does not fit usize".to_owned())?
        .max(4096);
    // ADD X0,X0,#1; RET. Input x0=41 must return x0=42.
    let words = [0x9100_0400u32, 0xd65f_03c0u32];
    // SAFETY: anonymous private mapping, populated below before it is made executable.
    let mem = unsafe {
        libc::mmap(
            std::ptr::null_mut(),
            page,
            libc::PROT_READ | libc::PROT_WRITE,
            libc::MAP_PRIVATE | libc::MAP_ANONYMOUS,
            -1,
            0,
        )
    };
    if mem == libc::MAP_FAILED {
        return Err(format!("mmap(RW): {}", std::io::Error::last_os_error()));
    }
    // SAFETY: the mapping is writable and large enough for the two A64 instructions.
    unsafe { std::ptr::copy_nonoverlapping(words.as_ptr(), mem.cast::<u32>(), words.len()) };

    // Respect the cache-line sizes and IDC/DIC hints exposed by CTR_EL0. This is the same cache synchronization
    // needed after loading guest text into an executable mapping.
    let ctr: u64;
    // SAFETY: CTR_EL0 is readable at EL0 on the supported Android ARM64 hosts.
    unsafe { asm!("mrs {v}, ctr_el0", v = out(reg) ctr, options(nomem, nostack, preserves_flags)) };
    let start = mem as usize;
    let end = start + words.len() * std::mem::size_of::<u32>();
    if ctr & (1 << 28) == 0 {
        let line = 4usize << ((ctr >> 16) & 0xf);
        let mut p = start & !(line - 1);
        while p < end {
            // SAFETY: clean the host data-cache line containing bytes just written by this thread.
            unsafe { asm!("dc cvau, {p}", p = in(reg) p, options(nostack, preserves_flags)) };
            p += line;
        }
        // SAFETY: orders data-cache clean operations before instruction-cache invalidation.
        unsafe { asm!("dsb ish", options(nostack, preserves_flags)) };
    }
    if ctr & (1 << 29) == 0 {
        let line = 4usize << (ctr & 0xf);
        let mut p = start & !(line - 1);
        while p < end {
            // SAFETY: invalidate the instruction-cache line for the generated function.
            unsafe { asm!("ic ivau, {p}", p = in(reg) p, options(nostack, preserves_flags)) };
            p += line;
        }
        // SAFETY: complete cache maintenance and synchronize subsequent instruction fetch.
        unsafe { asm!("dsb ish\nisb", options(nostack, preserves_flags)) };
    }
    // SAFETY: RX replaces RW (no simultaneous write+execute permission).
    if unsafe { libc::mprotect(mem, page, libc::PROT_READ | libc::PROT_EXEC) } != 0 {
        let e = std::io::Error::last_os_error();
        // SAFETY: mapping is still owned by this function.
        unsafe { libc::munmap(mem, page) };
        return Err(format!("mprotect(RW->RX): {e}"));
    }
    type Probe = extern "C" fn(u64) -> u64;
    // SAFETY: code bytes are the valid A64 function above, the mapping is RX, and its AAPCS64 signature matches.
    let function: Probe = unsafe { std::mem::transmute(mem) };
    let result = function(41);
    let address = mem as usize;
    // SAFETY: the function returned; release the temporary code page.
    unsafe { libc::munmap(mem, page) };
    if result != 42 {
        return Err(format!("AAPCS64 return mismatch at {address:#x}: expected 42, got {result}"));
    }
    Ok((result, address))
}

/// --selftest: what must hold on a phone before anything else is worth trying. The process's exit code: 0 or 1.
pub fn selftest(config: &Config) -> i32 {
    logi!("selftest: xnuhost version={} git={}", env!("CARGO_PKG_VERSION"), env!("ONEIOS_GIT_COMMIT"));
    let info = hostcalls::info();
    let page_compatible = info.host_page_size != 0
        && info.host_page_size <= GUEST_PAGE_SIZE
        && GUEST_PAGE_SIZE % info.host_page_size == 0;
    let pac_available = info.features & XH_FEATURE_PAC != 0;
    let software_pac = if pac_available {
        false
    } else if xh_core::pac::software_keys().is_some() {
        const TRANSLATED_SUBSET: &[u32] = &[
            0xdac1_0000,
            0xdac1_0400,
            0xdac1_0800,
            0xdac1_0c00,
            0xdac1_1000,
            0xdac1_1400,
            0xdac1_1800,
            0xdac1_1c00,
            0xd503_233f,
            0xd503_237f,
            0xd503_23bf,
            0xd503_23ff,
            0xd71f_0800,
            0xd71f_0c00,
            0xd73f_0800,
            0xd73f_0c00,
            0xd65f_0bff,
            0xd65f_0fff,
            0xdac1_43e0,
            0xdac1_47e0,
            0x9ac0_3000, // PACGA x0, x0, x0 (scanner checks its fixed opcode bits)
        ];
        TRANSLATED_SUBSET.iter().all(|word| xh_core::pac::translate_instruction(*word).is_some())
            && xh_core::pac::translate_instruction(0xd503_201f).is_none()
    } else {
        false
    };
    // This verifies that the native key-sharing path or the software marker subset is available. The production
    // Apple arm64e-kernel gate remains hardware-PAC-only until the packaged guest fixture passes on the SM-X110.
    let mut ok = page_compatible && info.user_va_bits >= 39 && (pac_available || software_pac);
    logi!(
        "selftest: page geometry host={} guest={} compatible={}",
        info.host_page_size,
        GUEST_PAGE_SIZE,
        page_compatible
    );
    let pac_status = if pac_available {
        "native shared keys"
    } else if software_pac {
        "software translator subset READY; PACGA translated; run packaged guest fixture; Apple arm64e XNU gate remains closed"
    } else {
        "BLOCKED: no shared hardware PAC keys or software translator keys"
    };
    logi!("selftest: pointer authentication={}", pac_status);
    logi!("selftest: user address space={} bits (requires at least 39)", info.user_va_bits);

    #[cfg(target_arch = "aarch64")]
    let native_code: Result<(u64, usize), String> = native_wx_probe();
    #[cfg(not(target_arch = "aarch64"))]
    let native_code: Result<(u64, usize), String> = Err("runtime binary is not AArch64".to_owned());
    match &native_code {
        Ok((actual, address)) => {
            logi!("selftest: AArch64 W^X/cache/ABI probe=PASS addr={:#x} expected=42 actual={}", address, actual);
        }
        Err(e) => logi!("selftest: AArch64 W^X/cache/ABI probe=FAIL {}", e),
    }
    ok &= native_code.is_ok();

    let thread_probe = std::thread::Builder::new().name("xnuhost-selftest-thread".into()).spawn(|| 0x5848u32);
    let thread_ok = matches!(
        thread_probe.and_then(|t| t.join().map_err(|_| std::io::Error::other("probe thread panicked"))),
        Ok(0x5848)
    );
    logi!("selftest: pthread creation and join={}", if thread_ok { "PASS" } else { "FAIL" });
    ok &= thread_ok;

    let mapped = (|| -> std::io::Result<()> {
        let file = std::fs::File::from(xh_core::fd::memfd(c"xnuhost-selftest", 0)?);
        file.set_len(16384)?;
        // SAFETY: a shared RW mapping exercises the same shared backing object used by hosted guest RAM. The native
        // W^X probe above separately confirms code pages can transition RW to RX without relying on permanent RWX.
        let x = unsafe {
            libc::mmap(
                std::ptr::null_mut(),
                16384,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                std::os::fd::AsRawFd::as_raw_fd(&file),
                0,
            )
        };
        if x == libc::MAP_FAILED {
            return Err(std::io::Error::last_os_error());
        }
        // SAFETY: x is the 16 KiB shared mapping just created in this closure.
        if unsafe { libc::munmap(x, 16384) } != 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(())
    })();
    let error = match &mapped {
        Ok(()) => "yes".to_owned(),
        Err(e) => xh_core::sys::error_text(e),
    };
    logi!("selftest: shared guest-memory backing mmap: {}", error);
    let _map_limit_guard = mem::map_limit();
    ok = ok && mapped.is_ok();
    match mem::create(64 << 20) {
        Ok(()) => {
            logi!("selftest: 64 MiB shared guest-RAM backing creation=PASS");
            match task::init(config) {
                Ok(()) => {
                    logi!(
                        "selftest: task factory started; system-call trapping (seccomp): {}",
                        if task::seccomp() { "PASS" } else { "FAIL" }
                    );
                    ok = ok && task::seccomp();
                    task::shutdown();
                }
                Err(e) => {
                    logi!("selftest: task factory initialization=FAIL detail={}", e);
                    ok = false;
                }
            }
        }
        Err(e) => {
            logi!("selftest: 64 MiB shared guest-RAM backing creation=FAIL detail={}", e);
            ok = false;
        }
    }
    logi!("selftest: guest instruction execution=NOT RUN (native AArch64 host probe is separate); host-to-XNU transition=NOT RUN (no kernel/image supplied to --selftest)");
    logi!(
        "selftest: {}",
        if ok { "this host can run xnuhost" } else { "this host lacks something xnuhost needs (see above)" }
    );
    if ok {
        0
    } else {
        1
    }
}
