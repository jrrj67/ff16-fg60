/* loop_label.inc - spliced into lsfg_test.cpp by splice_loop_label.py (replaces do_frame,
 * flip_hook and frame_worker). M3d "label + present thread" (HANDOFF item 11):
 *  - the SetFlip hook keeps the 30 fps deadline, then INSTEAD of the game's flip packet writes a
 *    colour flush + a bottom-of-pipe label "frame N rendered" into the game's own DCB and returns
 *    that packet (sceAgcDcbSetFlip returns the packet pointer; NULL = failure). If AGC refuses, or
 *    the worker is too far behind, it forwards the game's real flip and stops the loop.
 *  - the worker takes EVERY published frame in order (a frame whose flip we replaced must be
 *    flipped by us, or the game loses a flip): waits for its label (the frame is fully rendered:
 *    no early copy, no ping), copies it into LSFG's frame image, runs the chain, then flips the
 *    generated frame and right after it the real one (from LSFG's copy of it) with the game's
 *    flipArg - so gen(N-1/2) is on screen before N. Behind by a frame or more: real flip only.
 *  - after stop the hook forwards the game's flips again; the worker drains what is left. */

#define FLIP_RING 16
struct label_slot
{
    uint64_t handle, buf, mode, arg;
    uint32_t label;
};
static label_slot g_lslots[FLIP_RING];
static volatile uint64_t g_worker_done = 0; /* the last seq the worker finished (worker writes) */
static volatile uint32_t *g_label = nullptr; /* GPU-written: seq of the latest fully rendered frame */
static uint64_t g_label_wait_ns = 0, g_label_timeouts = 0, g_real_flips = 0, g_real_only = 0;
static uint64_t g_label_fallbacks = 0, g_pair = 0;
static int32_t g_last_real_rc = 0;
static uint64_t g_arms = 1, g_pauses = 0, g_real_fallback_flips = 0;

/* ---- display pacing (run 233835: after 257 s the flip queue was full - 0x80290012 - the game lost a
 * flip and crashed; on the way there our 4 buffers were rewritten while still queued, the squares).
 * The CPU-clock limiter ran a hair fast (1596 vs 1596.3 MHz) against a 59.94 Hz display. Now:
 *  - the limiter uses the real TSC frequency (sceKernelGetTscFrequency),
 *  - the hook waits while VideoOut already holds more than 2 of our flips (back-pressure: the game
 *    runs exactly as fast as the display shows frames, whatever its refresh rate),
 *  - the worker writes a pair only once at most 1 flip is still queued (the pair from two frames
 *    ago can then be neither queued nor on screen),
 *  - a refused flip waits a vblank and retries instead of being dropped.
 * Flip status as PS5SX2 reads it on this console (orbis_ps5vk_cpuflip.c, OrbisLatProbe.cpp): a
 * uint64_t[16], [0] flips shown, [3] the last shown flipArg, [6] >> 32 the flips still queued. */
extern "C" int32_t sceVideoOutGetFlipStatus(int32_t handle, uint64_t status[16]);
extern "C" int32_t sceVideoOutWaitVblank(int32_t handle);
extern "C" uint64_t sceKernelGetTscFrequency(void);
#define VO_FLIP_QUEUE_FULL ((int32_t)0x80290012)
static uint64_t g_tsc_hz = 1596300119ull;                      /* replaced by the kernel's figure */
static uint64_t g_period_ticks = 53210004ull;                  /* 33.333 ms at g_tsc_hz */
static uint64_t g_bp_waits = 0, g_bp_wait_ns = 0;              /* hook back-pressure */
static uint64_t g_guard_waits = 0, g_guard_timeouts = 0;       /* worker pair guard */
static uint64_t g_flip_retries = 0;
static int64_t g_pending_max = 0;
/* teste5: the guard knows which flips are newer than the pair's last one (g_flip_count - g_pair_last_flip) and which
 * buffer is on screen (the status's currentBuffer, st[7] low half) - it waits only while the pair is still queued or
 * shown, not whenever more than 1 flip is queued (teste4: 1072 of 1500 frames waited) */
static uint64_t g_flip_count = 0, g_pair_last_flip[3] = {0, 0, 0};
static bool g_pair_flipped[3] = {false, false, false};
/* teste8: three pairs when the payload registered 6 buffers of ours: the pair a frame writes was last flipped three
 * frames ago, so it has left the screen by the time its next frame arrives (teste7: the guard waited up to 30 ms) */
static uint64_t pair_count(void) { return g_our_bufs[4] && g_our_bufs[5] ? 3 : 2; }
static uint64_t g_guard_wait_ns = 0, g_guard_cur_hits = 0, g_guard_strict = 0;
static int32_t g_cur_buf_last = -9;
static uint64_t g_slow_frames = 0, g_behind = 0;
static uint64_t g_pipe_frames = 0, g_pipe_wait_ns = 0, g_pipe_wait_max_ns = 0, g_pipe_off_frames = 0;
static volatile int g_sub_req = 0; /* 0 idle, 1 handed over, 2 done */
static volatile int g_sub_rc = 0;
static bool g_sub_tried = false, g_sub_ok = false;
static uint64_t g_sub_async = 0, g_sub_wait_ns = 0, g_sub_wait_max_ns = 0;

static int32_t vo_current(int32_t handle)
{
    uint64_t st[16] = {0};
    if (sceVideoOutGetFlipStatus(handle, st) != 0)
        return -1;
    return (int32_t)(uint32_t)st[7];
}

static int64_t vo_pending(int32_t handle)
{
    uint64_t st[16] = {0};
    if (sceVideoOutGetFlipStatus(handle, st) != 0)
        return -1;
    const int64_t p = (int32_t)(st[6] >> 32);
    if (p > g_pending_max)
        g_pending_max = p;
    return p;
}

/* a flip, retried a vblank at a time while VideoOut's queue is full */
static int32_t flip_retry(int32_t handle, int32_t index, int32_t mode, int64_t arg, int tries)
{
    int32_t rc = sceVideoOutSubmitFlip(handle, index, mode, arg);
    for (int i = 0; rc == VO_FLIP_QUEUE_FULL && i < tries; i++)
    {
        g_flip_retries++;
        (void)sceVideoOutWaitVblank(handle);
        rc = sceVideoOutSubmitFlip(handle, index, mode, arg);
    }
    if (rc == 0)
        g_flip_count++;
    return rc;
}

/* ---- the owner's toggle (run until the game exits): the directory /data/ps5-fg/switches/off means off.
 * FTP can make and remove directories on this console (STOR is refused), so from the PC:
 * native/tools/fg_toggle.py off | on | status. */
#include <sys/stat.h>
#define FG_OFF_FLAG "/data/ps5-fg/switches/off"
static bool fg_wanted(void)
{
    struct stat st;
    return stat(FG_OFF_FLAG, &st) != 0;
}

