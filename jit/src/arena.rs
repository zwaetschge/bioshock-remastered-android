//! Strict W^X executable code arena (Android 10-15 SELinux & 16 KiB page safe)
//! and lock-free probe-0 compiled-function lookup table keyed by 32-bit guest VA.

use crate::cpu::AcJitFn;
use std::collections::HashMap;
use std::ptr;
use std::sync::atomic::{AtomicPtr, AtomicU32, Ordering};
use std::sync::Mutex;

pub const CACHE_SLOTS: usize = 1 << 18; // 262,144 slots (~4 MiB)
pub const CACHE_MASK: usize = CACHE_SLOTS - 1;
const CHUNK_SIZE: usize = 4 * 1024 * 1024; // 4 MiB W^X slabs

#[repr(C)]
struct Slot {
    target: AtomicU32,
    _pad: u32,
    fn_ptr: AtomicPtr<u8>,
}

const _: () = {
    assert!(core::mem::size_of::<Slot>() == 16);
    assert!(core::mem::offset_of!(Slot, target) == 0);
    assert!(core::mem::offset_of!(Slot, fn_ptr) == 8);
};

pub struct CodeTable {
    slots: Box<[Slot]>,
    fallback: Mutex<HashMap<u32, AcJitFn>>,
}

impl CodeTable {
    pub fn new() -> Self {
        let mut v = Vec::with_capacity(CACHE_SLOTS);
        for _ in 0..CACHE_SLOTS {
            v.push(Slot {
                target: AtomicU32::new(0),
                _pad: 0,
                fn_ptr: AtomicPtr::new(ptr::null_mut()),
            });
        }
        Self {
            slots: v.into_boxed_slice(),
            fallback: Mutex::new(HashMap::new()),
        }
    }

    #[inline(always)]
    pub fn slots_ptr(&self) -> *const u8 {
        self.slots.as_ptr() as *const u8
    }

    #[inline(always)]
    fn hash(target: u32) -> usize {
        ((target.wrapping_mul(0x9E37_79B1)) >> 14) as usize & CACHE_MASK
    }

    #[inline(always)]
    pub fn get(&self, target: u32) -> Option<AcJitFn> {
        if target == 0 {
            return None;
        }
        let h = Self::hash(target);
        let slot0 = unsafe { self.slots.get_unchecked(h) };
        let k0 = slot0.target.load(Ordering::Relaxed);
        if k0 == target {
            let p = slot0.fn_ptr.load(Ordering::Acquire);
            if !p.is_null() {
                return Some(unsafe { core::mem::transmute::<*mut u8, AcJitFn>(p) });
            }
        } else if k0 == 0 {
            return None;
        }
        self.get_slow(target, h)
    }

    #[cold]
    #[inline(never)]
    fn get_slow(&self, target: u32, h: usize) -> Option<AcJitFn> {
        for probe in 1..8 {
            let slot = &self.slots[(h + probe) & CACHE_MASK];
            let k = slot.target.load(Ordering::Relaxed);
            if k == target {
                let p = slot.fn_ptr.load(Ordering::Acquire);
                if !p.is_null() {
                    return Some(unsafe { core::mem::transmute::<*mut u8, AcJitFn>(p) });
                }
            } else if k == 0 {
                return None;
            }
        }
        self.fallback.lock().unwrap().get(&target).copied()
    }

    /// Diagnostics: the entry with the highest host address at or below `host_pc`
    /// (guest VA, host start). Lock-free except for a `try_lock` of the fallback map.
    pub fn nearest_below(&self, host_pc: usize) -> Option<(u32, usize)> {
        let mut best: Option<(u32, usize)> = None;
        let mut consider = |va: u32, p: usize| {
            if p != 0 && p <= host_pc && best.map_or(true, |(_, b)| p > b) {
                best = Some((va, p));
            }
        };
        for slot in self.slots.iter() {
            let va = slot.target.load(Ordering::Relaxed);
            if va != 0 {
                consider(va, slot.fn_ptr.load(Ordering::Relaxed) as usize);
            }
        }
        if let Ok(map) = self.fallback.try_lock() {
            for (va, f) in map.iter() {
                consider(*va, *f as usize);
            }
        }
        best
    }

