// SPDX-License-Identifier: MIT
//! Software PAC reference semantics and marker registry used by xnuhost's selective
//! ARM64e instruction translation. The registry deliberately fails closed when its
//! finite UDF marker space is exhausted.

use std::collections::HashMap;
use std::sync::{Mutex, OnceLock};

const MARKER_BASE: u16 = 0x8000;
const MARKER_COUNT: usize = 0x8000;
struct MarkerRegistry {
    instructions: Vec<u32>,
    slots: HashMap<u32, u16>,
}
static PAC_MARKERS: OnceLock<Mutex<MarkerRegistry>> = OnceLock::new();

/// Reserves an emulation marker for an original guest instruction. Marker UDFs trap
/// even on processors where PAC hint encodings silently act as NOPs.
pub fn rewrite_marker(instruction: u32) -> Option<u32> {
    let registry =
        PAC_MARKERS.get_or_init(|| Mutex::new(MarkerRegistry { instructions: Vec::new(), slots: HashMap::new() }));
    let mut registry = registry.lock().ok()?;
    if let Some(slot) = registry.slots.get(&instruction) {
        return Some(u32::from(*slot));
    }
    if registry.instructions.len() >= MARKER_COUNT {
        return None;
    }
    let marker = u32::from(MARKER_BASE) + registry.instructions.len() as u32;
    let slot = marker as u16;
    registry.instructions.push(instruction);
    registry.slots.insert(instruction, slot);
    Some(marker)
}

/// Resolves only markers previously emitted by `rewrite_marker`; arbitrary UDFs
/// remain guest exceptions.
pub fn original_for_marker(marker: u32) -> Option<u32> {
    let slot = marker.checked_sub(u32::from(MARKER_BASE))?;
    if slot >= MARKER_COUNT as u32 {
        return None;
    }
    PAC_MARKERS.get()?.lock().ok()?.instructions.get(slot as usize).copied()
}

/// True when the word belongs to the reserved selective-translation marker range.
pub fn is_marker(marker: u32) -> bool {
    (u32::from(MARKER_BASE)..u32::from(MARKER_BASE) + MARKER_COUNT as u32).contains(&marker)
        && original_for_marker(marker).is_some()
}

/// Rewrites only recognized PAC operations. Ordinary A64 words are left untouched.
pub fn translate_instruction(word: u32) -> Option<u32> {
    let masked = word & 0xffff_fc00;
    let generic_pac = matches!(
        masked,
        0xdac1_0000 | 0xdac1_0400 | 0xdac1_0800 | 0xdac1_0c00 | 0xdac1_1000 | 0xdac1_1400 | 0xdac1_1800 | 0xdac1_1c00
    );
    let auth_branch = matches!(masked, 0xd71f_0800 | 0xd71f_0c00 | 0xd73f_0800 | 0xd73f_0c00);
    // PACGA is a data-processing instruction, not a PAC hint. It can execute as an ordinary
    // instruction on some non-PAC CPUs, so it must be recognized by its own encoding mask.
    let pacga = word & 0xffe0_fc00 == 0x9ac0_3000;
    (decode_hint(word).is_some() || generic_pac || auth_branch || pacga).then(|| rewrite_marker(word)).flatten()
}

/// Generate one process-wide software key set from the kernel CSPRNG. Failure is
/// explicit; a predictable fallback key would turn this compatibility layer into a
/// silent authentication bypass.
pub fn software_keys() -> Option<Keys> {
    static KEYS: OnceLock<Option<Keys>> = OnceLock::new();
    *KEYS.get_or_init(|| {
        let mut bytes = [0u8; 80];
        let mut at = 0usize;
        while at < bytes.len() {
            // SAFETY: the buffer is writable for the remaining length.
            let n = unsafe { libc::getrandom(bytes[at..].as_mut_ptr().cast(), bytes.len() - at, 0) };
            if n < 0 {
                if std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                return None;
            }
            if n == 0 {
                return None;
            }
            at += n as usize;
        }
        let mut words = [0u64; 10];
        for (i, chunk) in bytes.chunks_exact(8).enumerate() {
            words[i] = u64::from_ne_bytes(chunk.try_into().ok()?);
        }
        Some(Keys {
            ia: [words[0], words[1]],
            ib: [words[2], words[3]],
            da: [words[4], words[5]],
            db: [words[6], words[7]],
            ga: [words[8], words[9]],
        })
    })
}

