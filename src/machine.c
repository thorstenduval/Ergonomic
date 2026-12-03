/* Machine glue: device wiring and the slice-based run loop. */
#include "emu.h"
#include <stdio.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>
#include "log.h"
#include "png.h"
#include "net.h"

void machine_attach_devices(emu_t *e) {
    pic_attach(e);
    pit_attach(e);
    cmos_attach(e);
    pci_attach(e);
    dma_attach(e);
    superio_attach(e);
    vbios_attach(e);
    cyrix_attach(e);
    gpio_attach(e);
    ohci_attach(e);
    ide_attach(e);
    uart_attach(e, &e->com1, 0x3F8, 4, "COM1");
    uart_attach(e, &e->com2, 0x2F8, 3, "COM2");
}

/* Per-address-space activity, printed every 10 virtual seconds so a stuck
 * boot shows which process is running (or that all are idle). */
static struct { uint32_t cr3; unsigned n; uint32_t last_eip; } g_cr3[64];
static unsigned g_ncr3;
static uint64_t g_next_report_ns = 10000000000ull;
static unsigned g_idle;

extern uint32_t g_view_cr3;
/* Name of the process owning an address space, via libc's __progname. */
const char *machine_proc_name(emu_t *e, uint32_t cr3, char *buf, size_t n) {
    uint32_t p = 0;
    buf[0] = 0;
    g_view_cr3 = cr3;
    if (cpu_vread(e, 0xb034c16c, &p, 4) == 0 && p) {
        uint8_t tmp[64] = {0};
        if (cpu_vread(e, p, tmp, 48) == 0 || cpu_vread(e, p, tmp, 16) == 0) {
            size_t k = 0;
            for (; k < n - 1 && tmp[k] >= 32 && tmp[k] < 127; k++) buf[k] = (char)tmp[k];
            buf[k] = 0;
        }
    }
    g_view_cr3 = 0;
    return buf;
}

static void cr3_sample(emu_t *e) {
    uint32_t cr3 = cpu_reg(e, UC_X86_REG_CR3), eip = cpu_reg(e, UC_X86_REG_EIP);
    unsigned i;
    for (i = 0; i < g_ncr3 && g_cr3[i].cr3 != cr3; i++) {}
    if (i == g_ncr3) {
        if (g_ncr3 == 64) return;
        g_cr3[g_ncr3].cr3 = cr3; g_cr3[g_ncr3].n = 0; g_ncr3++;
    }
    g_cr3[i].n++;
    g_cr3[i].last_eip = eip;
    if (e->vtime_ns >= g_next_report_ns) {
        char line[2048]; int n = 0;
        g_next_report_ns += 10000000000ull;
        for (unsigned k = 0; k < g_ncr3; k++) {
            if (g_cr3[k].n && n < 1900) { char nm[40]; n += snprintf(line + n, sizeof(line) - (size_t)n, " %s(%08x):%u@%08x", machine_proc_name(e, g_cr3[k].cr3, nm, sizeof nm), g_cr3[k].cr3, g_cr3[k].n, g_cr3[k].last_eip); }
            g_cr3[k].n = 0;
        }
        LOG("ACT", "t=%llus idle_slices=%u:%s", (unsigned long long)(e->vtime_ns / 1000000000ull), g_idle, line);
        g_idle = 0;
        flash_report(e);
        flash_save(e);
        if (getenv("ERGO_TRACE_PROC")) cpu_kcall_report(e);
    }
}

/* Debug: ERGO_POKE="proc:addr:value" writes a dword into a process once it is up (after 20 virtual s). */
static void poke_debug(emu_t *e) {
    static int done; static const char *spec; static int init;
    if (!init) { init = 1; spec = getenv("ERGO_POKE"); }
    if (!spec || done || e->vtime_ns < 20000000000ull) return;
    char name[40]; unsigned long addr, val;
    const char *c1 = strchr(spec, ':');
    if (!c1 || (size_t)(c1 - spec) >= sizeof name) { done = 1; return; }
    memcpy(name, spec, (size_t)(c1 - spec)); name[c1 - spec] = 0;
    if (sscanf(c1 + 1, "%lx:%lx", &addr, &val) != 2) { done = 1; return; }
    for (unsigned k = 0; k < g_ncr3; k++) {
        char nm[40];
        machine_proc_name(e, g_cr3[k].cr3, nm, sizeof nm);
        if (!strcmp(nm, name)) {
            uint32_t v = (uint32_t)val;
            g_view_cr3 = g_cr3[k].cr3;
            cpu_vwrite(e, (uint32_t)addr, &v, 4);
            g_view_cr3 = 0;
            LOG("POKE", "%s[0x%lx] = 0x%lx", name, addr, val);
            done = 1;
            return;
        }
    }
}