/* a pause, not an error: the hook forwards the game's own flips again at once, the worker drains
 * what was already published, the handle goes back to the game's 30 Hz; the toggle can re-arm */
static void fg_pause(const char *why)
{
    if (g_stopped)
        return;
    g_stopped = true;
    g_pauses++;
    g_loop_end_tsc = tsc();
    if (g_handle >= 0)
        g_rate_restore_rc = sceVideoOutSetFlipRate((int32_t)g_handle, 1);
    write_counters(why);
}

/* the driver's own answer: does every compute dispatch end with the cache barrier right now
 * (gpu_wait on, no stuck wait turned it off, vk_nocsbarrier not set) - ps5vk_queue.c */
extern "C" uint32_t ps5vk_debug_compute_barrier(VkDevice device);

static void gc_counters_append(void); /* gpucopy.inc */
#if G6_MIHAWK
static void mh_counters_append(void); /* mihawk.inc */
#endif
static uint64_t g_hitch_pauses = 0, g_hitch_frames = 0;
static int g_hitch_left = 0;
/* v2.1: rest mode. From LPZ-Framegen (GPL-3.0-or-later, Lilpez; mask from PR #95 by melon0918, 0x40000/0x80000 from the
 * 0071 trace on FW 13.60): the system's state flags say ~130 ms before the PS5 freezes the game that it is going to sleep.
 * Generation stops then (none of our work left on the GPU) and comes back by itself after waking. Fails open. */
typedef intptr_t ff_ef_t;
extern "C" int sceKernelOpenEventFlag(ff_ef_t *ef, const char *name);
extern "C" int sceKernelPollEventFlag(ff_ef_t ef, uint64_t bits, unsigned mode, uint64_t *result);
static ff_ef_t g_pw_ef[2];
static int g_pw_open = -1;
static uint64_t g_rest_frames = 0, g_rest_events = 0;
static int ff_power_ok(void)
{
    if (g_pw_open < 0)
    {
        static const char *const names[2] = {"SceSystemStateMgrInfo", "SceSystemStateMgrStatus"};
        g_pw_open = 0;
        for (int i = 0; i < 2; i++)
            if (sceKernelOpenEventFlag(&g_pw_ef[i], names[i]) == 0)
                g_pw_open |= 1 << i;
    }
    if (g_pw_open != 3)
        return 1;
    uint64_t v[2] = {0, 0};
    for (int i = 0; i < 2; i++)
    {
        const int rc = sceKernelPollEventFlag(g_pw_ef[i], UINT64_MAX, 2u, &v[i]);
        if (rc && !(i == 1 && (uint32_t)rc == 0x80020010u))
            return 1;
        if (rc)
            v[i] = 0;
    }
    return (uint16_t)v[0] == 1000 &&
           !(v[1] & (UINT64_C(0x200000) | UINT64_C(0x80000) | UINT64_C(0x40000) | UINT64_C(0x400) | UINT64_C(0x200) | UINT64_C(0x100)));
}
static void label_counters_append(void)
{
    gc_counters_append();
#if G6_MIHAWK
    mh_counters_append();
#endif
    {
        unsigned long long sc = 0, sb = 0, af = 0, aa = 0;
        size_t az = 0, au = 0, al = 0, ap = 0;
        lsfg_heap_sys(&sc, &sb);
        lsfg_heap_arena_stats(&az, &au, &al, &ap, &aa, &af);
        flog("/data/ps5-fg/logs/ps5-lsfg-run.txt", "hitch pause: %llu pauses, %llu real-only frames | rest mode: flags %d, %llu warnings, %llu frames held\n",
             (unsigned long long)g_hitch_pauses, (unsigned long long)g_hitch_frames, g_pw_open,
             (unsigned long long)g_rest_events, (unsigned long long)g_rest_frames);
        flog("/data/ps5-fg/logs/ps5-lsfg-run.txt",
             "heap: game-heap calls %llu (%llu KiB asked) | arena %zu KiB, cut %zu, live %zu, peak %zu KiB, blocks %llu, "
             "no room %llu\n", sc, sb >> 10, az >> 10, au >> 10, al >> 10, ap >> 10, aa, af);
    }
    flog("/data/ps5-fg/logs/ps5-lsfg-run.txt",
         "pacing: tsc_hz %llu period_ticks %llu pending_now %lld pending_max %lld bp_waits %llu bp_wait_ms %llu "
         "guard_waits %llu guard_timeouts %llu guard_wait_ms %llu guard_cur_hits %llu guard_strict %llu cur_buf %d "
         "flip_retries %llu slow_frames %llu behind %llu\n"
         "pipeline: frames %llu off_frames %llu wait_ms %llu wait_max_us %llu | submit thread %d async %llu "
         "wait_ms %llu wait_max_us %llu\n"
         "label loop: state %s arms %llu pauses %llu real_fallback_flips %llu | compute_barrier %u published %llu "
         "worker_done %llu real_flips %llu (last rc %d) real_only %llu "
         "label_wait_ms %llu label_timeouts %llu fallbacks %llu label_now %u\n",
         (unsigned long long)g_tsc_hz, (unsigned long long)g_period_ticks,
         (long long)(g_handle >= 0 ? vo_pending((int32_t)g_handle) : -9), (long long)g_pending_max,
         (unsigned long long)g_bp_waits, (unsigned long long)(g_bp_wait_ns / 1000000ull),
         (unsigned long long)g_guard_waits, (unsigned long long)g_guard_timeouts,
         (unsigned long long)(g_guard_wait_ns / 1000000ull), (unsigned long long)g_guard_cur_hits,
         (unsigned long long)g_guard_strict, (int)g_cur_buf_last, (unsigned long long)g_flip_retries,
         (unsigned long long)g_slow_frames, (unsigned long long)g_behind, (unsigned long long)g_pipe_frames,
         (unsigned long long)g_pipe_off_frames, (unsigned long long)(g_pipe_wait_ns / 1000000ull),
         (unsigned long long)(g_pipe_wait_max_ns / 1000ull), g_sub_ok ? 1 : 0, (unsigned long long)g_sub_async,
         (unsigned long long)(g_sub_wait_ns / 1000000ull), (unsigned long long)(g_sub_wait_max_ns / 1000ull),
         g_fatal ? "STOPPED (error)" : g_stopped ? "off" : "ON", (unsigned long long)g_arms,
         (unsigned long long)g_pauses, (unsigned long long)g_real_fallback_flips,
         g_vkdevice ? ps5vk_debug_compute_barrier(g_vkdevice) : 9u,
         (unsigned long long)g_flip_seq, (unsigned long long)g_worker_done, (unsigned long long)g_real_flips,
         (int)g_last_real_rc, (unsigned long long)g_real_only, (unsigned long long)(g_label_wait_ns / 1000000ull),
         (unsigned long long)g_label_timeouts, (unsigned long long)g_label_fallbacks,
         g_label ? (unsigned)*g_label : 0u);
}