    pub fn insert(&self, target: u32, func: AcJitFn) {
        if target == 0 {
            return;
        }
        let ptr_val = func as *mut u8;
        let h = Self::hash(target);
        for probe in 0..8 {
            let slot = &self.slots[(h + probe) & CACHE_MASK];
            let cur = slot.target.load(Ordering::Relaxed);
            if cur == target {
                slot.fn_ptr.store(ptr_val, Ordering::Release);
                return;
            }
            if cur == 0
                && slot
                    .target
                    .compare_exchange(0, target, Ordering::AcqRel, Ordering::Relaxed)
                    .is_ok()
            {
                slot.fn_ptr.store(ptr_val, Ordering::Release);
                return;
            }
        }
        self.fallback.lock().unwrap().insert(target, func);
    }
}

struct Slab {
    rx_base: *mut u8,
    rw_base: *mut u8, // distinct RW alias (memfd dual-map), or == rx_base (RWX / page-aligned fallback)
    len: usize,
    used: usize,
    needs_mprotect: bool,
}
unsafe impl Send for Slab {}

/// Thread-safe executable code arena safe under concurrent multi-core execution:
/// 1. Prefers strict W^X `memfd_create` dual-mapping (permanent RX + permanent RW aliases: zero mprotect).
/// 2. Falls back to anonymous RWX mapping if SELinux denies `memfd` execute (zero mprotect).
/// 3. Final fallback uses page-isolated `mprotect` (never strips PROT_EXEC from already-published pages).
pub struct WxArena {
    slabs: Mutex<Vec<Slab>>,
    page_size: usize,
}

impl WxArena {
    pub fn new() -> Self {
        let ps = unsafe { libc::sysconf(libc::_SC_PAGESIZE) };
        let page_size = if ps > 0 { ps as usize } else { 4096 };
        Self {
            slabs: Mutex::new(Vec::new()),
            page_size,
        }
    }

    fn try_alloc_memfd_dual(&self, size: usize) -> Option<Slab> {
        #[cfg(any(target_os = "linux", target_os = "android"))]
        unsafe {
            let name = b"acjit\0";
            let fd = libc::syscall(libc::SYS_memfd_create, name.as_ptr(), 1usize /* MFD_CLOEXEC */) as libc::c_int;
            if fd < 0 {
                return None;
            }
            if libc::ftruncate(fd, size as libc::off_t) != 0 {
                libc::close(fd);
                return None;
            }
            let rx = libc::mmap(
                ptr::null_mut(),
                size,
                libc::PROT_READ | libc::PROT_EXEC,
                libc::MAP_SHARED,
                fd,
                0,
            );
            if rx == libc::MAP_FAILED {
                libc::close(fd);
                return None;
            }
            let rw = libc::mmap(
                ptr::null_mut(),
                size,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd,
                0,
            );
            libc::close(fd);
            if rw == libc::MAP_FAILED {
                libc::munmap(rx, size);
                return None;
            }
            Some(Slab {
                rx_base: rx as *mut u8,
                rw_base: rw as *mut u8,
                len: size,
                used: 0,
                needs_mprotect: false,
            })
        }
        #[cfg(not(any(target_os = "linux", target_os = "android")))]
        {
            let _ = size;
            None
        }
    }