/* Periodic screenshots (--shot-every): prefix_NNN.png every N virtual seconds. */
static uint64_t g_shot_every_ns, g_next_shot_ns; static const char *g_shot_prefix; static unsigned g_shot_n;
void machine_set_shots(const char *prefix, unsigned seconds) { g_shot_prefix = prefix; g_shot_every_ns = (uint64_t)seconds * 1000000000ull; g_next_shot_ns = g_shot_every_ns; }
static void shots_update(emu_t *e) {
    if (!g_shot_every_ns || e->vtime_ns < g_next_shot_ns) return;
    static uint32_t px[1024 * 768]; static uint8_t rgb[1024 * 768 * 3];
    int w = 0, h = 0; char path[512];
    g_next_shot_ns += g_shot_every_ns;
    if (video_frame(e, px, &w, &h) != 0) return;
    for (int i = 0; i < w * h; i++) { rgb[3 * i] = (uint8_t)(px[i] >> 16); rgb[3 * i + 1] = (uint8_t)(px[i] >> 8); rgb[3 * i + 2] = (uint8_t)px[i]; }
    snprintf(path, sizeof path, "%s_%03u.png", g_shot_prefix, g_shot_n++);
    png_write_rgb(path, rgb, w, h);
}

static void profile_sample(emu_t *e) {
    { static uint64_t rs; static int init; if (!init) { init = 1; rs = getenv("ERGO_PROF_RESET_AT") ? strtoull(getenv("ERGO_PROF_RESET_AT"), 0, 0) * 1000000000ull : 0; } if (rs && e->vtime_ns >= rs) { e->nprof = 0; rs = 0; } }
    shots_update(e);
    poke_debug(e);
    cr3_sample(e);
    uint32_t eip = cpu_reg(e, UC_X86_REG_EIP) & ~0xFu;
    uint32_t cr3 = cpu_reg(e, UC_X86_REG_CR3);
    { /* is the touch-calibration app ("Calib") running? */
        static uint32_t c_cr3; static uint64_t c_at; static int c_is;
        extern volatile uint64_t g_calib_until;
        if (cr3 != c_cr3 || e->vtime_ns > c_at + 2000000000ull) {
            char nm[40] = {0};
            machine_proc_name(e, cr3, nm, sizeof nm);
            c_is = strncmp(nm, "Calib", 5) == 0; c_cr3 = cr3; c_at = e->vtime_ns;
        }
        if (c_is) g_calib_until = e->vtime_ns + 8000000000ull;
    }
    for (unsigned i = 0; i < e->nprof; i++) {
        if (e->prof[i].cs_eip == eip && e->prof[i].cr3 == cr3) {
            e->prof[i].n++;
            return;
        }
    }
    if (e->nprof < 512) {
        e->prof[e->nprof].cs_eip = eip;
        e->prof[e->nprof].cr3 = cr3;
        e->prof[e->nprof].n = 1;
        e->nprof++;
    }
}

void machine_profile_report(emu_t *e) {
    for (unsigned k = 0; k < 10 && k < e->nprof; k++) {
        unsigned best = k;
        for (unsigned i = k + 1; i < e->nprof; i++) {
            if (e->prof[i].n > e->prof[best].n) best = i;
        }
        __typeof__(e->prof[0]) t = e->prof[k];
        e->prof[k] = e->prof[best];
        e->prof[best] = t;
        LOG("PROF", "eip=%08x cr3=%08x samples=%u", e->prof[k].cs_eip, e->prof[k].cr3, e->prof[k].n);
    }
}