extern "C" uint32_t *sceAgcCbReleaseMem(void *buffer, uint8_t event, int16_t control, uint64_t a, int8_t b,
                                        void *c, uint32_t d, uint64_t e, uint16_t f, uint16_t g, int8_t h,
                                        int32_t i);

/* wait until the GPU has written a label >= seq (frames complete in order) */
static bool wait_label(uint32_t seq)
{
    const uint64_t t0 = tsc();
    for (uint32_t spin = 0;; spin++)
    {
        ps5vk_flush_cpu_cache((const void *)g_label, 4);
        if ((int32_t)(*g_label - seq) >= 0)
        {
            g_label_wait_ns += TSC_NS(t0, tsc());
            return true;
        }
        if (TSC_NS(t0, tsc()) > 500000000ull) /* 0.5 s: something is wrong; flip anyway */
        {
            g_label_wait_ns += TSC_NS(t0, tsc());
            g_label_timeouts++;
            return false;
        }
        if (spin < 2000)
            __asm__ volatile("pause");
        else
            usleep(100);
    }
}

#include <immintrin.h>
#include <stdlib.h>

/* FF16 port: the game's display buffers are 2:10:10:10 even with SDR output, while LSFG's images are 8:8:8:8. Per
 * 32-bit pixel (layout-agnostic, so the tiling does not matter): 10 -> 8 bits into LSFG's frame image, and the
 * generated 8-bit output back to 10 bits into our display buffer. The real frame keeps its 10 bits: it is saved to a
 * staging copy at copy-in (the game may reuse its buffer while the chain runs) and shown from there.
 * /data/ps5-fg/switches/8bit turns it off (a game with 8-bit buffers). */
static int g_px10 = -1; /* -1 not looked at yet, 1 convert, 0 plain copies */
static void *g_real10 = nullptr;
static bool px10_on(void)
{
    if (g_px10 < 0)
    {
        struct stat st;
        g_px10 = stat("/data/ps5-fg/switches/8bit", &st) == 0 ? 0 : 1;
        /* the 10-bit staging copy serves only the CPU copies: without it (MihawkGen run 2026-12-07: malloc of 33 MB
         * failed once LSFG's backend was not created) the buffers are still 10-bit and the GPU copies convert them; a
         * frame the CPU would have to copy is then shown without generation (do_frame) */
        if (g_px10)
        {
            void *raw = malloc((size_t)g_buf_bytes + 64);
            g_real10 = raw ? (void *)(((uintptr_t)raw + 63) & ~(uintptr_t)63) : nullptr;
        }
        flog("/data/ps5-fg/logs/ps5-worker.txt", "pixel format: %s%s\n",
             g_px10 ? "2:10:10:10 buffers (converted for the generator)" : "8:8:8:8 buffers (switches/8bit)",
             g_px10 && !g_real10 ? ", no CPU staging copy (GPU copies only)" : "");
    }
    return g_px10 == 1;
}
__attribute__((target("avx2"), unused)) static void px_10_to_8(void *dst, const void *src, size_t bytes)
{
    const __m256i m = _mm256_set1_epi32(0xff);
    const __m256i a85 = _mm256_set1_epi32(0x55);
    const __m256i *s = (const __m256i *)src;
    __m256i *d = (__m256i *)dst;
    const size_t n = bytes / 32;
    for (size_t i = 0; i < n; i++)
    {
        const __m256i v = _mm256_loadu_si256(s + i);
        const __m256i r = _mm256_and_si256(_mm256_srli_epi32(v, 2), m);
        const __m256i g = _mm256_and_si256(_mm256_srli_epi32(v, 12), m);
        const __m256i b = _mm256_and_si256(_mm256_srli_epi32(v, 22), m);
        const __m256i a = _mm256_mullo_epi32(_mm256_srli_epi32(v, 30), a85);
        const __m256i o = _mm256_or_si256(_mm256_or_si256(r, _mm256_slli_epi32(g, 8)),
                                          _mm256_or_si256(_mm256_slli_epi32(b, 16), _mm256_slli_epi32(a, 24)));
        _mm256_storeu_si256(d + i, o);
    }
}
/* one pass over the game's buffer: the 10-bit original streamed to the staging copy, the 8-bit conversion into LSFG's
 * frame image (both 32-byte aligned: the staging copy by construction, the image and the display buffers by the GPU) */
__attribute__((target("avx2"))) static void px_in_fused(void *stage, void *frame8, const void *src, size_t bytes)
{
    const __m256i m = _mm256_set1_epi32(0xff);
    const __m256i a85 = _mm256_set1_epi32(0x55);
    const __m256i *s = (const __m256i *)src;
    __m256i *st = (__m256i *)stage;
    __m256i *d = (__m256i *)frame8;
    const size_t n = bytes / 32;
    const bool aligned = ((uintptr_t)frame8 & 31) == 0;
    for (size_t i = 0; i < n; i++)
    {
        const __m256i v = _mm256_load_si256(s + i);
        _mm256_stream_si256(st + i, v);
        const __m256i r = _mm256_and_si256(_mm256_srli_epi32(v, 2), m);
        const __m256i g = _mm256_and_si256(_mm256_srli_epi32(v, 12), m);
        const __m256i b = _mm256_and_si256(_mm256_srli_epi32(v, 22), m);
        const __m256i a = _mm256_mullo_epi32(_mm256_srli_epi32(v, 30), a85);
        const __m256i o = _mm256_or_si256(_mm256_or_si256(r, _mm256_slli_epi32(g, 8)),
                                          _mm256_or_si256(_mm256_slli_epi32(b, 16), _mm256_slli_epi32(a, 24)));
        if (aligned)
            _mm256_stream_si256(d + i, o);
        else
            _mm256_storeu_si256(d + i, o);
    }
    _mm_sfence();
}
/* a plain copy into one of our display buffers with streaming stores (no cache pollution, nothing to flush) */
__attribute__((target("avx2"))) static void px_stream_copy(void *dst, const void *src, size_t bytes)
{
    const __m256i *s = (const __m256i *)src;
    __m256i *d = (__m256i *)dst;
    const size_t n = bytes / 128;
    for (size_t i = 0; i < n; i++, s += 4, d += 4)
    {
        const __m256i a = _mm256_load_si256(s), b = _mm256_load_si256(s + 1);
        const __m256i c = _mm256_load_si256(s + 2), e = _mm256_load_si256(s + 3);
        _mm256_stream_si256(d, a);
        _mm256_stream_si256(d + 1, b);
        _mm256_stream_si256(d + 2, c);
        _mm256_stream_si256(d + 3, e);
    }
    _mm_sfence();
}
__attribute__((target("avx2"))) static void px_8_to_10(void *dst, const void *src, size_t bytes)
{
    const __m256i m = _mm256_set1_epi32(0xff);
    const __m256i *s = (const __m256i *)src;
    __m256i *d = (__m256i *)dst;
    const size_t n = bytes / 32;
    for (size_t i = 0; i < n; i++)
    {
        const __m256i v = _mm256_loadu_si256(s + i);
        const __m256i r = _mm256_and_si256(v, m);
        const __m256i g = _mm256_and_si256(_mm256_srli_epi32(v, 8), m);
        const __m256i b = _mm256_and_si256(_mm256_srli_epi32(v, 16), m);
        const __m256i a = _mm256_srli_epi32(v, 30);
        const __m256i r10 = _mm256_or_si256(_mm256_slli_epi32(r, 2), _mm256_srli_epi32(r, 6));
        const __m256i g10 = _mm256_or_si256(_mm256_slli_epi32(g, 2), _mm256_srli_epi32(g, 6));
        const __m256i b10 = _mm256_or_si256(_mm256_slli_epi32(b, 2), _mm256_srli_epi32(b, 6));
        const __m256i o = _mm256_or_si256(_mm256_or_si256(r10, _mm256_slli_epi32(g10, 10)),
                                          _mm256_or_si256(_mm256_slli_epi32(b10, 20), _mm256_slli_epi32(a, 30)));
        _mm256_stream_si256(d + i, o);
    }
    _mm_sfence();
}

