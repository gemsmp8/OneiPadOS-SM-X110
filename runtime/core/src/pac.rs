// SPDX-License-Identifier: MIT
//! Reference semantics for a selective ARM64e translator. This is NOT a translator and
//! its 16-bit SipHash tags are software-only, not hardware PAC bits. Keep the arm64e
//! runtime gate closed until instruction rewriting and execution are integrated.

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
        next_pc: u64,
        key: Key,
        keys: Keys,
        b: u8,
    ) -> Result<(), Error> {
        let target = authenticate(target, modifier, key, keys, b)?;
        if link {
            self.x30 = next_pc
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
        let mut f = Flow { x30: 0, pc: 0 };
        f.auth_branch(s, m, true, 0x4004, Key::Ib, K, 48).unwrap();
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
}