static uint64_t host_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* Scheduled stylus taps (test / scripting): press at start_ns for dur_ns. */
static struct { int x, y; uint64_t start, dur; } g_taps[64];
static unsigned g_ntaps;
void machine_add_tap(int x, int y, uint64_t start_ns, uint64_t dur_ns) {
    if (g_ntaps < 64) { g_taps[g_ntaps].x = x; g_taps[g_ntaps].y = y; g_taps[g_ntaps].start = start_ns; g_taps[g_ntaps].dur = dur_ns; g_ntaps++; }
}
static void taps_update(emu_t *e) {
    for (unsigned i = 0; i < g_ntaps; i++) {
        if (e->vtime_ns >= g_taps[i].start && e->vtime_ns < g_taps[i].start + g_taps[i].dur) { input_pointer(e, g_taps[i].x, g_taps[i].y, 1); return; }
        if (e->vtime_ns >= g_taps[i].start + g_taps[i].dur && e->vtime_ns < g_taps[i].start + g_taps[i].dur + 20000000ull && e->in_down) { input_pointer(e, e->in_x, e->in_y, 0); return; }
    }
}

/* Headless helper (--autocal): finds the dark calibration target in the frame
 * and taps its centre, so a first-boot calibration can run unattended. */
static int g_autocal; void machine_set_autocal(int on) { g_autocal = on; }
static void autocal_update(emu_t *e) {
    static uint64_t next_look, tap_until, last_tap_end; static int px_prev = -1, py_prev = -1, stable, tapping, tx, ty;
    if (!g_autocal) return;
    if (tapping) {
        if (e->vtime_ns >= tap_until) { input_pointer(e, tx, ty, 0); tapping = 0; last_tap_end = e->vtime_ns; }
        return;
    }
    if (e->vtime_ns < next_look) return;
    next_look = e->vtime_ns + 500000000ull;
    static uint32_t px[1024 * 768]; int w = 0, h = 0;
    if (video_frame(e, px, &w, &h) != 0) return;
    long n = 0, sx = 0, sy = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        uint32_t c = px[y * w + x]; int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
        if (r < 90 && g < 110 && b < 130) { n++; sx += x; sy += y; }
    }
    if (n < 150 || n > 3000) { stable = 0; px_prev = -1; return; }
    int cx = (int)(sx / n), cy = (int)(sy / n);
    if (px_prev >= 0 && abs(cx - px_prev) < 4 && abs(cy - py_prev) < 4) stable++; else stable = 0;
    px_prev = cx; py_prev = cy;
    if (stable >= 3 && e->vtime_ns > last_tap_end + 2000000000ull) {
        static int last_cx = -1, last_cy = -1, same;
        int sx3 = cx < 320 ? 1 : -1, sy3 = cy < 240 ? 1 : -1; /* the target centre sits ~3px inside the spinner centroid */
        int off[6][2] = {{3*sx3,3*sy3},{0,0},{5*sx3,5*sy3},{3*sx3,0},{0,3*sy3},{-3*sx3,-3*sy3}};
        if (abs(cx - last_cx) < 4 && abs(cy - last_cy) < 4) same++; else same = 0;
        last_cx = cx; last_cy = cy;
        tx = cx + off[same % 6][0]; ty = cy + off[same % 6][1];
        if (same >= 6) { int gi = same - 6; tx = cx + ((gi % 9) - 4) * 5; ty = cy + ((gi / 9) % 9 - 4) * 5; } /* scan around the spinner */
        if (tx < 0) tx = 0; if (ty < 0) ty = 0; if (tx > 639) tx = 639; if (ty > 479) ty = 479;
        tapping = 1; tap_until = e->vtime_ns + 900000000ull; stable = 0;
        input_pointer(e, tx, ty, 1);
        LOG("AUTOCAL", "tap target at (%d,%d) n=%ld", tx, ty, n);
    }
}

/* Scheduled front-panel presses (--press): down at start, up 150 ms later. */
static struct { uint64_t t; int btn; int stage; } g_press[16]; static unsigned g_npress;
void machine_add_press(uint64_t ns, int btn) { if (g_npress < 16) { g_press[g_npress].t = ns; g_press[g_npress].btn = btn; g_press[g_npress].stage = 0; g_npress++; } }
static void press_update(emu_t *e) {
    for (unsigned i = 0; i < g_npress; i++) {
        if (g_press[i].stage == 0 && e->vtime_ns >= g_press[i].t) { front_button(e, g_press[i].btn, 1); g_press[i].stage = 1; }
        else if (g_press[i].stage == 1 && e->vtime_ns >= g_press[i].t + 150000000ull) { front_button(e, g_press[i].btn, 0); g_press[i].stage = 2; }
    }
}