#include "gpucopy.inc"
#if G6_MIHAWK
#include "mihawk.inc"
#define FG_FRAME_MAPPED() mh_frame_mapped()
#define FG_OUTPUT_MAPPED() mh_output_mapped()
#define FG_RECORD(cmd) mh_record(cmd)
#else
#define FG_FRAME_MAPPED() g_backend->FrameMapped()
#define FG_OUTPUT_MAPPED() g_backend->OutputMapped()
#define FG_RECORD(cmd) g_backend->Record(cmd)
#endif

/* the pair guard: this pair was last flipped two frames ago. With at most 1 flip still queued (the
 * last frame's real), both of its buffers are off screen and out of the queue - wait for that,
 * a vblank at a time, up to ~200 ms (run 233835's squares were buffers rewritten while queued) */
static bool pair_busy(int32_t handle, uint64_t pair, bool strict)
{
    const int64_t p = vo_pending(handle);
    if (strict)
        return p > 1;
    if (!g_pair_flipped[pair])
        return false;
    /* queued flips are the newest ones: the pair is out of the queue once no more flips are queued than were
     * submitted after its last one, and off screen once VideoOut shows another buffer */
    const uint64_t newer = g_flip_count - g_pair_last_flip[pair];
    if (p < 0 || (uint64_t)p > newer)
        return true;
    const int32_t cur = vo_current(handle);
    g_cur_buf_last = cur;
    const int32_t a = (int32_t)(g_our_start + pair * 2), b = a + 1;
    if (cur == a || cur == b)
    {
        g_guard_cur_hits++;
        return true;
    }
    return false;
}

static void pair_guard(int32_t handle, uint64_t pair)
{
    struct stat gst;
    const bool strict = stat("/data/ps5-fg/switches/guard-strict", &gst) == 0;
    if (strict)
        g_guard_strict++;
    if (pair_busy(handle, pair, strict))
    {
        const uint64_t w0 = tsc();
        g_guard_waits++;
        bool busy = true;
        for (int i = 0; busy && i < 12; i++)
        {
            (void)sceVideoOutWaitVblank(handle);
            busy = pair_busy(handle, pair, strict);
        }
        if (busy)
            g_guard_timeouts++;
        g_guard_wait_ns += TSC_NS(w0, tsc());
    }
}

static void frame_tail(const label_slot &f, bool generate, bool made, uint64_t t0, uint64_t t1, uint64_t t2,
                       uint64_t t3)
{
    g_copyin_ns += TSC_NS(t0, t1);
    g_gpu_ns += TSC_NS(t1, t2);
    g_copyout_ns += TSC_NS(t2, t3);
    const uint64_t total = TSC_NS(t0, t3);
    if (total < g_total_min)
        g_total_min = total;
    if (total > g_total_max)
        g_total_max = total;
    g_total_acc += total;
    if (g_flips <= 60)
        flog("/data/ps5-fg/logs/ps5-timing.txt",
             "frame %llu label %u gen %d made %d: label-wait-total %llu us, copyin %llu us, chain %llu us, "
             "present (gen+real copies + flips) %llu us, real_rc %d, backlog-real-only so far %llu\n",
             (unsigned long long)g_flips, f.label, generate ? 1 : 0, made ? 1 : 0,
             (unsigned long long)(g_label_wait_ns / 1000), (unsigned long long)(TSC_NS(t0, t1) / 1000),
             (unsigned long long)(TSC_NS(t1, t2) / 1000), (unsigned long long)(TSC_NS(t2, t3) / 1000),
             (int)g_last_real_rc, (unsigned long long)g_real_only);
    else if (TSC_NS(t0, t3) > 28000000ull && g_slow_frames < 120)
    {
        /* teste5: the frames that leave no room for the next one (budget 33.3 ms), with where the time went */
        g_slow_frames++;
        flog("/data/ps5-fg/logs/ps5-timing.txt",
             "SLOW frame %llu gen %d made %d: total %llu us, copyin %llu us, chain+guard %llu us, present %llu us, "
             "guard_waits %llu guard_wait_ms %llu pending %lld cur_buf %d real_only %llu behind %llu\n",
             (unsigned long long)g_flips, generate ? 1 : 0, made ? 1 : 0, (unsigned long long)(TSC_NS(t0, t3) / 1000),
             (unsigned long long)(TSC_NS(t0, t1) / 1000), (unsigned long long)(TSC_NS(t1, t2) / 1000),
             (unsigned long long)(TSC_NS(t2, t3) / 1000), (unsigned long long)g_guard_waits,
             (unsigned long long)(g_guard_wait_ns / 1000000ull), (long long)vo_pending((int32_t)f.handle),
             (int)g_cur_buf_last, (unsigned long long)g_real_only, (unsigned long long)g_behind);
    }
    if ((g_flips % 300) == 0) /* every ~10 s: keep the title's writes few over a long session */
    {
        write_counters("running");
        crash_handler_check();
    }
    if (!g_stopped && g_burst_left > 0 && --g_burst_left == 0)
        stop_loop("burst complete");
}

/* teste6: the pipelined present. Run teste5 showed the chain's wall time at ~22 ms once the game is busy: our
 * submission goes into the same GPU ring behind the game's next frame, and the worker waited for it, then for the
 * pair guard (32.5 ms of 33.3 per frame, so any hiccup cost a generated frame). Now frame N's chain (real copy,
 * generation, generated copy - all on the GPU) is submitted and the worker moves on; its two flips happen when frame
 * N+1's label is in, by which time the chain (ahead of that label in the ring) is done. One frame more latency, no
 * waiting on the GPU. /data/ps5-fg/switches/no-pipeline goes back to teste5's way. */
