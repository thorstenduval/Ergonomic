/* ergo: 3Com Audrey emulator, headless driver (window comes later). */
#include "emu.h"
#include "log.h"
#include "png.h"

#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

extern uint32_t g_view_cr3;

int main(int argc, char **argv) {
    const char *path = 0;
    uint64_t budget = 100000000ull;
    unsigned trace = 0, trace_k = 0;
    uint32_t trace_addr = 0;
    uint32_t breaks[16];
    unsigned nbreaks = 0;
    unsigned long dumps[8][2];
    unsigned ndumps = 0;
    unsigned long vdumps[8][2];
    unsigned nvdumps = 0;
    unsigned long dis_at[8];
    unsigned ndis = 0;
    int verbose_startup = 0;
    uint64_t emu_limit_ns = 0;
    const char *ramgrep = 0;
    int pace = 0;
    const char *shot_path = 0, *state_path = 0, *cf_path = 0;
    unsigned long str_lo = 0, str_hi = 0;
    emu_t emu;
    uc_err err;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--insns") && i + 1 < argc) {
            budget = strtoull(argv[++i], 0, 0);
        } else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) {
            emu_limit_ns = strtoull(argv[++i], 0, 0) * 1000000000ull;
        } else if (!strcmp(argv[i], "--trace") && i + 1 < argc) {
            trace = (unsigned)strtoul(argv[++i], 0, 0);
        } else if (!strcmp(argv[i], "--trace-at") && i + 1 < argc) {
            /* ADDR:K -- start the --trace window at the K-th hit of ADDR */
            trace_addr = (uint32_t)strtoul(argv[++i], 0, 0);
            const char *c = strchr(argv[i], ':');
            trace_k = c ? (unsigned)strtoul(c + 1, 0, 0) : 1;
        } else if (!strcmp(argv[i], "--break") && i + 1 < argc && nbreaks < 16) {
            breaks[nbreaks++] = (uint32_t)strtoul(argv[++i], 0, 0);
        } else if (!strcmp(argv[i], "--dump") && i + 1 < argc && ndumps < 8) {
            dumps[ndumps][0] = strtoul(argv[i + 1], 0, 0);
            const char *c = strchr(argv[i + 1], ',');
            dumps[ndumps][1] = c ? strtoul(c + 1, 0, 0) : 64;
            ndumps++;
            i++;
        } else if (!strcmp(argv[i], "--dis") && i + 1 < argc && ndis < 8) {
            dis_at[ndis++] = strtoul(argv[++i], 0, 0);
        } else if (!strcmp(argv[i], "--ramgrep") && i + 1 < argc) {
            ramgrep = argv[++i];
        } else if (!strcmp(argv[i], "--tap") && i + 1 < argc) {
            /* x,y,seconds[,duration_ms] */
            int tx = 0, ty = 0; double ts = 0, td = 1000;
            if (sscanf(argv[++i], "%d,%d,%lf,%lf", &tx, &ty, &ts, &td) >= 3) machine_add_tap(tx, ty, (uint64_t)(ts * 1e9), (uint64_t)(td * 1e6));
        } else if (!strcmp(argv[i], "--pace")) {
            pace = 1;
        } else if (!strcmp(argv[i], "--cf") && i + 1 < argc) {
            cf_path = argv[++i];
        } else if (!strcmp(argv[i], "--press") && i + 2 < argc) {
            /* SECONDS BUTTON : press a front-panel button (0-8) */
            machine_add_press((uint64_t)(strtod(argv[i + 1], 0) * 1e9), atoi(argv[i + 2]));
            i += 2;
        } else if (!strcmp(argv[i], "--autocal")) {
            machine_set_autocal(1);
        } else if (!strcmp(argv[i], "--type") && i + 2 < argc) {
            /* SECONDS TEXT */
            ir_type_text(argv[i + 2], (uint64_t)(strtod(argv[i + 1], 0) * 1e9));
            i += 2;
        } else if (!strcmp(argv[i], "--shot-every") && i + 2 < argc) {
            /* SECONDS PREFIX */
            unsigned sec = (unsigned)strtoul(argv[i + 1], 0, 0);
            machine_set_shots(argv[i + 2], sec);
            i += 2;
        } else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc) {
            shot_path = argv[++i];
        } else if (!strcmp(argv[i], "--cr3") && i + 1 < argc) {
            g_view_cr3 = (uint32_t)strtoul(argv[++i], 0, 16);
        } else if (!strcmp(argv[i], "--strings") && i + 1 < argc) {
            str_lo = strtoul(argv[i + 1], 0, 0);
            const char *c = strchr(argv[i + 1], ',');
            str_hi = c ? strtoul(c + 1, 0, 0) : str_lo + 0x10000;
            i++;
        } else if (!strcmp(argv[i], "--startup-verbose")) {
            verbose_startup = 1;
        } else if (!strcmp(argv[i], "--vdump") && i + 1 < argc && nvdumps < 8) {
            vdumps[nvdumps][0] = strtoul(argv[i + 1], 0, 0);
            const char *c = strchr(argv[i + 1], ',');
            vdumps[nvdumps][1] = c ? strtoul(c + 1, 0, 0) : 64;
            nvdumps++;
            i++;
        } else if (!strcmp(argv[i], "--state") && i + 1 < argc) {
            state_path = argv[++i];
        } else if (!strcmp(argv[i], "--log") && i + 1 < argc) {
            log_set_file(argv[++i]);
        } else {
            path = argv[i];
        }
    }
    if (!path) {
        fprintf(stderr, "usage: ergo <ergo.cf> [--insns N] [--trace N] [--log file]\n");
        return 1;
    }
    if (boot_image(&emu, path, verbose_startup) != 0) {
        return 1;
    }
    for (unsigned i = 0; i < nbreaks; i++) {
        cpu_break_at(&emu, breaks[i]);
    }
    if (trace) {
        cpu_trace_arm(&emu, trace_addr, trace_k, trace);
    }
    if (cf_path) cf_insert(cf_path);
    if (state_path) flash_set_state(&emu, state_path);
    if (getenv("ERGO_TRACE_AT_TD") && !trace) cpu_trace_arm(&emu, 1, 1, (unsigned)atoi(getenv("ERGO_TRACE_N") ? getenv("ERGO_TRACE_N") : "6000"));
    if (getenv("ERGO_TRACE_PROC")) cpu_trace_kcalls(&emu, 0xff94401f);
    if (boot_finish(&emu) != 0) {
        return 1;
    }
    emu.limit_ns = emu_limit_ns;
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    if (pace) { /* behave like the app: real-time pacing, run in 50M-insn chunks */
        emu.pace = 1;
        do { err = machine_run(&emu, 50000000ull); } while (err == UC_ERR_OK && !emu.stop_reason && !(emu.limit_ns && emu.vtime_ns >= emu.limit_ns));
    } else
    err = machine_run(&emu, budget);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    { extern unsigned long ergo_stat_fill, ergo_stat_flush, ergo_stat_notdirty; LOG("SPEED", "tlb fills=%lu flushes=%lu notdirty-stores=%lu", ergo_stat_fill, ergo_stat_flush, ergo_stat_notdirty); }
    { extern uint64_t g_t_cpu_ns, g_n_starts; LOG("SPEED", "uc_emu_start total %.1fs in %llu calls", g_t_cpu_ns / 1e9, (unsigned long long)g_n_starts); }
    LOG("SPEED", "%.1f MIPS nominal-insns=%llu host=%.1fs virtual=%.1fs", emu.insns / 1e6 / ((t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9), (unsigned long long)emu.insns, (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9, emu.vtime_ns / 1e9);
    LOG("CPU", "stopped: %s eip=0x%08x", uc_strerror(err), cpu_reg(&emu, UC_X86_REG_EIP));
    cpu_dump(&emu);
    cpu_dump_sys(&emu, 0x28);
    for (unsigned v = 0; v < 32; v++) {
        uint8_t g[8];
        uint64_t idt_base = 0;
        uc_reg_read(emu.uc, UC_X86_REG_IDTR, &(uc_x86_mmr){0});
        {
            uc_x86_mmr m;
            uc_reg_read(emu.uc, UC_X86_REG_IDTR, &m);
            idt_base = m.base;
        }
        if (cpu_vread(&emu, (uint32_t)idt_base + v * 8, g, 8) == 0)
            LOG("IDT", "vec %2u handler 0x%08x type 0x%02x", v, g[0] | g[1] << 8 | g[6] << 16 | (uint32_t)g[7] << 24, g[5]);
    }
    cpu_disasm(&emu, cpu_reg(&emu, UC_X86_REG_EIP), 6);
    cpu_stack(&emu, 8);
    for (unsigned i = 0; i < ndis; i++) {
        LOG("DIS", "---- 0x%lx", dis_at[i]);
        cpu_disasm(&emu, (uint32_t)dis_at[i], 40);
    }
    for (unsigned i = 0; i < ndumps; i++) {
        for (unsigned long a = dumps[i][0]; a < dumps[i][0] + dumps[i][1] && a < RAM_SIZE; a += 16) {
            char line[128];
            int n = snprintf(line, sizeof(line), "%08lx:", a);
            for (unsigned long j = 0; j < 16 && a + j < RAM_SIZE; j++) {
                n += snprintf(line + n, sizeof(line) - (size_t)n, " %02x", emu.ram[a + j]);
            }
            LOG("DUMP", "%s", line);
        }
    }
    for (unsigned i = 0; i < nvdumps; i++) {
        for (unsigned long a = vdumps[i][0]; a < vdumps[i][0] + vdumps[i][1]; a += 16) {
            uint8_t b[16];
            char line[128];
            int n = snprintf(line, sizeof(line), "%08lx:", a);
            if (cpu_vread(&emu, (uint32_t)a, b, 16) != 0) {
                LOG("VDUMP", "%08lx: unreadable", a);
                continue;
            }
            for (int j = 0; j < 16; j++) n += snprintf(line + n, sizeof(line) - (size_t)n, " %02x", b[j]);
            LOG("VDUMP", "%s", line);
        }
    }
    for (unsigned long a = str_lo; a < str_hi; a += 256) {
        uint8_t b[256];
        char cur[200];
        int n = 0;
        if (cpu_vread(&emu, (uint32_t)a, b, 256) != 0) continue;
        for (int j = 0; j <= 256; j++) {
            if (j < 256 && b[j] >= 32 && b[j] < 127) { if (n < 190) cur[n++] = (char)b[j]; }
            else { if (n >= 5) { cur[n] = 0; LOG("STR", "%08lx %s", a, cur); } n = 0; }
        }
    }
    if (ramgrep) {
        /* Print printable strings in physical RAM that contain the pattern. */
        size_t plen = strlen(ramgrep);
        unsigned shown = 0;
        for (size_t a = 0; a < RAM_SIZE && shown < 300;) {
            size_t b = a;
            while (b < RAM_SIZE && ((emu.ram[b] >= 32 && emu.ram[b] < 127) || emu.ram[b] == '\n' || emu.ram[b] == '\t')) b++;
            if (b - a >= 6 && b - a >= plen) {
                char tmp[400];
                size_t l = b - a < 399 ? b - a : 399;
                memcpy(tmp, emu.ram + a, l);
                tmp[l] = 0;
                if (strstr(tmp, ramgrep)) { LOG("RAMSTR", "%08zx %s", a, tmp); shown++; }
            }
            a = b + 1;
        }
    }
    if (shot_path) {
        static uint32_t px[1024 * 768];
        static uint8_t rgb[1024 * 768 * 3];
        int w = 0, h = 0;
        if (video_frame(&emu, px, &w, &h) == 0) {
            for (int i = 0; i < w * h; i++) { rgb[3 * i] = (uint8_t)(px[i] >> 16); rgb[3 * i + 1] = (uint8_t)(px[i] >> 8); rgb[3 * i + 2] = (uint8_t)px[i]; }
            png_write_rgb(shot_path, rgb, w, h);
            LOG("SHOT", "wrote %s (%dx%d, nonblank=%d)", shot_path, w, h, video_nonblank(&emu));
        }
    }
    flash_save(&emu);
    machine_profile_report(&emu);
    pic_report(&emu);
    bus_report_unknown(&emu.bus);
    cpu_close(&emu);
    return err == UC_ERR_OK ? 0 : 2;
}