/* Guest activity (0..100): share of recent virtual time the CPU was busy rather than halted. */
volatile int g_busy_pct;
static void busy_account_host(uint64_t cpu_host_ns) {
    static uint64_t win_start, acc;
    uint64_t now = host_ns();
    if (!win_start) win_start = now;
    acc += cpu_host_ns;
    if (now - win_start >= 150000000ull) {
        int pct = (int)(100 * acc / (now - win_start)); if (pct > 100) pct = 100;
        g_busy_pct = pct; acc = 0; win_start = now;
    }
}
static void busy_account(uint64_t busy_ns, uint64_t idle_ns) {
    (void)busy_ns; (void)idle_ns;
}

uc_err machine_run(emu_t *e, uint64_t budget) {
    uint64_t host0 = host_ns();
    if (getenv("ERGO_NS_PER_INSN")) g_ns_per_insn = strtoull(getenv("ERGO_NS_PER_INSN"), 0, 0);
    uint64_t host_limit = getenv("ERGO_HOST_SECS") ? strtoull(getenv("ERGO_HOST_SECS"), 0, 0) * 1000000000ull : 0;
    uint64_t done = 0;
    uc_err err = UC_ERR_OK;
    while (done < budget && !e->stop_reason && !(e->limit_ns && e->vtime_ns >= e->limit_ns)) {
        uint64_t n;
        int halted;
        if (host_limit && host_ns() - host0 > host_limit) break;
        if (g_ntaps) taps_update(e);
        autocal_update(e);
        if (g_npress) press_update(e);
        input_drain(e);
        gpio_poll(e);
        ir_poll(e);
        ohci_poll(e);
        { static unsigned ns; if ((++ns & 7) == 0) net_poll(e); }
        ir_type_poll(e);
        cpu_update_irq(e);
        uint64_t el;
        uint64_t th0 = host_ns();
        err = cpu_run(e, SLICE_INSNS, &el);
        uint64_t th_cpu = host_ns() - th0;
        { static unsigned slices; if (++slices % 20000 == 0) LOG("RUN", "slice %u vtime=%llums eip=%08x el=%lluus", slices, (unsigned long long)(e->vtime_ns / 1000000), cpu_reg(e, UC_X86_REG_EIP), (unsigned long long)(el / 1000)); }
        cpu_status(e, &n, &halted);
        busy_account_host(halted ? 0 : th_cpu);
        n = el / NS_PER_INSN; /* nominal instruction count for the budget */
        if (halted) {
            /* HLT with nothing pending: skip virtual time to the next timer
             * event instead of spinning. */
            uint64_t next = e->pit.ch[0].next_irq_ns;
            g_idle++;
            uint64_t t0v = e->vtime_ns;
            e->vtime_ns = next > e->vtime_ns ? next : e->vtime_ns + 100000;
            busy_account(el, e->vtime_ns - t0v);
            done += 1000; /* keeps the budget finite across long idles */
        } else {
            e->vtime_ns += el;
            busy_account(el, 0);
            done += n;
        }
        e->insns += n;
        profile_sample(e);
        pit_tick(e);
        if (e->pace) {
            /* Real-time pacing against a persistent anchor (virtual time == host
             * time since the anchor); if the guest fell behind, re-anchor instead
             * of racing to catch up. */
            static uint64_t anchor; static int have;
            uint64_t now = host_ns();
            if (!have) { anchor = now - e->vtime_ns; have = 1; }
            uint64_t target = now - anchor;
            if (e->vtime_ns > target + 1000000ull) {
                uint64_t d = e->vtime_ns - target; struct timespec ts = {0, (long)(d > 20000000ull ? 20000000ull : d)};
                nanosleep(&ts, 0);
            } else if (target > e->vtime_ns + 250000000ull) {
                anchor = now - e->vtime_ns;
            }
        }
        if (err != UC_ERR_OK) {
            break;
        }
    }
    return err;
}