/* teste7: ps5vk's vkQueueSubmit returns only once the GPU is done (it polls the submission's marker), so with the
 * game busy it held the worker ~22 ms (run teste6: "chain+guard" 20-23 ms, the GPU wait at the next label 0). The
 * submit now runs on its own thread; the worker records, guards, hands it over and moves on. */
alignas(0x4000) static uint8_t g_submit_stack[512u * 1024u];
static void *submit_thread(void *arg)
{
    (void)arg;
    for (;;)
    {
        if (__atomic_load_n(&g_sub_req, __ATOMIC_ACQUIRE) == 1)
        {
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1;
            si.pCommandBuffers = &g_cmd;
            g_sub_rc = (int)vkQueueSubmit(g_queue, 1, &si, VK_NULL_HANDLE);
            __atomic_store_n(&g_sub_req, 2, __ATOMIC_RELEASE);
        }
        else
            usleep(100);
    }
    return nullptr;
}
static void start_submit_thread(void)
{
    g_sub_tried = true;
    pthread_attr_t attr;
    pthread_t th = {};
    int rc_set = -99, rc_create = -99;
    if (pthread_attr_init(&attr) == 0)
    {
        rc_set = pthread_attr_setstack(&attr, g_submit_stack, sizeof(g_submit_stack));
        if (rc_set == 0)
            rc_create = pthread_create(&th, &attr, submit_thread, nullptr);
        pthread_attr_destroy(&attr);
    }
    g_sub_ok = rc_create == 0;
    flog("/data/ps5-fg/logs/ps5-worker.txt", "submit thread: setstack %d create %d -> %s\n", rc_set, rc_create,
         g_sub_ok ? "asynchronous submits" : "submitting on the worker");
}

struct pend_frame
{
    bool valid, made, async;
    label_slot f;
    uint64_t pair;
};
static pend_frame g_pend = {};

static void pend_flush(void)
{
    if (!g_pend.valid)
        return;
    g_pend.valid = false;
    const label_slot &f = g_pend.f;
    const uint64_t w0 = tsc();
    bool made = g_pend.made;
    if (g_pend.async)
    {
        while (__atomic_load_n(&g_sub_req, __ATOMIC_ACQUIRE) == 1)
            usleep(100);
        __atomic_store_n(&g_sub_req, 0, __ATOMIC_RELEASE);
        const uint64_t sw = TSC_NS(w0, tsc());
        g_sub_wait_ns += sw;
        if (sw > g_sub_wait_max_ns)
            g_sub_wait_max_ns = sw;
        if (g_sub_rc != 0)
        {
            g_last_submit_rc = (int64_t)g_sub_rc;
            stop_loop("vkQueueSubmit failed (submit thread)");
            made = false;
        }
    }
    if (vkQueueWaitIdle(g_queue) != VK_SUCCESS)
    {
        stop_loop("vkQueueWaitIdle failed (pipelined chain)");
        made = false;
    }
    const uint64_t w = TSC_NS(w0, tsc());
    g_pipe_wait_ns += w;
    if (w > g_pipe_wait_max_ns)
        g_pipe_wait_max_ns = w;
    const uint64_t gen_index = g_pend.pair * 2, real_index = g_pend.pair * 2 + 1;
    if (made)
    {
        g_generated++;
        g_last_rc = flip_retry((int32_t)f.handle, (int32_t)(g_our_start + gen_index), (int32_t)f.mode,
                               (int64_t)f.arg, 2);
        g_submitted++;
        if (g_last_rc == 0)
            g_submit_ok++;
    }
    g_last_real_rc =
        flip_retry((int32_t)f.handle, (int32_t)(g_our_start + real_index), (int32_t)f.mode, (int64_t)f.arg, 30);
    g_real_flips++;
    if (g_last_real_rc != 0)
    {
        (void)flip_retry((int32_t)f.handle, (int32_t)f.buf, (int32_t)f.mode, (int64_t)f.arg, 30);
        g_real_fallback_flips++;
        stop_loop("a real flip into our buffers failed");
    }
    g_pair_flipped[g_pend.pair] = true;
    g_pair_last_flip[g_pend.pair] = g_flip_count;
}

