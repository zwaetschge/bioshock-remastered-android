/* Native versions of two small guest functions that profiles of the GOG build put on top, and the
 * address range of its Flash player for the translator.
 *
 * In a heavy scene the render thread waits for the Flash thread (HUD) at every frame, about 16 ms. Half
 * of that went into memory barriers of the translated code, and a quarter into the hash of symbol names,
 * which calls the CRT's tolower() for every character.
 * BSR_NO_NATIVE_HOT=1 keeps the guest code, BSR_NO_RELAXED=1 all the barriers. */
#include "tmrt.h"
#ifdef AC_LAZY_JIT
#include "ac_jit.h"
#include <stdlib.h>
#include <string.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#define NH_HASH       0x10E5BE70u         /* uint32 hash(ecx = chars, edx = length), case-insensitive */
#define NH_ADDUNIQUE  0x10D513B0u         /* int TArray<int>::AddUniqueItem(ecx = array, const int *item), ret 4 */
#define NH_REALLOC    0x10C36640u         /* void *(ecx = old, edx = old bytes, new bytes, old), caller pops */
#define NH_FLASH_LO   0x10E5B000u         /* the Flash player: run by the Flash thread, then drawn by the */
#define NH_FLASH_HI   0x10E98000u         /* render thread, handed over through events */

static int env_on(const char *n) { const char *e = getenv(n); return e && *e && strcmp(e, "0"); }

static void nh_hash(void) {
    const uint8_t *s = (const uint8_t *)G2H(g_ecx);
    uint32_t h = 0x1505u;
    for (int32_t i = (int32_t)g_edx; i > 0; i--) {
        uint32_t c = s[i - 1];
        if (c - 'A' < 26u) c += 32u;
        h = (h * 33u) ^ c;
    }
    RETC(h);
}

static int32_t find_u32(const uint32_t *p, int32_t n, uint32_t v) {
    int32_t i = 0;
#ifdef __aarch64__
    uint32x4_t w = vdupq_n_u32(v);
    for (; i + 16 <= n; i += 16) {
        uint32x4_t a = vceqq_u32(vld1q_u32(p + i), w), b = vceqq_u32(vld1q_u32(p + i + 4), w);
        uint32x4_t c = vceqq_u32(vld1q_u32(p + i + 8), w), d = vceqq_u32(vld1q_u32(p + i + 12), w);
        if (vmaxvq_u32(vorrq_u32(vorrq_u32(a, b), vorrq_u32(c, d)))) break;
    }
#endif
    for (; i < n; i++) if (p[i] == v) return i;
    return -1;
}

static void nh_add_unique(void) {
    uint32_t arr = g_ecx, v = rd32(ARG(0)), data = rd32(arr);
    int32_t n = (int32_t)rd32(arr + 4);
    int32_t i = n > 0 ? find_u32((const uint32_t *)G2H(data), n, v) : -1;
    if (i < 0) {
        int32_t cap = (int32_t)rd32(arr + 8);
        i = n;
        wr32(arr + 4, (uint32_t)(n + 1));
        if (n + 1 > cap) {
            int32_t want = n + 1 + 32 + (n + 1) * 3 / 8;      /* the engine's own growth */
            if (data || want) {
                g_ecx = data; g_edx = (uint32_t)cap * 4u;
                data = tm_call_guest(NH_REALLOC, 2, (uint32_t)want * 4u, data);
                wr32(arr, data);
            }
            wr32(arr + 8, (uint32_t)want);
        }
        if (data + (uint32_t)n * 4u) wr32(data + (uint32_t)n * 4u, v);
        __atomic_thread_fence(__ATOMIC_RELEASE);
    }
    g_eax = (uint32_t)i;
    g_esp += 8u;
}

/* ---- HUD update next to the 3D passes -------------------------------------------------------------
 * A frame of the GOG build: the main thread starts the "Flash Update" thread (HUD and menus, 10-16 ms
 * here), waits for it, and only then hands the frame to the render thread. The render thread reads the
 * Flash movies in its last pass only (10CBB7E0: full-screen movie, HUD, canvas). So the wait moves there:
 *   main    10DC6390 at 10BCD836   does not wait; the frame goes to the render thread at once
 *   render  10CBB7E0               waits for the Flash thread before the last pass
 *   main    10BC4930 at 10BD0168   waits for it before the next game tick, which calls into the movies
 *   Flash   10BC4860               starting or stopping a movie first waits for an idle render thread;
 *                                  the render thread waiting before its last pass counts as idle
 * BSR_HUD_OVERLAP=1 turns it on, "setprop debug.bsr.hud 0|1" switches it while the game runs. A wait of
 * more than two seconds turns it off for good instead of hanging the game. */
