//! Persistent ASLR-safe on-device relocatable JIT code cache.
//! Format: append-only binary log `<cache_dir>/acjit-v1-<arch>-<pe_sha16>.bin`.

use crate::arena::{CodeTable, WxArena};
use crate::cpu::AcJitFn;
use crate::helpers::HELPER_COUNT;
use crate::lower::{lighten_fences, patch_relocs, CompiledCode};
use std::fs::{self, File, OpenOptions};
use std::io::{Cursor, Read, Seek, SeekFrom, Write};
use std::path::PathBuf;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::Mutex;

/// Guest ranges whose translations never come from, nor go to, the disk cache: the runtime
/// patches or overrides guest code there (`ac_jit_set_uncached_range`, up to 32 ranges, before init).
const UNCACHED_MAX: usize = 32;
#[allow(clippy::declare_interior_mutable_const)]
const RANGE_ZERO: AtomicU32 = AtomicU32::new(0);
static UNCACHED_LO: [AtomicU32; UNCACHED_MAX] = [RANGE_ZERO; UNCACHED_MAX];
static UNCACHED_HI: [AtomicU32; UNCACHED_MAX] = [RANGE_ZERO; UNCACHED_MAX];
static UNCACHED_N: AtomicU32 = AtomicU32::new(0);

pub fn set_uncached_range(lo: u32, hi: u32) {
    let i = UNCACHED_N.fetch_add(1, Ordering::Relaxed) as usize;
    if i < UNCACHED_MAX {
        UNCACHED_LO[i].store(lo, Ordering::Relaxed);
        UNCACHED_HI[i].store(hi, Ordering::Relaxed);
    }
}

fn is_uncached(va: u32) -> bool {
    (0..UNCACHED_MAX).any(|i| {
        va >= UNCACHED_LO[i].load(Ordering::Relaxed) && va < UNCACHED_HI[i].load(Ordering::Relaxed)
    })
}

const CACHE_MAGIC: &[u8; 8] = b"BSR00001";
const CACHE_VERSION: u32 = 3;
const RECORD_MAGIC: u32 = 0x5245_4331; // "REC1"

pub const FLAG_EH_BODY: u32 = 1;

pub fn write_header(w: &mut impl Write, pe_size: u64) -> std::io::Result<()> {
    let mut hdr = [0u8; 24];
    hdr[0..8].copy_from_slice(CACHE_MAGIC);
    hdr[8..12].copy_from_slice(&CACHE_VERSION.to_le_bytes());
    hdr[12..16].copy_from_slice(&(HELPER_COUNT as u32).to_le_bytes());
    hdr[16..24].copy_from_slice(&pe_size.to_le_bytes());
    w.write_all(&hdr)
}

pub fn write_record(
    w: &mut impl Write,
    va: u32,
    flags: u32,
    unpatched: &CompiledCode,
) -> std::io::Result<()> {
    let mut buf = Vec::with_capacity(20 + unpatched.relocs.len() * 8 + unpatched.bytes.len());
    buf.extend_from_slice(&RECORD_MAGIC.to_le_bytes());
    buf.extend_from_slice(&va.to_le_bytes());
    buf.extend_from_slice(&flags.to_le_bytes());
    buf.extend_from_slice(&(unpatched.bytes.len() as u32).to_le_bytes());
    buf.extend_from_slice(&(unpatched.relocs.len() as u32).to_le_bytes());
    for &(off, id) in &unpatched.relocs {
        buf.extend_from_slice(&off.to_le_bytes());
        buf.extend_from_slice(&id.to_le_bytes());
        buf.extend_from_slice(&0u16.to_le_bytes());
    }
    buf.extend_from_slice(&unpatched.bytes);
    w.write_all(&buf)
}

/// Stream records from an embedded AOT bundle or disk cache reader into `arena` and lookup tables.
/// Entries already present (e.g. loaded from an embedded AOT bundle) are skipped cleanly.
pub fn load_from_reader<R: Read>(
    r: &mut R,
    pe_size: u64,
    arena: &WxArena,
    main_table: &CodeTable,
    eh_body_table: &CodeTable,
) -> (u64, u64, bool) {
    let mut hdr = [0u8; 24];
    if r.read_exact(&mut hdr).is_err()
        || &hdr[0..8] != CACHE_MAGIC
        || u32::from_le_bytes(hdr[8..12].try_into().unwrap()) != CACHE_VERSION
        || u32::from_le_bytes(hdr[12..16].try_into().unwrap()) != HELPER_COUNT as u32
        || u64::from_le_bytes(hdr[16..24].try_into().unwrap()) != pe_size
    {
        return (0, 0, false);
    }
    let mut loaded = 0u64;
    let mut valid_len = 24u64;
    let mut rec_hdr = [0u8; 20];
    while r.read_exact(&mut rec_hdr).is_ok() {
        let rmagic = u32::from_le_bytes(rec_hdr[0..4].try_into().unwrap());
        if rmagic != RECORD_MAGIC {
            break;
        }
        let va = u32::from_le_bytes(rec_hdr[4..8].try_into().unwrap());
        let flags = u32::from_le_bytes(rec_hdr[8..12].try_into().unwrap());
        let code_len = u32::from_le_bytes(rec_hdr[12..16].try_into().unwrap()) as usize;
        let reloc_count = u32::from_le_bytes(rec_hdr[16..20].try_into().unwrap()) as usize;
        if code_len == 0 || code_len > 4 * 1024 * 1024 || reloc_count > 65536 {
            break;
        }
        let mut rel_buf = vec![0u8; reloc_count * 8];
        if r.read_exact(&mut rel_buf).is_err() {
            break;
        }
        let mut code_buf = vec![0u8; code_len];
        if r.read_exact(&mut code_buf).is_err() {
            break;
        }
        valid_len += 20 + (reloc_count as u64) * 8 + (code_len as u64);
        let dst_table = if (flags & FLAG_EH_BODY) != 0 {
            eh_body_table
        } else {
            main_table
        };
        if is_uncached(va) || dst_table.get(va).is_some() {
            continue;
        }
        let mut relocs = Vec::with_capacity(reloc_count);
        for i in 0..reloc_count {
            let off = u32::from_le_bytes(rel_buf[i * 8..i * 8 + 4].try_into().unwrap());
            let id = u16::from_le_bytes(rel_buf[i * 8 + 4..i * 8 + 6].try_into().unwrap());
            relocs.push((off, id));
        }
        if patch_relocs(&mut code_buf, &relocs).is_err() {
            break;
        }
        lighten_fences(va, &mut code_buf);
        let Ok(ptr) = arena.emit(&code_buf) else {
            break;
        };
        let func: AcJitFn = unsafe { core::mem::transmute(ptr) };
        dst_table.insert(va, func);
        loaded += 1;
    }
    (loaded, valid_len, true)
}