static void do_frame(const label_slot &f, bool generate)
{
    g_flips++;
    if (!g_stopped)
    {
        /* 60 Hz on the handle while we run (the hook holds the game at 30) */
        g_handle = (int64_t)(int32_t)f.handle;
        g_rate_rc = sceVideoOutSetFlipRate((int32_t)f.handle, 0);
        g_rate_calls++;
    }
    /* 1. the frame is fully rendered once its label is in */
    if (f.label)
        (void)wait_label(f.label);
    /* teste6: the previous frame's flips (its chain ran ahead of this frame's label in the GPU ring) */
    pend_flush();
    const uint64_t t0 = tsc();
    /* v2.0.1 test 3: FF16 went down (no CPU signal - the GPU or the system) opening the map. A hitch in the game's own
     * frames (a menu, the map, a load) now stops generation for ~2 s: only the real frames are shown meanwhile, so no
     * chain of ours runs beside the game's heavy GPU work. /data/ps5-fg/switches/no-hitch-pause turns this off. */
    {
        static uint64_t prev_t0 = 0;
        static int hp_checked = 0, hp_off = 0, hp_long = 0;
        if (!hp_checked)
        {
            struct stat hst;
            hp_off = stat("/data/ps5-fg/switches/no-hitch-pause", &hst) == 0;
            hp_long = stat("/data/ps5-fg/switches/hitch-long", &hst) == 0; /* v2.1: 60 frames as in v2.0.1 */
            hp_checked = 1;
        }
        if (!hp_off && prev_t0 && TSC_NS(prev_t0, t0) > 70000000ull)
        {
            g_hitch_pauses++;
            g_hitch_left = 60;
        }
        prev_t0 = t0;
        {
            static int was_rest = 0;
            const int rest = !ff_power_ok();
            if (rest)
            {
                if (!was_rest)
                    g_rest_events++;
                g_rest_frames++;
                if (g_hitch_left < 2)
                    g_hitch_left = 2;   /* held while the flags say so; then the hitch pause after waking (the gap) */
            }
            was_rest = rest;
        }
        if (g_hitch_left > 0)
        {
            g_hitch_left--;
            g_hitch_frames++;
            generate = false;
        }
    }
    const void *src = (const void *)(uintptr_t)game_buf(f.buf);
    void *frame = FG_FRAME_MAPPED(); /* Input(count): this frame's image, captured before Record */
    g_frame_mapped = frame != nullptr;
    if (!frame || !src)
        generate = false;
    /* v1.1: the copies on the GPU, in the chain's command buffer (gpucopy.inc). The pair and its guard come first:
     * the GPU writes both of the pair's display buffers. */
    const bool px10 = px10_on();
    const uint64_t pair = (g_pair++) % pair_count();
    const uint64_t gen_index = pair * 2, real_index = pair * 2 + 1;
    bool gpu = false;
    bool guarded = false;
    VkBuffer gb_src = VK_NULL_HANDLE, gb_frame = VK_NULL_HANDLE, gb_real = VK_NULL_HANDLE, gb_gen = VK_NULL_HANDLE,
             gb_out = VK_NULL_HANDLE;
    if (generate && gc_ready())
    {
        void *out = g_present_mapped ? g_present_mapped : FG_OUTPUT_MAPPED();
        gb_src = gc_buffer(src);
        gb_frame = gc_buffer(frame);
        gb_real = gc_buffer((const void *)(uintptr_t)g_our_bufs[real_index]);
        gb_gen = gc_buffer((const void *)(uintptr_t)g_our_bufs[gen_index]);
        gb_out = gc_buffer(out);
        gpu = gb_src && gb_frame && gb_real && gb_gen && gb_out && !g_present_mapped;
        /* the pair guard comes after the chain is submitted (step 3): the chain writes none of our display buffers,
         * so the GPU generates while the guard waits for the pair to leave the screen; the display buffers are
         * written by a second command buffer submitted after the guard (run 2026-12-07: the guard ahead of the chain
         * waited on 327 of 1200 frames and pushed generated flips late) */
        if (gpu)
            g_gc_frames++;
    }
    struct stat pst;
    const bool pipe_on = stat("/data/ps5-fg/switches/no-pipeline", &pst) != 0;
    if (generate && gpu && !pipe_on)
        g_pipe_off_frames++;
    if (generate && gpu && pipe_on)
    {
        if (!g_sub_tried)
            start_submit_thread();
        const uint64_t t1 = tsc();
        bool made = false, submitted = false, async = false;
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (vkResetCommandBuffer(g_cmd, 0) == VK_SUCCESS && vkBeginCommandBuffer(g_cmd, &bi) == VK_SUCCESS)
        {
            gc_dispatch(g_cmd, gb_src, gb_real, GC_COPY);                        /* the real frame, 10-bit as is */
            gc_dispatch(g_cmd, gb_src, gb_frame, px10 ? GC_TO8 : GC_COPY);       /* the generator's input */
            gc_barrier(g_cmd);
            made = FG_RECORD(g_cmd);
            if (made)
            {
                gc_barrier(g_cmd);
#if G6_MIHAWK
                struct stat mst;
                const bool ring_only = stat("/data/ps5-fg/switches/mh-ring", &mst) == 0;
                gc_dispatch(g_cmd, ring_only ? gb_frame : gb_out, gb_gen, px10 ? GC_TO10 : GC_COPY);
#else
                gc_dispatch(g_cmd, gb_out, gb_gen, px10 ? GC_TO10 : GC_COPY);
#endif
            }
            gc_barrier(g_cmd);
            if (vkEndCommandBuffer(g_cmd) == VK_SUCCESS)
            {
                /* recorded (no pixels touched yet); the pair must be off screen and out of the queue before the GPU
                 * writes it */
                pair_guard((int32_t)f.handle, pair);
                if (g_sub_ok)
                {
                    __atomic_store_n(&g_sub_req, 1, __ATOMIC_RELEASE);
                    submitted = async = true;
                    g_sub_async++;
                }
                else
                {
                    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
                    si.commandBufferCount = 1;
                    si.pCommandBuffers = &g_cmd;
                    const VkResult r = vkQueueSubmit(g_queue, 1, &si, VK_NULL_HANDLE);
                    if (r == VK_SUCCESS)
                        submitted = true;
                    else
                        g_last_submit_rc = (int64_t)r;
                }
            }
        }
        const uint64_t t2 = tsc();
        if (submitted)
        {
            g_pipe_frames++;
            g_pend.valid = true;
            g_pend.made = made;
            g_pend.async = async;
            g_pend.f = f;
            g_pend.pair = pair;
        }
        else
        {
            /* nothing went to the GPU: the real frame by the CPU, flipped now, and stop */
            stop_loop("the pipelined chain could not be submitted");
            made = false;
            memcpy((void *)(uintptr_t)g_our_bufs[real_index], src, (size_t)g_buf_bytes);
            g_last_real_rc = flip_retry((int32_t)f.handle, (int32_t)(g_our_start + real_index), (int32_t)f.mode,
                                        (int64_t)f.arg, 30);
            g_real_flips++;
            g_pair_flipped[pair] = true;
            g_pair_last_flip[pair] = g_flip_count;
        }
        frame_tail(f, generate, made, t0, t1, t2, tsc());
        return;
    }
    if (generate && !gpu && px10 && !g_real10)
        generate = false; /* the CPU path needs the staging copy it could not get */
    if (generate && !gpu)
        g_gc_cpu_frames++;
    if (generate && !gpu)
    {
        if (px10)
        {
            /* the 10-bit original kept + LSFG's 8-bit copy; streamed (nothing cached to flush) when aligned */
            px_in_fused(g_real10, frame, src, (size_t)g_buf_bytes);
            if (((uintptr_t)frame & 31) != 0)
                ps5vk_flush_cpu_cache(frame, (size_t)g_buf_bytes);
        }
        else
        {
            memcpy(frame, src, (size_t)g_buf_bytes);
            ps5vk_flush_cpu_cache(frame, (size_t)g_buf_bytes);
        }
    }
    const uint64_t t1 = tsc();

    /* 2. the chain */
    bool made = false;
    bool chain_submitted = false, real_copied = false;
    if (generate)
    {
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (vkResetCommandBuffer(g_cmd, 0) == VK_SUCCESS && vkBeginCommandBuffer(g_cmd, &bi) == VK_SUCCESS)
        {
            if (gpu)
            {
                /* the game's frame into the generator's frame image (8-bit) */
                gc_dispatch(g_cmd, gb_src, gb_frame, px10 ? GC_TO8 : GC_COPY);
                gc_barrier(g_cmd);
            }
            made = FG_RECORD(g_cmd);
            const VkResult end_rc = vkEndCommandBuffer(g_cmd);
            if (end_rc != VK_SUCCESS)
            {
                g_last_submit_rc = (int64_t)end_rc;
                stop_loop("vkEndCommandBuffer failed");
                made = false;
            }
            else
            {
                /* FF16: submit only; the real frame's copy below runs on the CPU while the GPU works */
                VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
                si.commandBufferCount = 1;
                si.pCommandBuffers = &g_cmd;
                const VkResult r = vkQueueSubmit(g_queue, 1, &si, VK_NULL_HANDLE);
                if (r != VK_SUCCESS)
                {
                    g_last_submit_rc = (int64_t)r;
                    stop_loop("vkQueueSubmit failed (chain)");
                    made = false;
                }
                else
                    chain_submitted = true;
            }
        }
        else
            stop_loop("command buffer reset/begin failed");
    }
    else
        g_real_only++;
    /* 3. present: generated then real, from one of two pairs of our display buffers (the pair a frame
     * uses was last on screen two frames ago). Both carry the game's flipArg (runs 223919+ flipped
     * generated frames with it without trouble); the real one is what the game's flip events count. */
    if (!guarded)
        pair_guard((int32_t)f.handle, pair);
    if (gpu && chain_submitted)
    {
        /* the pair is off screen: the real frame and the generated one into its display buffers, behind the chain on
         * the same queue */
        VkCommandBufferBeginInfo bi2 = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bool ok2 = vkResetCommandBuffer(g_cmd2, 0) == VK_SUCCESS && vkBeginCommandBuffer(g_cmd2, &bi2) == VK_SUCCESS;
        if (ok2)
        {
            gc_dispatch(g_cmd2, gb_src, gb_real, GC_COPY);
            if (made)
            {
                /* LSFG's generated frame into the pair's generated buffer (10-bit) */
                gc_barrier(g_cmd2);
#if G6_MIHAWK
                /* diagnostic: /data/ps5-fg/switches/mh-ring shows this frame's ring image (copy-in + copy-out, no network) */
                struct stat mst;
                const bool ring_only = stat("/data/ps5-fg/switches/mh-ring", &mst) == 0;
                gc_dispatch(g_cmd2, ring_only ? gb_frame : gb_out, gb_gen, px10 ? GC_TO10 : GC_COPY);
#else
                gc_dispatch(g_cmd2, gb_out, gb_gen, px10 ? GC_TO10 : GC_COPY);
#endif
                gc_barrier(g_cmd2);
            }
            gc_barrier(g_cmd2);
            ok2 = vkEndCommandBuffer(g_cmd2) == VK_SUCCESS;
        }
        VkSubmitInfo si2 = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si2.commandBufferCount = 1;
        si2.pCommandBuffers = &g_cmd2;
        if (ok2 && vkQueueSubmit(g_queue, 1, &si2, VK_NULL_HANDLE) == VK_SUCCESS)
            real_copied = true;
        else
            made = false; /* the real frame then goes by the CPU below; no generated flip */
    }
    /* FF16: the real frame (10-bit staging copy) into its buffer while the chain runs on the GPU */
    else if (!gpu && generate && frame && px10_on())
    {
        px_stream_copy((void *)(uintptr_t)g_our_bufs[real_index], g_real10, (size_t)g_buf_bytes);
        real_copied = true;
    }
    if (chain_submitted && vkQueueWaitIdle(g_queue) != VK_SUCCESS)
    {
        stop_loop("vkQueueWaitIdle failed (chain)");
        made = false;
    }
    const uint64_t t2 = tsc();
    if (made)
        g_generated++;
#if G6_MIHAWK
    /* diagnostic: the same words in each buffer of the chain, for the first generated frames and then every ~20 s */
    if (gpu && made && (g_mh_made <= 3 || (g_mh_made % 600) == 0))
    {
        const void *bufs[5] = {src, frame, FG_OUTPUT_MAPPED(), (const void *)(uintptr_t)g_our_bufs[gen_index],
                               (const void *)(uintptr_t)g_our_bufs[real_index]};
        static const char *const names[5] = {"game", "ring", "out", "gen", "real"};
        flog(MH_LOG, "mihawk px: frame %llu px10 %d\n", (unsigned long long)g_mh_made, px10 ? 1 : 0);
        for (int b = 0; b < 5; b++)
        {
            const uint32_t *w = (const uint32_t *)bufs[b];
            const size_t at = (size_t)(g_buf_bytes / 2) & ~(size_t)63;
            ps5vk_flush_cpu_cache((const uint8_t *)w + at, 64);
            ps5vk_flush_cpu_cache(w, 64);
            const uint32_t *m = (const uint32_t *)((const uint8_t *)w + at);
            flog(MH_LOG, "  %-4s %p: %08x %08x %08x %08x | mid %08x %08x %08x %08x\n", names[b], (const void *)w, w[0],
                 w[1], w[2], w[3], m[0], m[1], m[2], m[3]);
        }
    }
#endif

    if (made)
    {
        void *out = g_present_mapped ? g_present_mapped : FG_OUTPUT_MAPPED();
        if (out)
        {
            if (!gpu) /* else the GPU converted it into our buffer, last in the chain */
            {
                ps5vk_flush_cpu_cache(out, (size_t)g_buf_bytes);
                if (px10_on())
                    px_8_to_10((void *)(uintptr_t)g_our_bufs[gen_index], out, (size_t)g_buf_bytes);
                else
                    memcpy((void *)(uintptr_t)g_our_bufs[gen_index], out, (size_t)g_buf_bytes);
            }
            /* a generated frame is worth 2 vblanks of retrying, no more */
            g_last_rc = flip_retry((int32_t)f.handle, (int32_t)(g_our_start + gen_index), (int32_t)f.mode,
                                   (int64_t)f.arg, 2);
            g_submitted++;
            if (g_last_rc == 0)
                g_submit_ok++;
        }
    }
    /* the real frame: LSFG's copy of it when it ran (the game's buffer may already be in use again),
     * else the game's buffer itself */
    const void *real = gpu ? src : generate && frame ? (px10_on() ? (const void *)g_real10 : (const void *)frame) : src;
    if (real)
    {
        if (real_copied)
            ; /* already in its buffer (copied while the chain ran) */
        else if (px10_on() && real == g_real10)
            px_stream_copy((void *)(uintptr_t)g_our_bufs[real_index], real, (size_t)g_buf_bytes);
        else
            memcpy((void *)(uintptr_t)g_our_bufs[real_index], real, (size_t)g_buf_bytes);
        /* the real frame must reach the screen: retry up to 30 vblanks (~0.5 s) */
        g_last_real_rc = flip_retry((int32_t)f.handle, (int32_t)(g_our_start + real_index), (int32_t)f.mode,
                                    (int64_t)f.arg, 30);
        g_real_flips++;
        if (g_last_real_rc != 0)
        {
            /* our buffers refused (e.g. the game re-registered its display buffers after rest
             * mode): flip the game's own buffer for this frame so it is not lost, and stop */
            (void)flip_retry((int32_t)f.handle, (int32_t)f.buf, (int32_t)f.mode, (int64_t)f.arg, 30);
            g_real_fallback_flips++;
            stop_loop("a real flip into our buffers failed");
        }
    }
    if (g_flips <= 12)
    {
        /* teste5: the raw flip status after this frame's flips, to check where currentBuffer sits */
        uint64_t st[16] = {0};
        const int32_t src_rc = sceVideoOutGetFlipStatus((int32_t)f.handle, st);
        flog("/data/ps5-fg/logs/ps5-timing.txt",
             "status frame %llu rc %d pair %llu (bufs %d,%d): %llx %llx %llx %llx %llx %llx %llx %llx\n",
             (unsigned long long)g_flips, (int)src_rc, (unsigned long long)pair, (int)(g_our_start + gen_index),
             (int)(g_our_start + real_index), (unsigned long long)st[0], (unsigned long long)st[1],
             (unsigned long long)st[2], (unsigned long long)st[3], (unsigned long long)st[4],
             (unsigned long long)st[5], (unsigned long long)st[6], (unsigned long long)st[7]);
    }
    /* the pair's buffers are now the newest flips (or were refused, which leaves them free) */
    g_pair_flipped[pair] = true;
    g_pair_last_flip[pair] = g_flip_count;
    const uint64_t t3 = tsc();

    frame_tail(f, generate, made, t0, t1, t2, t3);
}

