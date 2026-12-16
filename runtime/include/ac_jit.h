/*
 * ac_jit.h - C <-> Rust FFI boundary for the clean-room on-device Lazy JIT (AC_LAZY_JIT).
 */
#ifndef AC_JIT_H
#define AC_JIT_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Exported by Rust staticlib libacjit.a */
void ac_jit_set_aot_bundle(const uint8_t *ptr, size_t len);
void ac_jit_set_uncached_range(uint32_t lo, uint32_t hi);
/* guest functions in [lo, hi) belong to a subsystem that runs on one thread at a time: fewer barriers; before init */
void ac_jit_set_relaxed_range(uint32_t lo, uint32_t hi);
/* guest functions in [lo, hi): store-store barriers only, same disk cache; before init */
void ac_jit_add_light_range(uint32_t lo, uint32_t hi);
int  ac_jit_init(const char *cache_dir, uint32_t exe_base, const uint8_t *exe_ptr,
                 uint32_t exe_size, const uint32_t *eh_vas, uint32_t eh_count);
int  ac_jit_add_image(uint32_t base, const uint8_t *ptr, uint32_t size);
void ac_jit_call(void *cpu, uintptr_t mem_base, uint32_t target_va, uint32_t expected_ret);
void ac_jit_run_unwrapped(void *cpu, uintptr_t mem_base, uint32_t target_va, uint32_t expected_ret);
void ac_jit_stats(uint64_t *compiled_out, uint64_t *cached_out);
/* Diagnostics: guest VA of the compiled function whose host code starts closest below host_pc. */
uint32_t ac_jit_guest_for_host(uintptr_t host_pc, uintptr_t *start_out);
int  ac_jit_clear_cache(const char *cache_dir);

/* Exported by C runtime for Rust JIT callbacks */
int  ac_jit_try_host(uint32_t va, uint32_t expected_ret, uint32_t *next_va);
int  ac_jit_is_eh_va(uint32_t va);
void ac_jit_fatal_unresolved(uint32_t va, uint32_t from) __attribute__((noreturn));
void ac_jit_fatal_unimpl(uint32_t va, const char *desc) __attribute__((noreturn));

/* C++ EH helper for Lazy JIT (runtime/src/eh.c) */
void tm_eh_wrap_jit(uint32_t va, uint32_t expected_ret);
uint32_t tm_eh_fill_vas(uint32_t *out, uint32_t cap);

#ifdef __cplusplus
}
#endif

#endif /* AC_JIT_H */