/// Load a precompiled ARM64 AOT bundle linked into `libfc2recomp.so` (`.rodata.aot_bundle`).
pub fn load_from_slice(
    data: &[u8],
    pe_size: u64,
    arena: &WxArena,
    main_table: &CodeTable,
    eh_body_table: &CodeTable,
) -> u64 {
    let mut cur = Cursor::new(data);
    let (loaded, _bytes, ok) = load_from_reader(&mut cur, pe_size, arena, main_table, eh_body_table);
    if ok {
        eprintln!(
            "ac_aot_bundle loaded={} bytes={}",
            loaded,
            data.len()
        );
    } else if !data.is_empty() {
        eprintln!(
            "ac_aot_bundle skipped (header/pe_size mismatch for pe_size=0x{pe_size:x}; falling back to Lazy JIT)"
        );
    }
    loaded
}

pub struct DiskCache {
    path: PathBuf,
    writer: Mutex<Option<File>>,
}

impl DiskCache {
    pub fn open_and_load(
        cache_dir: &str,
        pe_sha16: &str,
        pe_size: u64,
        arena: &WxArena,
        main_table: &CodeTable,
        eh_body_table: &CodeTable,
    ) -> (Option<Self>, u64) {
        if cache_dir.is_empty() {
            return (None, 0);
        }
        let dir = PathBuf::from(cache_dir);
        if fs::create_dir_all(&dir).is_err() {
            return (None, 0);
        }
        // Remove any legacy acjit-v* caches to reclaim storage; keep current bsrjit-v{CACHE_VERSION}-*.
        if let Ok(entries) = fs::read_dir(&dir) {
            for ent in entries.flatten() {
                if let Some(name) = ent.file_name().to_str() {
                    if name.starts_with("acjit-v") && name.ends_with(".bin") {
                        let _ = fs::remove_file(ent.path());
                    }
                }
            }
        }
        let arch = if cfg!(target_arch = "aarch64") {
            "aarch64"
        } else if cfg!(target_arch = "x86_64") {
            "x86_64"
        } else {
            "other"
        };
        let path = dir.join(format!("bsrjit-v{CACHE_VERSION}-{arch}-{pe_sha16}.bin"));

        let (loaded, valid_len, header_ok) = if let Ok(mut f) = File::open(&path) {
            load_from_reader(&mut f, pe_size, arena, main_table, eh_body_table)
        } else {
            (0, 0, false)
        };

        let writer = if header_ok {
            let mut f = OpenOptions::new().read(true).write(true).open(&path).ok();
            if let Some(ref mut file) = f {
                let _ = file.set_len(valid_len);
                let _ = file.seek(SeekFrom::End(0));
            }
            f
        } else {
            let mut f = OpenOptions::new()
                .create(true)
                .truncate(true)
                .write(true)
                .open(&path)
                .ok();
            if let Some(ref mut file) = f {
                if write_header(file, pe_size).is_err() {
                    f = None;
                }
            }
            f
        };

        eprintln!(
            "ac_jit_cache path={} loaded={} bytes={}",
            path.display(),
            loaded,
            valid_len
        );

        (
            Some(Self {
                path,
                writer: Mutex::new(writer),
            }),
            loaded,
        )
    }

    pub fn append(&self, va: u32, flags: u32, unpatched: &CompiledCode) {
        if is_uncached(va) {
            return;
        }
        let Ok(mut guard) = self.writer.lock() else {
            return;
        };
        let Some(ref mut f) = *guard else {
            return;
        };
        if write_record(f, va, flags, unpatched).is_err() {
            *guard = None;
        }
    }

    pub fn clear_dir(cache_dir: &str) -> usize {
        let mut removed = 0;
        if let Ok(entries) = fs::read_dir(cache_dir) {
            for ent in entries.flatten() {
                let p = ent.path();
                if let Some(name) = p.file_name().and_then(|n| n.to_str()) {
                    if (name.starts_with("bsrjit-v") || name.starts_with("acjit-v")) && name.ends_with(".bin") {
                        if fs::remove_file(&p).is_ok() {
                            removed += 1;
                        }
                    }
                }
            }
        }
        removed
    }

    pub fn path(&self) -> &PathBuf {
        &self.path
    }
}