typedef uint64_t (*fn6)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static uint64_t flip_hook(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    if (g_loop_ready && !g_stopped)
    {
        /* our 30 fps lock (the handle's flip rate is 60 Hz while the loop runs) */
        const uint64_t now = tsc();
        if (g_loop_start_tsc == 0)
            g_loop_start_tsc = now;
        if (g_last_flip_tsc != 0)
        {
            const uint64_t due = g_last_flip_tsc + g_period_ticks;
            if (now < due)
            {
                for (;;)
                {
                    const uint64_t t = tsc();
                    if (t >= due)
                        break;
                    const uint64_t left_ns = TSC_NS(t, due);
                    if (left_ns > 1500000ull)
                        usleep((unsigned)((left_ns - 1000000ull) / 1000ull));
                    else
                        __asm__ volatile("pause");
                }
                g_limit_wait_ns += TSC_NS(now, tsc());
                g_limited++;
                g_last_flip_tsc = due;
            }
            else
                g_last_flip_tsc = now;
        }
        else
            g_last_flip_tsc = now;

        /* back-pressure from the display: while VideoOut still holds more than 2 of our flips (one
         * frame's generated + real), wait - at most 100 ms (run 233835 overflowed its queue) */
        {
            const uint64_t w0 = tsc();
            int64_t p = vo_pending((int32_t)b);
            int spins = 0;
            while (p > 2 && spins < 200)
            {
                usleep(500);
                p = vo_pending((int32_t)b);
                spins++;
            }
            if (spins)
            {
                g_bp_waits++;
                g_bp_wait_ns += TSC_NS(w0, tsc());
            }
        }
        /* run 231427: the loop can stop during the waits above; a frame published after the
         * worker has exited would lose its flip - so check again, and let the game flip it itself */
        if (g_stopped)
            return ((fn6)g_orig_setflip)(a, b, c, d, e, f);
        /* the label instead of the flip, unless the worker is too far behind to take more */
        const uint64_t n = g_flip_seq + 1;
        if (n - g_worker_done < FLIP_RING - 2)
        {
            uint32_t *const flush = sceAgcCbReleaseMem((void *)a, 45, 12, 1, 0, nullptr, 0, 0, 0, 1, 0, 0);
            uint32_t *const done = flush ? sceAgcCbReleaseMem((void *)a, 40, 0x30c, 0, 0, (void *)g_label, 1,
                                                              (uint64_t)(uint32_t)n, 0, 0, 0, 0)
                                         : nullptr;
            if (done)
            {
                label_slot *const slot = &g_lslots[n % FLIP_RING];
                slot->handle = b;
                slot->buf = c;
                slot->mode = d;
                slot->arg = e;
                slot->label = (uint32_t)n;
                __atomic_store_n(&g_flip_seq, n, __ATOMIC_RELEASE);
                g_hook_calls++;
                return (uint64_t)(uintptr_t)done;
            }
        }
        /* fall back: the game's own flip for this frame. Too far behind is a pause (the toggle
         * re-arms); AGC refusing the label is an error stop. */
        g_label_fallbacks++;
        if (n - g_worker_done >= FLIP_RING - 2)
            fg_pause("worker too far behind");
        else
            stop_loop("AGC refused the label");
    }
    return ((fn6)g_orig_setflip)(a, b, c, d, e, f);
}