    fn alloc_slab(&self, min_size: usize) -> Result<Slab, String> {
        let size = (min_size.max(CHUNK_SIZE) + self.page_size - 1) & !(self.page_size - 1);
        if let Some(slab) = self.try_alloc_memfd_dual(size) {
            return Ok(slab);
        }
        let rwx = unsafe {
            libc::mmap(
                ptr::null_mut(),
                size,
                libc::PROT_READ | libc::PROT_WRITE | libc::PROT_EXEC,
                libc::MAP_PRIVATE | libc::MAP_ANONYMOUS,
                -1,
                0,
            )
        };
        if rwx != libc::MAP_FAILED {
            return Ok(Slab {
                rx_base: rwx as *mut u8,
                rw_base: rwx as *mut u8,
                len: size,
                used: 0,
                needs_mprotect: false,
            });
        }
        let p = unsafe {
            libc::mmap(
                ptr::null_mut(),
                size,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_PRIVATE | libc::MAP_ANONYMOUS,
                -1,
                0,
            )
        };
        if p == libc::MAP_FAILED {
            return Err(format!("mmap W^X slab failed (size={size})"));
        }
        Ok(Slab {
            rx_base: p as *mut u8,
            rw_base: p as *mut u8,
            len: size,
            used: 0,
            needs_mprotect: true,
        })
    }

    /// Emit machine code bytes aligned to 16 bytes into an executable page without ever
    /// revoking `PROT_EXEC` from previously published functions (multi-core safe).
    pub fn emit(&self, code: &[u8]) -> Result<*const u8, String> {
        if code.is_empty() {
            return Err("empty machine code".into());
        }
        let mut slabs = self.slabs.lock().unwrap();
        let need = (code.len() + 15) & !15;
        let has_room = slabs
            .last()
            .map(|s| {
                let start = if s.needs_mprotect {
                    (s.used + self.page_size - 1) & !(self.page_size - 1)
                } else {
                    s.used
                };
                start + need <= s.len
            })
            .unwrap_or(false);
        if !has_room {
            let slab = self.alloc_slab(need)?;
            slabs.push(slab);
        }
        let slab = slabs.last_mut().unwrap();
        let start_off = if slab.needs_mprotect {
            (slab.used + self.page_size - 1) & !(self.page_size - 1)
        } else {
            slab.used
        };
        let end_off = start_off + need;
        let dst_rw = unsafe { slab.rw_base.add(start_off) };
        let dst_rx = unsafe { slab.rx_base.add(start_off) };

        unsafe {
            ptr::copy_nonoverlapping(code.as_ptr(), dst_rw, code.len());
            if need > code.len() {
                ptr::write_bytes(dst_rw.add(code.len()), 0, need - code.len());
            }
        }
        if slab.needs_mprotect {
            let page_end = (end_off + self.page_size - 1) & !(self.page_size - 1);
            let prot_len = page_end - start_off;
            if unsafe { libc::mprotect(dst_rx as *mut _, prot_len, libc::PROT_READ | libc::PROT_EXEC) } != 0 {
                return Err("mprotect RX failed".into());
            }
        }
        clear_icache(dst_rw, dst_rx, code.len());
        slab.used = if slab.needs_mprotect {
            (end_off + self.page_size - 1) & !(self.page_size - 1)
        } else {
            end_off
        };
        Ok(dst_rx)
    }
}

#[inline]
fn clear_icache(rw_start: *const u8, rx_start: *const u8, len: usize) {
    #[cfg(target_arch = "aarch64")]
    unsafe {
        let mut ctr: u64;
        core::arch::asm!("mrs {}, ctr_el0", out(reg) ctr, options(nomem, nostack, preserves_flags));
        let dline = 4usize << ((ctr >> 16) & 0xf);
        let iline = 4usize << (ctr & 0xf);
        let ds = rw_start as usize;
        let de = ds + len;
        let mut p = ds & !(dline - 1);
        while p < de {
            core::arch::asm!("dc cvau, {}", in(reg) p, options(nostack, preserves_flags));
            p += dline;
        }
        core::arch::asm!("dsb ish", options(nostack, preserves_flags));
        let is = rx_start as usize;
        let ie = is + len;
        let mut q = is & !(iline - 1);
        while q < ie {
            core::arch::asm!("ic ivau, {}", in(reg) q, options(nostack, preserves_flags));
            q += iline;
        }
        core::arch::asm!("dsb ish; isb", options(nostack, preserves_flags));
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        let _ = (rw_start, rx_start, len);
    }
}