#define HO_FLASH_JOB   0x11BD2830u        /* Flash job: +4 = its pair of events */
#define HO_RENDER_PAIR 0x11BD2168u        /* the render thread's pair: +8 owned, +C start, +10 done */
#define HO_WAIT        0x10DC6390u
#define HO_RELEASE     0x10BC4930u
#define HO_FLUSH       0x10BC4860u
#define HO_LASTPASS    0x10CBB7E0u
#define HO_STUBS       0x114C57A0u        /* zero padding behind .text: the translator only takes code from there */
#define HO_RET_WAIT    0x10BCD836u
#define HO_RET_RELEASE 0x10BD0168u

static int ho_on, ho_dead, ho_active, ho_parked;       /* __atomic */
static uint32_t ho_main_tid, ho_stub_flush, ho_stub_pass;
static uint64_t ho_ns_render, ho_ns_main; static uint32_t ho_n, ho_flushes;

static uint32_t ev_wait(uint32_t ev, uint32_t ms) { return tm_call_guest_this(rd32(rd32(ev) + 0x14u), ev, 1, ms); }
static void ev_set(uint32_t ev) { tm_call_guest_this(rd32(rd32(ev) + 8u), ev, 0); }

static uint32_t ho_flash_pair(void) { uint32_t j = rd32(HO_FLASH_JOB); return j ? rd32(j + 4u) : 0; }

/* Waits until the Flash job is done and leaves its "done" event set for the next one. */
static uint64_t ho_wait_flash(const char *who) {
    uint64_t t0 = tm_now_ns();
    uint32_t pair = ho_flash_pair(), ev = pair ? rd32(pair + 0x10u) : 0;
    if (!ev) return 0;
    if (ev_wait(ev, 2000u)) ev_set(ev);
    else if (!__atomic_exchange_n(&ho_dead, 1, __ATOMIC_ACQ_REL))
        TM_INFO("HUD overlap: the %s thread waited 2 s for the Flash thread, off from now on", who);
    return tm_now_ns() - t0;
}

static void ho_poll(void) {
#ifdef __ANDROID__
    static char last[PROP_VALUE_MAX];
    char v[PROP_VALUE_MAX] = "";
    if (__system_property_get("debug.bsr.hud", v) > 0 && strcmp(v, last)) {
        strcpy(last, v); ho_on = v[0] == '1';
        TM_INFO("HUD overlap %s", ho_on ? "on" : "off");
    }
#endif
}

static void ho_pair_wait(void) {                       /* ecx = pair of events */
    uint32_t self = g_ecx;
    if (rd32(g_esp) == HO_RET_WAIT && self == ho_flash_pair() && ho_main_tid == tm_thread_id()) {
        static uint32_t k;
        if ((++k & 31u) == 0) ho_poll();
        if (ho_on && !__atomic_load_n(&ho_dead, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&ho_parked, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&ho_active, 1, __ATOMIC_SEQ_CST);
            RET(0, 0);                                 /* "owned" stays 0: the release that follows does nothing */
        }
    }
    ev_wait(rd32(self + 0x10u), 0xFFFFFFFFu);
    wr32(self + 8u, 1u);
    RET(0, 0);
}

static void ho_pair_release(void) {                    /* ecx = pair of events */
    uint32_t self = g_ecx, ret = rd32(g_esp);
    if (rd32(self + 8u)) { ev_set(rd32(self + 0x10u)); wr32(self + 8u, 0u); }
    if (ret == HO_RET_RELEASE) {
        ho_main_tid = tm_thread_id();
        if (__atomic_load_n(&ho_active, __ATOMIC_ACQUIRE)) {
            ho_ns_main += ho_wait_flash("main");
            __atomic_store_n(&ho_active, 0, __ATOMIC_RELEASE);
            if (++ho_n >= 600u) {
                TM_INFO("HUD overlap: last pass waited %.1f ms, main %.1f ms per frame, %u flushes",
                        (double)ho_ns_render / 1e6 / ho_n, (double)ho_ns_main / 1e6 / ho_n, ho_flushes);
                ho_ns_render = ho_ns_main = 0; ho_n = ho_flushes = 0;
            }
        }
    }
    RET(0, 0);
}