/* the frame worker: every published frame, in order (each one's flip is ours to do) */
static void *frame_worker(void *arg)
{
    (void)arg;
    uint64_t done = __atomic_load_n(&g_flip_seq, __ATOMIC_ACQUIRE);
    g_worker_done = done;
    /* run 230716: the first chain in label mode hung - the game's last GPU-flipped buffer was still
     * on screen, the game's next frame renders into it and its GPU work waits for it to leave the
     * screen, and our chain queued behind that wait. So the first frame is flipped real-only: the
     * screen moves to our buffers, and from then on the game's own buffers are never displayed. */
    bool first = true;
    bool want = true;
    uint64_t next_poll = 0;
    uint64_t idle_since = 0; /* when the worker last saw nothing pending while paused */
    for (;;)
    {
        /* the owner's toggle, twice a second: the directory /data/ps5-fg/switches/off means off */
        const uint64_t now = tsc();
        if (now >= next_poll)
        {
            want = fg_wanted();
            next_poll = now + NS_TO_TSC(500000000ull);
        }
        const uint64_t s = __atomic_load_n(&g_flip_seq, __ATOMIC_ACQUIRE);
        if (s != done)
        {
            /* a published frame (its flip is ours to do), in order */
            idle_since = 0;
            const uint64_t next = done + 1;
            const label_slot slot = g_lslots[next % FLIP_RING];
            /* the first frame after arming, behind by a frame or more, or paused: real flip only */
            if (!first && !g_stopped && s != next)
                g_behind++;
            do_frame(slot, !first && !g_stopped && s == next);
            first = false;
            done = next;
            g_worker_done = done;
            continue;
        }
        if (!g_stopped)
        {
            if (!want)
                fg_pause("toggled off");
            /* teste6: a pending frame whose successor is late (a loading screen) is flipped after 50 ms */
            if (g_pend.valid)
            {
                if (idle_since == 0)
                    idle_since = tsc();
                else if (TSC_NS(idle_since, tsc()) > 50000000ull)
                {
                    pend_flush();
                    idle_since = 0;
                }
            }
            usleep(250);
            continue;
        }
        /* teste6: paused or stopped - the last pending frame goes to the screen before the game's own flips */
        pend_flush();
        /* paused (or stopped for good). A hook already past its g_stopped check may still publish
         * one frame, so arm again only after 100 ms with nothing pending. */
        if (want && !g_fatal)
        {
            if (idle_since == 0)
                idle_since = tsc();
            else if (TSC_NS(idle_since, tsc()) > 100000000ull)
            {
                first = true; /* the game's own buffer is on screen again: the first frame goes real-only */
                g_last_flip_tsc = 0;
                g_loop_end_tsc = 0;
                g_arms++;
                g_stopped = false; /* the hook takes the next frame */
                idle_since = 0;
                write_counters("armed (toggle on)");
            }
            usleep(1000);
            continue;
        }
        idle_since = 0;
        usleep(20000); /* off: look again at the toggle, cheaply */
    }
    return nullptr;
}