/// Emulates the supported translated subset and updates guest registers. `Ok(None)`
/// means a normal continuation; `Ok(Some(pc))` is an authenticated return target.
/// Authentication errors are returned to the caller so it can raise a guest fault.
pub fn emulate(word: u32, x: &mut [u64; 31], sp: u64, pc: u64, keys: Keys, va_bits: u8) -> Result<Option<u64>, Error> {
    let rd = (word & 31) as usize;
    if let Some(hint) = decode_hint(word) {
        return match hint {
            Hint::Paciasp => {
                x[30] = sign(x[30], sp, Key::Ia, keys, va_bits)?;
                Ok(None)
            }
            Hint::Pacibsp => {
                x[30] = sign(x[30], sp, Key::Ib, keys, va_bits)?;
                Ok(None)
            }
            Hint::Autiasp => {
                x[30] = authenticate(x[30], sp, Key::Ia, keys, va_bits)?;
                Ok(None)
            }
            Hint::Autibsp => {
                x[30] = authenticate(x[30], sp, Key::Ib, keys, va_bits)?;
                Ok(None)
            }
            Hint::Retaa => Ok(Some(authenticate(x[30], sp, Key::Ia, keys, va_bits)?)),
            Hint::Retab => Ok(Some(authenticate(x[30], sp, Key::Ib, keys, va_bits)?)),
            Hint::Xpaci { rd } | Hint::Xpacd { rd } => {
                if rd != 31 {
                    x[rd as usize] = strip(x[rd as usize], va_bits)?;
                }
                Ok(None)
            }
        };
    }
    let branch = word & 0xffff_fc00;
    if let Some((key, link)) = match branch {
        0xd71f_0800 => Some((Key::Ia, false)),
        0xd71f_0c00 => Some((Key::Ib, false)),
        0xd73f_0800 => Some((Key::Ia, true)),
        0xd73f_0c00 => Some((Key::Ib, true)),
        _ => None,
    } {
        let target_reg = ((word >> 5) & 31) as usize;
        let modifier_reg = (word & 31) as usize;
        let modifier = if modifier_reg == 31 { sp } else { x[modifier_reg] };
        let target = authenticate(if target_reg == 31 { 0 } else { x[target_reg] }, modifier, key, keys, va_bits)?;
        if link {
            x[30] = pc.wrapping_add(4);
        }
        return Ok(Some(target));
    }
    // PACGA uses the architectural generic key and returns a 32-bit code in bits 63:32.
    // Xn==31 reads XZR, while Rm==31 selects SP for this instruction.
    if word & 0xffe0_fc00 == 0x9ac0_3000 {
        let rn = ((word >> 5) & 31) as usize;
        let rm = ((word >> 16) & 31) as usize;
        let address = if rn == 31 { 0 } else { x[rn] };
        let modifier = if rm == 31 { sp } else { x[rm] };
        if rd != 31 {
            x[rd] = pacga(address, modifier, keys);
        }
        return Ok(None);
    }
    let opcode = word & 0xffff_fc00;
    let rn = ((word >> 5) & 31) as usize;
    let key = match opcode {
        0xdac1_0000 | 0xdac1_1000 => Key::Ia,
        0xdac1_0400 | 0xdac1_1400 => Key::Ib,
        0xdac1_0800 | 0xdac1_1800 => Key::Da,
        0xdac1_0c00 | 0xdac1_1c00 => Key::Db,
        _ => return Err(Error::AuthenticationFailed),
    };
    let modifier = if rn == 31 { sp } else { x[rn] };
    if rd == 31 {
        return Ok(None);
    } // XZR destination: the computed result is discarded.
    if opcode & 0x1000 == 0 {
        x[rd] = sign(x[rd], modifier, key, keys, va_bits)?;
    } else {
        x[rd] = authenticate(x[rd], modifier, key, keys, va_bits)?;
    }
    Ok(None)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Key {
    Ia,
    Ib,
    Da,
    Db,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Keys {
    pub ia: [u64; 2],
    pub ib: [u64; 2],
    pub da: [u64; 2],
    pub db: [u64; 2],
    /// APGAKey analogue used only by PACGA translation.
    pub ga: [u64; 2],
}
impl Keys {
    fn get(self, k: Key) -> [u64; 2] {
        match k {
            Key::Ia => self.ia,
            Key::Ib => self.ib,
            Key::Da => self.da,
            Key::Db => self.db,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Error {
    UnsupportedVaBits,
    NonCanonicalPointer,
    AuthenticationFailed,
}

fn canonical(p: u64, b: u8) -> Result<u64, Error> {
    if !(32..=48).contains(&b) {
        return Err(Error::UnsupportedVaBits);
    }
    let mask = (1u64 << b) - 1;
    let low = p & mask;
    let sign = 1u64 << (b - 1);
    let expected = if low & sign != 0 { low | !mask } else { low };
    if p != expected {
        Err(Error::NonCanonicalPointer)
    } else {
        Ok(low)
    }
}
fn canon(low: u64, b: u8) -> u64 {
    let mask = (1u64 << b) - 1;
    if low & (1u64 << (b - 1)) != 0 {
        low | !mask
    } else {
        low
    }
}
fn tag(p: u64, m: u64, k: [u64; 2], b: u8) -> Result<u16, Error> {
    let low = canonical(p, b)?;
    Ok(siphash24(k, &[low, m, u64::from(b), 0x4152_4d36_3465_5041]).rotate_left(17) as u16)
}
/// Signs a canonical pointer, placing a 16-bit software tag in bits va_bits..63.
pub fn sign(p: u64, m: u64, key: Key, keys: Keys, b: u8) -> Result<u64, Error> {
    let low = canonical(p, b)?;
    Ok(low | (u64::from(tag(p, m, keys.get(key), b)?) << b))
}
/// Authenticates and strips a pointer. Bad tags return an error; they are never silently accepted.
pub fn authenticate(s: u64, m: u64, key: Key, keys: Keys, b: u8) -> Result<u64, Error> {
    if !(32..=48).contains(&b) {
        return Err(Error::UnsupportedVaBits);
    }
    let low = s & ((1u64 << b) - 1);
    let p = canon(low, b);
    if (s >> b) as u16 != tag(p, m, keys.get(key), b)? {
        return Err(Error::AuthenticationFailed);
    }
    Ok(p)
}
/// XPACI/XPACD semantics: strip without authentication. Never substitute this for AUT*.
pub fn strip(s: u64, b: u8) -> Result<u64, Error> {
    if !(32..=48).contains(&b) {
        return Err(Error::UnsupportedVaBits);
    }
    Ok(canon(s & ((1u64 << b) - 1), b))
}

/// Computes PACGA's software-defined generic authentication code. The translated guest
/// uses one process-wide secret generic key; this is intentionally distinct from IA/IB/DA/DB.
pub fn pacga(address: u64, modifier: u64, keys: Keys) -> u64 {
    let code = siphash24(keys.ga, &[address, modifier, 0x5041_4347_4100_0001]) as u32;
    u64::from(code) << 32
}

/// Register effects for PACIASP/AUTIASP, BRAA/BLRAA and RETAA forms.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Flow {
    pub x30: u64,
    pub pc: u64,
}
impl Flow {
    pub fn sign_lr(&mut self, sp: u64, key: Key, keys: Keys, b: u8) -> Result<(), Error> {
        self.x30 = sign(self.x30, sp, key, keys, b)?;
        Ok(())
    }
    pub fn auth_lr(&mut self, sp: u64, key: Key, keys: Keys, b: u8) -> Result<(), Error> {
        self.x30 = authenticate(self.x30, sp, key, keys, b)?;
        Ok(())
    }
    pub fn auth_branch(
        &mut self,
        target: u64,
        modifier: u64,
        link: bool,
        key: Key,
        keys: Keys,
        b: u8,
    ) -> Result<(), Error> {
        let target = authenticate(target, modifier, key, keys, b)?;
        if link {
            self.x30 = self.pc.wrapping_add(4)
        }
        self.pc = target;
        Ok(())
    }
    pub fn auth_return(&mut self, sp: u64, key: Key, keys: Keys, b: u8) -> Result<(), Error> {
        self.pc = authenticate(self.x30, sp, key, keys, b)?;
        Ok(())
    }
}

/// Exact fixed-form hint instructions recognized by the first scanner subset; no rewriting is performed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Hint {
    Paciasp,
    Autiasp,
    Pacibsp,
    Autibsp,
    Retaa,
    Retab,
    Xpaci { rd: u8 },
    Xpacd { rd: u8 },
}
pub fn decode_hint(w: u32) -> Option<Hint> {
    Some(match w {
        0xd503_233f => Hint::Paciasp,
        0xd503_23bf => Hint::Autiasp,
        0xd503_237f => Hint::Pacibsp,
        0xd503_23ff => Hint::Autibsp,
        0xd65f_0bff => Hint::Retaa,
        0xd65f_0fff => Hint::Retab,
        _ if w & 0xffff_ffe0 == 0xdac1_43e0 => Hint::Xpaci { rd: (w & 31) as u8 },
        _ if w & 0xffff_ffe0 == 0xdac1_47e0 => Hint::Xpacd { rd: (w & 31) as u8 },
        _ => return None,
    })
}

fn siphash24(key: [u64; 2], words: &[u64]) -> u64 {
    fn round(v: &mut (u64, u64, u64, u64)) {
        let (a, b, c, d) = *v;
        let a = a.wrapping_add(b);
        let b = b.rotate_left(13) ^ a;
        let a = a.rotate_left(32);
        let c = c.wrapping_add(d);
        let d = d.rotate_left(16) ^ c;
        let a = a.wrapping_add(d);
        let d = d.rotate_left(21) ^ a;
        let c = c.wrapping_add(b);
        let b = b.rotate_left(17) ^ c;
        let c = c.rotate_left(32);
        *v = (a, b, c, d)
    }
    let (mut a, mut b, mut c, mut d) = (
        0x736f6d6570736575 ^ key[0],
        0x646f72616e646f6d ^ key[1],
        0x6c7967656e657261 ^ key[0],
        0x7465646279746573 ^ key[1],
    );
    for w in words {
        d ^= *w;
        let mut v = (a, b, c, d);
        round(&mut v);
        round(&mut v);
        (a, b, c, d) = v;
        a ^= *w
    }
    let last = ((words.len() as u64 * 8) & 0xff) << 56;
    d ^= last;
    let mut v = (a, b, c, d);
    round(&mut v);
    round(&mut v);
    (a, b, c, d) = v;
    a ^= last;
    c ^= 0xff;
    let mut v = (a, b, c, d);
    for _ in 0..4 {
        round(&mut v)
    }
    v.0 ^ v.1 ^ v.2 ^ v.3
}

#[cfg(test)]
mod tests {
    use super::*;
    const K: Keys = Keys {
        ia: [0x0123456789abcdef, 0xfedcba9876543210],
        ib: [0x1111222233334444, 0x5555666677778888],
        da: [0xaaaabbbbccccdddd, 0xeeeeffff00001111],
        db: [0x1020304050607080, 0x90a0b0c0d0e0f001],
        ga: [0x13579bdf2468ace0, 0xfedcba9876543210],
    };
    #[test]
    fn authentication_rejects_bad_pointer_key_and_modifier() {
        let p = 0x0000123456789000;
        let s = sign(p, 0x7fff0000, Key::Ia, K, 48).unwrap();
        assert_ne!(s, p);
        assert_eq!(authenticate(s, 0x7fff0000, Key::Ia, K, 48), Ok(p));
        assert_eq!(strip(s, 48), Ok(p));
        assert_eq!(authenticate(s, 0x7ffe0000, Key::Ia, K, 48), Err(Error::AuthenticationFailed));
        assert_eq!(authenticate(s, 0x7fff0000, Key::Ib, K, 48), Err(Error::AuthenticationFailed));
        assert_eq!(authenticate(s ^ 0x1000, 0x7fff0000, Key::Ia, K, 48), Err(Error::AuthenticationFailed));
        assert_eq!(authenticate(s ^ (1 << 48), 0x7fff0000, Key::Ia, K, 48), Err(Error::AuthenticationFailed));
        assert_eq!(sign(0x0001123456789000, 0, Key::Ia, K, 48), Err(Error::NonCanonicalPointer));
    }
    #[test]
    fn high_kernel_pointer_round_trip() {
        let p = 0xfffffff012345000;
        let s = sign(p, 0xfffffff000001000, Key::Ib, K, 48).unwrap();
        assert_eq!(authenticate(s, 0xfffffff000001000, Key::Ib, K, 48), Ok(p))
    }
    #[test]
    fn stack_return_and_modifier_failure() {
        let sp = 0x00007fff12348000;
        let ret = 0x0000123456789000;
        let mut f = Flow { x30: ret, pc: 0 };
        f.sign_lr(sp, Key::Ia, K, 48).unwrap();
        f.auth_return(sp, Key::Ia, K, 48).unwrap();
        assert_eq!(f.pc, ret);
        let mut bad = Flow { x30: sign(ret, sp, Key::Ia, K, 48).unwrap(), pc: 0 };
        assert_eq!(bad.auth_return(sp + 16, Key::Ia, K, 48), Err(Error::AuthenticationFailed))
    }
    #[test]
    fn authenticated_call_sets_link_and_branch_pc() {
        let p = 0x000012345678a000;
        let m = 0x1234;
        let s = sign(p, m, Key::Ib, K, 48).unwrap();
        let mut f = Flow { x30: 0, pc: 0x4000 };
        f.auth_branch(s, m, true, Key::Ib, K, 48).unwrap();
        assert_eq!((f.pc, f.x30), (p, 0x4004));
    }
    #[test]
    fn scans_fixed_hint_forms() {
        assert_eq!(decode_hint(0xd503233f), Some(Hint::Paciasp));
        assert_eq!(decode_hint(0xd50323bf), Some(Hint::Autiasp));
        assert_eq!(decode_hint(0xd503237f), Some(Hint::Pacibsp));
        assert_eq!(decode_hint(0xd50323ff), Some(Hint::Autibsp));
        assert_eq!(decode_hint(0xd65f0bff), Some(Hint::Retaa));
        assert_eq!(decode_hint(0xd65f0fff), Some(Hint::Retab));
        assert_eq!(decode_hint(0xdac143e7), Some(Hint::Xpaci { rd: 7 }));
        assert_eq!(decode_hint(0xdac147e7), Some(Hint::Xpacd { rd: 7 }));
        assert_eq!(decode_hint(0xd503201f), None)
    }

    #[test]
    fn pacga_is_selectively_translated_and_uses_its_generic_key() {
        // PACGA x2, x0, x1. The source fields are variable; fixed bits are 0x9ac03000.
        let word = 0x9ac1_3002;
        assert_eq!(word & 0xffe0_fc00, 0x9ac0_3000);
        let marker = translate_instruction(word).expect("PACGA must be rewritten before guest entry");
        assert!(is_marker(marker));
        assert_eq!(original_for_marker(marker), Some(word));
        assert_eq!(translate_instruction(0xd503_201f), None);

        let mut x = [0u64; 31];
        x[0] = 0x1234_5678_9abc_def0;
        x[1] = 0x0fed_cba9_8765_4321;
        assert_eq!(emulate(word, &mut x, 0x7000, 0x5000, K, 48), Ok(None));
        let code = x[2];
        assert_ne!(code, 0);
        assert_eq!(code as u32, 0);
        assert_eq!(code, pacga(x[0], x[1], K));

        x[1] ^= 1;
        assert_eq!(emulate(word, &mut x, 0x7000, 0x5004, K, 48), Ok(None));
        assert_ne!(x[2], code);
        assert_eq!(x[2] as u32, 0);

        // Rm=31 means SP. Xn=31 reads XZR, and Rd=31 discards the result.
        let sp_form = 0x9adf_3002; // PACGA x2, x0, SP
        assert_eq!(emulate(sp_form, &mut x, 0x7000, 0x5008, K, 48), Ok(None));
        assert_eq!(x[2], pacga(x[0], 0x7000, K));
        let xzr_source = 0x9ac1_33e2; // PACGA x2, XZR, x1
        assert_eq!(emulate(xzr_source, &mut x, 0x7000, 0x500c, K, 48), Ok(None));
        assert_eq!(x[2], pacga(0, x[1], K));
        let xzr_destination = 0x9ac1_33ff; // PACGA XZR, XZR, x1
        let discarded = x[2];
        assert_eq!(emulate(xzr_destination, &mut x, 0x7000, 0x5010, K, 48), Ok(None));
        assert_eq!(x[2], discarded);
    }

    #[test]
    fn instruction_subset_signs_authenticates_and_rejects_bad_pointer() {
        let mut x = [0u64; 31];
        x[0] = 0x1234_5678_9000;
        x[1] = 0x7fff_0000;
        // PACIA x0, x1; AUTIA x0, x1.
        assert_eq!(emulate(0xdac1_0020, &mut x, 0x7000, 0x5000, K, 48), Ok(None));
        let signed = x[0];
        assert_ne!(signed, 0x1234_5678_9000);
        assert_eq!(emulate(0xdac1_1020, &mut x, 0x7000, 0x5004, K, 48), Ok(None));
        assert_eq!(x[0], 0x1234_5678_9000);
        x[0] = signed ^ (1 << 48);
        assert_eq!(emulate(0xdac1_1020, &mut x, 0x7000, 0x5008, K, 48), Err(Error::AuthenticationFailed));
    }

    #[test]
    fn executable_rewrite_has_a_resolvable_trap_marker() {
        let original = 0xd503_233f; // paciasp
        let marker = translate_instruction(original).expect("PACIASP is selectively translated");
        assert!(is_marker(marker));
        assert_eq!(original_for_marker(marker), Some(original));
        assert_eq!(translate_instruction(0xd503_201f), None); // ordinary NOP remains native
    }

    #[test]
    fn authenticated_link_branch_and_retaa_preserve_guest_pc_and_lr() {
        let target = 0x1234_5678_9000;
        let modifier = 0x7fff_0000;
        let mut x = [0u64; 31];
        x[9] = sign(target, modifier, Key::Ia, K, 48).unwrap();
        x[1] = modifier;
        assert_eq!(emulate(0xd73f_0921, &mut x, 0x7000, 0x4000, K, 48), Ok(Some(target)));
        assert_eq!(x[30], 0x4004);
        x[30] = sign(0x4004, 0x7000, Key::Ia, K, 48).unwrap();
        assert_eq!(emulate(0xd65f_0bff, &mut x, 0x7000, target, K, 48), Ok(Some(0x4004)));
        x[9] ^= 1 << 48;
        assert_eq!(emulate(0xd73f_0921, &mut x, 0x7000, 0x4000, K, 48), Err(Error::AuthenticationFailed));
    }
}