static void ho_pair_flush(void) {                      /* ecx = pair of events; waits, pumping messages */
    uint32_t self = g_ecx;
    if (self == rd32(HO_RENDER_PAIR) && tm_thread_id() != ho_main_tid && __atomic_load_n(&ho_active, __ATOMIC_SEQ_CST)) {
        ho_flushes++;
        for (;;) {
            if (__atomic_load_n(&ho_parked, __ATOMIC_ACQUIRE)) RET(0, 0);
            if (ev_wait(rd32(self + 0x10u), 1u)) { wr32(self + 8u, 1u); RET(0, 0); }
        }
    }
    uint32_t r = tm_call_guest_this(ho_stub_flush, self, 0);
    RET(r, 0);
}

static void ho_last_pass(void) {                       /* ecx = scene, 2 arguments, ret 8 */
    uint32_t self = g_ecx, a0 = ARG(0), a1 = ARG(1);
    if (__atomic_load_n(&ho_active, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&ho_parked, 1, __ATOMIC_SEQ_CST);
        ho_ns_render += ho_wait_flash("render");
    }
    uint32_t r = tm_call_guest_this(ho_stub_pass, self, 2, a0, a1);
    RET(r, 2);
}

/* push ebp / mov ebp, esp / jmp va+3: the original function behind an override of its first address. */
static uint32_t ho_stub(uint32_t s, uint32_t va) {
    uint8_t *p = (uint8_t *)G2H(s);
    uint32_t rel = va + 3u - (s + 8u);
    p[0] = 0x55; p[1] = 0x8B; p[2] = 0xEC; p[3] = 0xE9; memcpy(p + 4, &rel, 4);
    return s;
}

static void ho_install(void) {
    static const uint8_t s1[] = { 0x56, 0x8B, 0xF1, 0x6A, 0xFF, 0x8B, 0x4E, 0x10, 0x8B, 0x01, 0xFF, 0x50, 0x14, 0xC7 };
    static const uint8_t s2[] = { 0x56, 0x8B, 0xF1, 0x83, 0x7E, 0x08, 0x00, 0x74, 0x0F, 0x8B, 0x4E, 0x10, 0x8B, 0x01 };
    static const uint8_t s3[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x20, 0x53, 0x8B, 0xD9, 0x6A, 0x02, 0x8B, 0x4B, 0x10 };
    static const uint8_t s4[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x28, 0xD9, 0xE8, 0x56, 0x57, 0x8B };
    static const struct { uint32_t va; const uint8_t *sig; tm_shim_fn fn; } f[4] = {
        { HO_WAIT, s1, ho_pair_wait }, { HO_RELEASE, s2, ho_pair_release },
        { HO_FLUSH, s3, ho_pair_flush }, { HO_LASTPASS, s4, ho_last_pass } };
    if (env_on("BSR_NO_HUD_OVERLAP")) return;
    for (int i = 0; i < 4; i++) if (memcmp(G2H(f[i].va), f[i].sig, sizeof s1)) return;
    for (uint32_t i = 0; i < 32u; i++) if (rd8(HO_STUBS + i)) return;
    ho_stub_flush = ho_stub(HO_STUBS, HO_FLUSH); ho_stub_pass = ho_stub(HO_STUBS + 16u, HO_LASTPASS);
    ac_jit_set_uncached_range(HO_STUBS, HO_STUBS + 32u);
    for (int i = 0; i < 4; i++) {
        ac_jit_set_uncached_range(f[i].va, f[i].va + 1u);
        tm_add_override_lockfree(f[i].va, f[i].fn);
    }
    ho_on = env_on("BSR_HUD_OVERLAP");
    TM_INFO("HUD overlap: installed, %s", ho_on ? "on" : "off (BSR_HUD_OVERLAP=1 or setprop debug.bsr.hud 1)");
}

/* ---- Damaged array header -------------------------------------------------------------------------
 * Script values are copied property by property. Seen once, during a QuickSave: an array of 4 elements
 * whose count had been overwritten with a float (7689.66), so the copy asked for 1.2 GB and crashed. Who
 * wrote it is not known. A count above the allocated size can never be right: it is put back (to the
 * allocated size, or to 0 when the elements own memory) and the surroundings go to the log.
 * BSR_NO_ARRAYFIX=1 keeps the game's code. */
#define AF_COPY  0x10DA8A40u              /* UArrayProperty copy: ecx = property, (dest, src, owner), ret 12 */
#define AF_STUB  0x114C57C0u
static uint32_t af_stub;

static void af_copy(void) {
    uint32_t self = g_ecx, dst = ARG(0), src = ARG(1), own = ARG(2);
    int32_t num = (int32_t)rd32(src + 4u), max = (int32_t)rd32(src + 8u);
    if ((num < 0 || num > max) && max >= 0 && max <= 0x100000) {
        static int n;
        uint32_t inner = rd32(self + 0x9Cu), owns = rd32(inner + 0x54u) & 0x400000u;
        int32_t good = owns || !rd32(src) ? 0 : max;
        if (__atomic_fetch_add(&n, 1, __ATOMIC_RELAXED) < 10) {
            TM_WARN("array %08X: count %08X above its size %d, set to %d (element %u bytes, property %08X, thread %u)",
                    src, (uint32_t)num, max, good, rd32(inner + 0x50u), self, tm_thread_id());
            for (uint32_t a = src - 64u; a < src + 64u; a += 32u)
                TM_WARN("  %08X: %08X %08X %08X %08X %08X %08X %08X %08X", a, rd32(a), rd32(a + 4u), rd32(a + 8u),
                        rd32(a + 12u), rd32(a + 16u), rd32(a + 20u), rd32(a + 24u), rd32(a + 28u));
        }
        wr32(src + 4u, (uint32_t)good);
    }
    uint32_t r = tm_call_guest_this(af_stub, self, 3, dst, src, own);
    RET(r, 3);
}

static void af_install(void) {
    static const uint8_t sig[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x8B, 0x81, 0x9C, 0x00, 0x00, 0x00, 0x53, 0x8B, 0x58, 0x50 };
    if (env_on("BSR_NO_ARRAYFIX") || memcmp(G2H(AF_COPY), sig, sizeof sig)) return;
    for (uint32_t i = 0; i < 16u; i++) if (rd8(AF_STUB + i)) return;
    af_stub = ho_stub(AF_STUB, AF_COPY);
    ac_jit_set_uncached_range(AF_STUB, AF_STUB + 16u);
    ac_jit_set_uncached_range(AF_COPY, AF_COPY + 1u);
    tm_add_override_lockfree(AF_COPY, af_copy);
    TM_INFO("array copy guard installed");
}

/* Before ac_jit_init, like tm_native_zlib_install. */
void tm_native_hot_install(uint32_t image_base) {
    static const uint8_t sig1[] = { 0x55, 0x8B, 0xEC, 0x51, 0x56, 0x8B, 0xF2, 0x8B, 0xC1, 0x57, 0x89, 0x45, 0xFC, 0xBF, 0x05, 0x15 };
    static const uint8_t sig2[] = { 0x55, 0x8B, 0xEC, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x7E, 0x04, 0x33, 0xC0, 0x85, 0xFF, 0x7E, 0x13 };
    static const uint8_t sig3[] = { 0x55, 0x8B, 0xEC, 0x51, 0x53, 0x8B, 0x5D, 0x08 };
    if (image_base != 0x10900000u || memcmp(G2H(NH_HASH), sig1, sizeof sig1)) return;
    if (!env_on("BSR_NO_RELAXED")) ac_jit_set_relaxed_range(NH_FLASH_LO, NH_FLASH_HI);
    /* The engine's D3D11 layer: one render thread, fed through events. Its barriers took a tenth
     * of that thread. BSR_NO_LIGHT_RENDER=1 keeps them all. */
    if (!env_on("BSR_NO_LIGHT_RENDER")) ac_jit_add_light_range(0x10DE0000u, 0x10E50000u);
    /* Package reading: the byte-order loop and the buffered reader, one archive per thread. */
    if (!env_on("BSR_NO_LIGHT_LOAD")) {
        ac_jit_add_light_range(0x109766D0u, 0x109766D1u);
        ac_jit_add_light_range(0x10F0AC30u, 0x10F0AC31u);
    }
    ho_install();
    af_install();
    if (env_on("BSR_NO_NATIVE_HOT")) return;
    ac_jit_set_uncached_range(NH_HASH, NH_HASH + 1);
    tm_add_override_lockfree(NH_HASH, nh_hash);
    if (!memcmp(G2H(NH_ADDUNIQUE), sig2, sizeof sig2) && !memcmp(G2H(NH_REALLOC), sig3, sizeof sig3)) {
        ac_jit_set_uncached_range(NH_ADDUNIQUE, NH_ADDUNIQUE + 1);
        tm_add_override_lockfree(NH_ADDUNIQUE, nh_add_unique);
    }
    TM_INFO("native hot functions installed");
}
#else
void tm_native_hot_install(uint32_t image_base) { (void)image_base; }
#endif
