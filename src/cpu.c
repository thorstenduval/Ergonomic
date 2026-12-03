/* Unicorn wrapper: memory map, flat protected-mode entry, port hooks,
 * fault reporting. No per-instruction hook on the hot path. */
#include "emu.h"
#include <time.h>
#include <stdio.h>
#include "log.h"

#include <stdlib.h>
#include <string.h>
#include <capstone/capstone.h>

/* Debug: ERGO_IO_PROC=name logs distinct port accesses made by that process. */
static void io_proc_note(emu_t *e, uint32_t port, int out, uint32_t val) {
    static const char *want; static int init;
    static struct { uint32_t cr3; int ok; char nm[24]; } cache[64]; static unsigned ncache;
    static uint32_t seen[4096]; static unsigned nseen;
    if (!init) { init = 1; want = getenv("ERGO_IO_PROC"); }
    if (!want) return;
    uint32_t cr3 = cpu_reg(e, UC_X86_REG_CR3);
    unsigned i;
    for (i = 0; i < ncache && cache[i].cr3 != cr3; i++) {}
    if (i == ncache) {
        char nm[40]; extern const char *machine_proc_name(emu_t *, uint32_t, char *, size_t);
        if (ncache == 64) return;
        machine_proc_name(e, cr3, nm, sizeof nm);
        if (!nm[0]) return; /* libc not loaded yet: retry later */
        cache[i].cr3 = cr3; cache[i].ok = want[0] == '*' || !strcmp(nm, want); snprintf(cache[i].nm, sizeof cache[i].nm, "%s", nm); ncache++;
    }
    if (!cache[i].ok) return;
    uint32_t key = port | (uint32_t)out << 16 | (uint32_t)i << 17 | (uint32_t)(port & 0xFFFF) << 0;
    for (unsigned k = 0; k < nseen; k++) if (seen[k] == key) return;
    if (nseen < 4096) seen[nseen++] = key;
    LOG("IOP", "%s %s port 0x%04x val 0x%x eip=%08x t=%llums", cache[i].nm, out ? "OUT" : "IN ", port, val, cpu_reg(e, UC_X86_REG_EIP), (unsigned long long)(e->vtime_ns / 1000000));
}

static uint32_t hook_in(uc_engine *uc, uint32_t port, int size, void *user) {
    (void)uc;
    uint32_t v = bus_in(&((emu_t *)user)->bus, (uint16_t)port, size);
    io_proc_note(user, port, 0, v);
    return v;
}

static void hook_out(uc_engine *uc, uint32_t port, int size, uint32_t value, void *user) {
    (void)uc;
    io_proc_note(user, port, 1, value);
    bus_out(&((emu_t *)user)->bus, (uint16_t)port, size, value);
}

static bool hook_fault(uc_engine *uc, uc_mem_type type, uint64_t addr, int size,
                       int64_t value, void *user) {
    static const char *names[] = {
        [UC_MEM_READ_UNMAPPED] = "read unmapped", [UC_MEM_WRITE_UNMAPPED] = "write unmapped",
        [UC_MEM_FETCH_UNMAPPED] = "fetch unmapped", [UC_MEM_WRITE_PROT] = "write protected",
        [UC_MEM_READ_PROT] = "read protected", [UC_MEM_FETCH_PROT] = "fetch protected",
    };
    uint32_t eip = 0;
    (void)user;
    uc_reg_read(uc, UC_X86_REG_EIP, &eip);
    LOG("FAULT", "%s addr=0x%llx size=%d value=0x%llx eip=0x%08x",
        (unsigned)type < sizeof(names) / sizeof(names[0]) && names[type] ? names[type] : "?",
        (unsigned long long)addr, size, (unsigned long long)value, eip);
    return false;
}

/* Software page walk (supports 4MB PSE pages); returns 0 on success. */
uint32_t g_view_cr3; /* if nonzero, debug reads use this address space */
static int walk(emu_t *e, uint32_t va, uint32_t *pa) {
    uint32_t cr0 = cpu_reg(e, UC_X86_REG_CR0), cr3 = g_view_cr3 ? g_view_cr3 : cpu_reg(e, UC_X86_REG_CR3);
    uint32_t pde, pte;
    if (!(cr0 & 0x80000000u)) {
        *pa = va;
        return 0;
    }
    if ((cr3 & ~0xFFFu) + 4096 > RAM_SIZE) return -1;
    memcpy(&pde, e->ram + (cr3 & ~0xFFFu) + ((va >> 22) << 2), 4);
    if (!(pde & 1)) return -1;
    if (pde & 0x80) { /* 4MB page */
        *pa = (pde & 0xFFC00000u) | (va & 0x3FFFFFu);
        return 0;
    }
    if ((pde & ~0xFFFu) + 4096 > RAM_SIZE) return -1;
    memcpy(&pte, e->ram + (pde & ~0xFFFu) + (((va >> 12) & 0x3FF) << 2), 4);
    if (!(pte & 1)) return -1;
    *pa = (pte & ~0xFFFu) | (va & 0xFFF);
    return 0;
}

/* Read guest memory through the guest's own page tables. */
int cpu_vread(emu_t *e, uint32_t vaddr, void *out, size_t n) {
    uint8_t *dst = out;
    while (n) {
        uint32_t pa;
        size_t chunk = 4096 - (vaddr & 4095);
        if (chunk > n) chunk = n;
        if (walk(e, vaddr, &pa) != 0 || (uint64_t)pa + chunk > RAM_SIZE) {
            return -1;
        }
        memcpy(dst, e->ram + pa, chunk);
        dst += chunk; vaddr += (uint32_t)chunk; n -= chunk;
    }
    return 0;
}

int cpu_vwrite(emu_t *e, uint32_t vaddr, const void *src, size_t n) {
    const uint8_t *s = src;
    while (n) {
        uint32_t pa;
        size_t chunk = 4096 - (vaddr & 4095);
        if (chunk > n) chunk = n;
        if (walk(e, vaddr, &pa) != 0 || (uint64_t)pa + chunk > RAM_SIZE) return -1;
        memcpy(e->ram + pa, s, chunk);
        s += chunk; vaddr += (uint32_t)chunk; n -= chunk;
    }
    return 0;
}

void cpu_disasm(emu_t *e, uint32_t vaddr, unsigned count) {
    uint8_t buf[160];
    csh h;
    cs_insn *insn;
    size_t got = 0, c;
    for (size_t n = sizeof(buf); n >= 16 && !got; n -= 16) {
        if (cpu_vread(e, vaddr, buf, n) == 0) got = n;
    }
    if (!got || cs_open(CS_ARCH_X86, CS_MODE_32, &h) != CS_ERR_OK) {
        LOG("DIS", "cannot read code at 0x%08x", vaddr);
        return;
    }
    c = cs_disasm(h, buf, got, vaddr, count, &insn);
    for (size_t i = 0; i < c; i++) {
        LOG("DIS", "%08x  %s %s", (uint32_t)insn[i].address, insn[i].mnemonic, insn[i].op_str);
    }
    if (c) cs_free(insn, c);
    cs_close(&h);
}

void cpu_stack(emu_t *e, unsigned words) {
    uint32_t esp = cpu_reg(e, UC_X86_REG_ESP);
    for (unsigned i = 0; i < words; i += 4) {
        uint32_t w[4] = {0};
        cpu_vread(e, esp + i * 4, w, sizeof(w));
        LOG("STACK", "%08x: %08x %08x %08x %08x", esp + i * 4, w[0], w[1], w[2], w[3]);
    }
}


/* Armed trace: after the K-th execution of ADDR, log the next N
 * instructions with disassembly. ADDR 0 traces from the start. */
static uint64_t g_trace_n;
static uint64_t g_trace_left;
static uint32_t g_arm_addr;
static unsigned g_arm_k, g_arm_hits;
static csh g_cs;
static int g_cs_open;

static void hook_code_trace(uc_engine *uc, uint64_t addr, uint32_t size, void *user) {
    emu_t *e = user;
    uint8_t b[16] = {0};
    cs_insn *insn;
    uint32_t eax = 0, esp = 0;
    static uint32_t want_cr3; static int cr3_init;
    if (!cr3_init) { cr3_init = 1; const char *c = getenv("ERGO_TRACE_CR3"); if (c) want_cr3 = (uint32_t)strtoul(c, 0, 16); }
    if (g_arm_addr && g_arm_k && (uint32_t)addr == g_arm_addr && (!want_cr3 || cpu_reg(e, UC_X86_REG_CR3) == want_cr3) && ++g_arm_hits == g_arm_k) {
        g_trace_left = g_trace_n;
        g_arm_k = 0;
    }
    if (g_trace_left == 0) {
        return;
    }
    if (want_cr3 && cpu_reg(e, UC_X86_REG_CR3) != want_cr3) return;
    g_trace_left--;
    if (!g_cs_open) {
        cs_open(CS_ARCH_X86, CS_MODE_32, &g_cs);
        g_cs_open = 1;
    }
    cpu_vread(e, (uint32_t)addr, b, size < 16 ? size : 16);
    if (cs_disasm(g_cs, b, size < 16 ? size : 16, addr, 1, &insn) == 1) {
        uc_reg_read(uc, UC_X86_REG_EAX, &eax);
        uc_reg_read(uc, UC_X86_REG_ESP, &esp);
        LOG("TRACE", "%08x  %-6s %-28s eax=%08x esp=%08x", (uint32_t)addr, insn->mnemonic,
            insn->op_str, eax, esp);
        cs_free(insn, 1);
    }
}

void cpu_trace_now(void) { g_trace_left = g_trace_n; }

void cpu_trace_arm(emu_t *e, uint32_t addr, unsigned k, unsigned n) {
    uc_hook h;
    g_arm_addr = addr;
    g_arm_k = k;
    g_trace_n = n;
    if (!addr) {
        g_trace_left = n;
    }
    uc_hook_add(e->uc, &h, UC_HOOK_CODE, hook_code_trace, e, 1, 0);
}


/* ---- physical memory map: RAM + device windows + open bus fill ---- */
#define MAX_REGIONS 32
static struct { uint64_t base, size; } g_regions[MAX_REGIONS];
static unsigned g_nregions;

static void region_note(uint64_t base, uint64_t size) {
    if (g_nregions < MAX_REGIONS) {
        g_regions[g_nregions].base = base;
        g_regions[g_nregions].size = size;
        g_nregions++;
    }
}

static uint64_t openbus_read(uc_engine *uc, uint64_t offset, unsigned size, void *user) {
    static uint64_t seen[512];
    static unsigned nseen;
    uint64_t base = (uint64_t)(uintptr_t)user + offset;
    uint64_t page = base >> 12;
    (void)uc;
    for (unsigned i = 0; i < nseen; i++) {
        if (seen[i] == page) goto done;
    }
    if (nseen < 512) {
        seen[nseen++] = page;
        LOG("OPENBUS", "read  0x%08llx size %u (first touch of page)", (unsigned long long)base, size);
    }
done:
    return size >= 8 ? ~0ull : (1ull << (size * 8)) - 1;
}

static void openbus_write(uc_engine *uc, uint64_t offset, unsigned size, uint64_t value, void *user) {
    static uint64_t seen[512];
    static unsigned nseen;
    uint64_t base = (uint64_t)(uintptr_t)user + offset;
    uint64_t page = base >> 12;
    (void)uc;
    for (unsigned i = 0; i < nseen; i++) {
        if (seen[i] == page) return;
    }
    if (nseen < 512) {
        seen[nseen++] = page;
        LOG("OPENBUS", "write 0x%08llx size %u value 0x%llx (first touch of page)",
            (unsigned long long)base, size, (unsigned long long)value);
    }
}

/* ---- MMIO device windows ---- */
typedef struct {
    mmio_read_fn rd;
    mmio_write_fn wr;
    void *ctx;
} mmio_dev_t;

static uint64_t mmio_trampoline_read(uc_engine *uc, uint64_t off, unsigned size, void *user) {
    mmio_dev_t *d = user;
    (void)uc;
    return d->rd(d->ctx, off, size);
}

static void mmio_trampoline_write(uc_engine *uc, uint64_t off, unsigned size, uint64_t v, void *user) {
    mmio_dev_t *d = user;
    (void)uc;
    d->wr(d->ctx, off, size, v);
}

/* Map host memory straight into the guest (no per-access callbacks): used for
 * the framebuffer, which the guest's software renderer hammers with stores. */
int cpu_map_host(emu_t *e, uint32_t base, size_t size, void *ptr) {
    uc_err err = uc_mem_map_ptr(e->uc, base, size, UC_PROT_ALL, ptr);
    if (err != UC_ERR_OK) { LOG("CPU", "map_host 0x%08x: %s", base, uc_strerror(err)); return -1; }
    region_note(base, size);
    return 0;
}

int cpu_add_mmio(emu_t *e, uint64_t base, uint64_t size, mmio_read_fn rd, mmio_write_fn wr, void *ctx) {
    mmio_dev_t *d = malloc(sizeof(*d));
    d->rd = rd;
    d->wr = wr;
    d->ctx = ctx;
    if (uc_mmio_map(e->uc, base, size, mmio_trampoline_read, d, mmio_trampoline_write, d) != UC_ERR_OK) {
        LOG("CPU", "mmio map 0x%llx+0x%llx failed", (unsigned long long)base, (unsigned long long)size);
        return -1;
    }
    region_note(base, size);
    return 0;
}

/* Cover every gap in the physical map with an open-bus window. Call once,
 * after all devices have claimed their windows. */
int cpu_fill_openbus(emu_t *e) {
    uint64_t cur = 0;
    for (;;) {
        uint64_t next = 0x100000000ull;
        for (unsigned i = 0; i < g_nregions; i++) {
            if (g_regions[i].base >= cur && g_regions[i].base < next) next = g_regions[i].base;
        }
        if (next > cur) {
            if (uc_mmio_map(e->uc, cur, next - cur, openbus_read, (void *)(uintptr_t)cur,
                            openbus_write, (void *)(uintptr_t)cur) != UC_ERR_OK) {
                LOG("CPU", "open-bus map failed at 0x%llx", (unsigned long long)cur);
                return -1;
            }
        }
        if (next >= 0x100000000ull) break;
        for (unsigned i = 0; i < g_nregions; i++) {
            if (g_regions[i].base == next) cur = g_regions[i].base + g_regions[i].size;
        }
    }
    return 0;
}

static int cpu_pic_ack(void *user, int *more) {
    emu_t *e = user;
    int vec = pic_ack(e);
    *more = pic_pending(e) >= 0;
    return vec;
}

int cpu_open(emu_t *e) {
    uc_hook h;
    uc_err err = uc_open(UC_ARCH_X86, UC_MODE_32, &e->uc);
    if (err != UC_ERR_OK) {
        LOG("CPU", "uc_open: %s", uc_strerror(err));
        return -1;
    }
    { size_t tb = (size_t)(getenv("ERGO_TB_MB") ? atoi(getenv("ERGO_TB_MB")) : 256) << 20;
      if (uc_ctl_set_tcg_buffer_size(e->uc, tb) != UC_ERR_OK) LOG("CPU", "tcg buffer size not set"); }
    /* The Geode GX1 is a Pentium-class part: no SEP/sysenter (Unicorn runs
     * sysenter as a no-op, which breaks QNX kernel calls), no PAE. */
    err = uc_ctl_set_cpu_model(e->uc, UC_CPU_X86_PENTIUM);
    if (err != UC_ERR_OK) {
        LOG("CPU", "set cpu model: %s", uc_strerror(err));
        return -1;
    }
    /* The Geode GX1 reports itself as a Cyrix part (family 5, model 4); the
     * firmware's video driver refuses to run on anything else. */
    {
        uc_ergo_cpuid_t id = {{'C','y','r','i','x','I','n','s','t','e','a','d'}, 0x0540};
        if (uc_ergo_ctl(e->uc, UC_ERGO_CPUID, &id) != UC_ERR_OK) {
            LOG("CPU", "cpuid override failed");
        }
    }
    /* Patched Unicorn: deliver exceptions/INTs via the guest IDT and take
     * hardware vectors from our PIC (see third_party/unicorn-ergo.patch). */
    if (uc_ergo_ctl(e->uc, UC_ERGO_GUEST_IDT, 0) != UC_ERR_OK) {
        LOG("CPU", "uc_ergo_ctl(GUEST_IDT) failed: %s", uc_strerror(uc_ergo_ctl(e->uc, UC_ERGO_GUEST_IDT, 0)));
        return -1;
    }
    {
        static uc_ergo_pic_t pic;
        pic.ack = cpu_pic_ack;
        pic.user = e;
        uc_ergo_ctl(e->uc, UC_ERGO_PIC_ACK, &pic);
    }
    e->ram = calloc(1, RAM_SIZE);
    if (!e->ram) {
        return -1;
    }
    err = uc_mem_map_ptr(e->uc, 0, RAM_SIZE, UC_PROT_ALL, e->ram);
    if (err != UC_ERR_OK) {
        LOG("CPU", "map RAM: %s", uc_strerror(err));
        return -1;
    }
    region_note(0, RAM_SIZE);
    /* NB: no UC_HOOK_INTR. Unicorn treats any interrupt hook as having
     * handled the interrupt, so the guest IDT would never run. */
    uc_hook_add(e->uc, &h, UC_HOOK_INSN, hook_in, e, 1, 0, UC_X86_INS_IN);
    uc_hook_add(e->uc, &h, UC_HOOK_INSN, hook_out, e, 1, 0, UC_X86_INS_OUT);
    uc_hook_add(e->uc, &h, UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED |
                           UC_HOOK_MEM_FETCH_UNMAPPED | UC_HOOK_MEM_WRITE_PROT |
                           UC_HOOK_MEM_READ_PROT | UC_HOOK_MEM_FETCH_PROT,
                hook_fault, e, 1, 0);
    return 0;
}

void cpu_close(emu_t *e) {
    if (e->uc) {
        uc_close(e->uc);
    }
    free(e->ram);
}

/* Enter flat 32-bit protected mode the way a boot loader leaves it: paging
 * off, GDT = null/code/data (selectors 0x08/0x10), interrupts off. */
int cpu_enter_flat32(emu_t *e, uint32_t entry, uint32_t esp) {
    /* GDT lives at 0x500 in low RAM (the guest replaces it soon enough). */
    uint64_t gdt[3] = {
        0,
        0x00CF9A000000FFFFull, /* 0x08: code, base 0, 4G, 32-bit */
        0x00CF92000000FFFFull, /* 0x10: data, base 0, 4G, 32-bit */
    };
    uc_x86_mmr gdtr = {.selector = 0, .base = 0x500, .limit = sizeof(gdt) - 1, .flags = 0};
    uint32_t cr0 = 0x1; /* PE */
    uint16_t cs = 0x08, ds = 0x10;
    uint32_t eflags = 0x2;
    uc_err err;
    memcpy(e->ram + 0x500, gdt, sizeof(gdt));
    err = uc_reg_write(e->uc, UC_X86_REG_CR0, &cr0);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_GDTR, &gdtr);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_CS, &cs);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_DS, &ds);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_ES, &ds);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_SS, &ds);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_FS, &ds);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_GS, &ds);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_ESP, &esp);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_EFLAGS, &eflags);
    if (err == UC_ERR_OK) err = uc_reg_write(e->uc, UC_X86_REG_EIP, &entry);
    if (err != UC_ERR_OK) {
        LOG("CPU", "enter_flat32: %s", uc_strerror(err));
        return -1;
    }
    return 0;
}

uint32_t cpu_reg(emu_t *e, int uc_reg) {
    uint32_t v = 0;
    uc_reg_read(e->uc, uc_reg, &v);
    return v;
}

/* Instruction budget enforced per translation block (one callback per TB
 * instead of Unicorn's per-instruction count hook). Block size in bytes is
 * converted to a nominal instruction count (~3.2 bytes per x86 insn). */
static uint64_t g_blk_count, g_blk_limit;
uint64_t g_ns_per_insn = 16;
uint64_t g_t_cpu_ns, g_n_starts;

static void hook_block(uc_engine *uc, uint64_t addr, uint32_t size, void *user) {
    (void)addr; (void)user;
    g_blk_count += (size * 5u) >> 4; /* size / 3.2 */
    if (g_blk_count >= g_blk_limit) uc_emu_stop(uc);
}

static int g_blk_hooked;

uc_err cpu_run(emu_t *e, uint64_t insns, uint64_t *elapsed_ns) {
    uint32_t eip = cpu_reg(e, UC_X86_REG_EIP);
    uc_hook h;
    if (!g_blk_hooked) {
        uc_hook_add(e->uc, &h, UC_HOOK_BLOCK, hook_block, 0, 1, 0);
        g_blk_hooked = 1;
    }
    g_blk_count = 0;
    g_blk_limit = insns;
    struct timespec ta, tb_; clock_gettime(CLOCK_MONOTONIC, &ta);
    uc_err err = uc_emu_start(e->uc, eip, 0xFFFFFFFFFFFFFFFFull, 0, 0);
    clock_gettime(CLOCK_MONOTONIC, &tb_);
    g_t_cpu_ns += (uint64_t)(tb_.tv_sec - ta.tv_sec) * 1000000000ull + (uint64_t)(tb_.tv_nsec - ta.tv_nsec); g_n_starts++;
    *elapsed_ns = g_blk_count * NS_PER_INSN;
    return err;
}

void cpu_dump(emu_t *e) {
    static const struct { const char *n; int r; } regs[] = {
        {"EAX", UC_X86_REG_EAX}, {"ECX", UC_X86_REG_ECX}, {"EDX", UC_X86_REG_EDX},
        {"EBX", UC_X86_REG_EBX}, {"ESP", UC_X86_REG_ESP}, {"EBP", UC_X86_REG_EBP},
        {"ESI", UC_X86_REG_ESI}, {"EDI", UC_X86_REG_EDI}, {"EIP", UC_X86_REG_EIP},
        {"EFLAGS", UC_X86_REG_EFLAGS}, {"CR0", UC_X86_REG_CR0}, {"CR3", UC_X86_REG_CR3},
    };
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); i += 4) {
        LOG("CPU", "%s=%08x %s=%08x %s=%08x %s=%08x", regs[i].n, cpu_reg(e, regs[i].r),
            regs[i + 1].n, cpu_reg(e, regs[i + 1].r), regs[i + 2].n, cpu_reg(e, regs[i + 2].r),
            regs[i + 3].n, cpu_reg(e, regs[i + 3].r));
    }
}

/* Kernel-call trace for one process (ERGO_TRACE_PROC=name): logs every
 * int 0x28 entry made by it, so a quickly dying daemon can be followed. */
const char *machine_proc_name(emu_t *e, uint32_t cr3, char *buf, size_t n);
static struct { char name[24]; unsigned long n; } g_kn[48];
static unsigned g_nk;

void cpu_kcall_report(emu_t *e) {
    char line[800]; int n = 0;
    (void)e;
    for (unsigned i = 0; i < g_nk; i++) { if (g_kn[i].n && n < 760) n += snprintf(line + n, sizeof line - (size_t)n, " %s:%lu", g_kn[i].name, g_kn[i].n); g_kn[i].n = 0; }
    LOG("KCALLS", "per process (10s):%s", line);
}

static void hook_ker(uc_engine *uc, uint64_t addr, uint32_t size, void *user) {
    static unsigned logged;
    emu_t *e = user;
    char nm[40];
    uint32_t cr3, r[6];
    static const int ids[6] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EBX, UC_X86_REG_ESI, UC_X86_REG_EDI};
    const char *want = getenv("ERGO_TRACE_PROC");
    (void)addr; (void)size;
    if (logged >= 200000) return;
    cr3 = cpu_reg(e, UC_X86_REG_CR3);
    machine_proc_name(e, cr3, nm, sizeof nm);
    {
        unsigned i;
        for (i = 0; i < g_nk && strcmp(g_kn[i].name, nm); i++) {}
        if (i == g_nk && g_nk < 48) { snprintf(g_kn[g_nk].name, sizeof g_kn[0].name, "%s", nm); g_kn[g_nk++].n = 0; }
        if (i < g_nk) g_kn[i].n++;
    }
    if (strcmp(nm, want)) return;
    {
        static unsigned calls;
        const char *at = getenv("ERGO_DUMP_AT");
        if (at && ++calls == (unsigned)atoi(at)) {
            /* Dump every present user page of this address space (vaddr, 4K data records). */
            const char *path = getenv("ERGO_DUMP_FILE");
            FILE *f = fopen(path ? path : "/tmp/proc.dump", "wb");
            if (f) {
                uint32_t cr3v = cpu_reg(e, UC_X86_REG_CR3) & ~0xFFFu;
                unsigned pages = 0;
                for (uint32_t pdi = 0; pdi < 0x2E0; pdi++) {
                    uint32_t pde;
                    memcpy(&pde, e->ram + cr3v + pdi * 4, 4);
                    if (!(pde & 1) || (pde & 0x80)) continue;
                    for (uint32_t pti = 0; pti < 1024; pti++) {
                        uint32_t pte;
                        memcpy(&pte, e->ram + (pde & ~0xFFFu) + pti * 4, 4);
                        if (!(pte & 1) || (pte & ~0xFFFu) + 4096 > RAM_SIZE) continue;
                        uint32_t va = (pdi << 22) | (pti << 12);
                        fwrite(&va, 4, 1, f);
                        fwrite(e->ram + (pte & ~0xFFFu), 4096, 1, f);
                        pages++;
                    }
                }
                fclose(f);
                LOG("DUMP", "wrote %u pages of %s", pages, nm);
            }
        }
    }
    for (int i = 0; i < 6; i++) uc_reg_read(uc, ids[i], &r[i]);
    logged++;
    LOG("KER", "%s eax=%08x ecx=%08x edx=%08x ebx=%08x esi=%08x edi=%08x cr3=%08x", nm, r[0], r[1], r[2], r[3], r[4], r[5], cpu_reg(e, UC_X86_REG_CR3));
    if (getenv("ERGO_KER_ARGS")) {
        uint32_t sp = 0, kw[4] = {0}, w[8] = {0};
        uc_reg_read(uc, UC_X86_REG_ESP, &sp);
        cpu_vread(e, sp, kw, sizeof kw);
        sp = kw[3];
        if (kw[1] == 0x1f && cpu_vread(e, sp, w, sizeof w) == 0) {
            char buf[512]; int n = 0;
            n += snprintf(buf + n, sizeof buf - (size_t)n, "esp=%08x:", sp);
            for (int i = 0; i < 8; i++) n += snprintf(buf + n, sizeof buf - (size_t)n, " %08x", w[i]);
            for (int i = 0; i < 8; i++) {
                uint8_t b[24];
                if (w[i] >= 0x08000000 && w[i] < 0xb0000000 && cpu_vread(e, w[i], b, 24) == 0) {
                    n += snprintf(buf + n, sizeof buf - (size_t)n, " |%d:", i);
                    for (int k = 0; k < 24 && n < 480; k++) n += snprintf(buf + n, sizeof buf - (size_t)n, "%c", b[k] >= 32 && b[k] < 127 ? b[k] : '.');
                }
            }
            LOG("KER", "    %s", buf);
            if ((r[0] == 0x0b || r[0] == 0x0c) && w[3] > 0 && w[3] <= 8) {
                /* MsgSendv(coid, siov, sparts, riov, rparts): show the outgoing message */
                char out[700]; int m = 0;
                m += snprintf(out + m, sizeof out - (size_t)m, "SEND coid=%08x parts=%u:", w[1], w[3]);
                for (uint32_t pi = 0; pi < w[3]; pi++) {
                    uint32_t iov[2];
                    uint8_t d[40];
                    if (cpu_vread(e, w[2] + pi * 8, iov, 8)) break;
                    uint32_t n = iov[1] < 40 ? iov[1] : 40;
                    m += snprintf(out + m, sizeof out - (size_t)m, " [len=%u", iov[1]);
                    if (cpu_vread(e, iov[0], d, n) == 0) {
                        m += snprintf(out + m, sizeof out - (size_t)m, " ");
                        for (uint32_t k = 0; k < n && m < 650; k++) m += snprintf(out + m, sizeof out - (size_t)m, "%02x", d[k]);
                        m += snprintf(out + m, sizeof out - (size_t)m, " '");
                        for (uint32_t k = 0; k < n && m < 680; k++) m += snprintf(out + m, sizeof out - (size_t)m, "%c", d[k] >= 32 && d[k] < 127 ? d[k] : '.');
                        m += snprintf(out + m, sizeof out - (size_t)m, "'");
                    }
                    m += snprintf(out + m, sizeof out - (size_t)m, "]");
                }
                LOG("KER", "    %s", out);
            }
        }
    }
}

void cpu_trace_kcalls(emu_t *e, uint32_t handler) {
    uc_hook h;
    uc_hook_add(e->uc, &h, UC_HOOK_CODE, hook_ker, e, handler, handler);
}

/* Log-and-continue breakpoint: registers plus the top of the stack. */
static void hook_break(uc_engine *uc, uint64_t addr, uint32_t size, void *user) {
    static unsigned hits;
    emu_t *e = user;
    uint32_t r[8], w[4] = {0};
    static const int ids[8] = {UC_X86_REG_EAX, UC_X86_REG_ECX, UC_X86_REG_EDX, UC_X86_REG_EBX,
                               UC_X86_REG_ESP, UC_X86_REG_EBP, UC_X86_REG_ESI, UC_X86_REG_EDI};
    (void)size;
    if (hits++ >= 100000) {
        return;
    }
    for (int i = 0; i < 8; i++) uc_reg_read(uc, ids[i], &r[i]);
    cpu_vread(e, r[4], w, sizeof(w));
    LOG("BREAK", "0x%llx eax=%08x ecx=%08x edx=%08x ebx=%08x esp=%08x ebp=%08x esi=%08x edi=%08x",
        (unsigned long long)addr, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
    LOG("BREAK", "   [esp]=%08x %08x %08x %08x", w[0], w[1], w[2], w[3]);
}

void cpu_break_at(emu_t *e, uint32_t addr) {
    uc_hook h;
    uc_hook_add(e->uc, &h, UC_HOOK_CODE, hook_break, e, addr, addr);
}

/* Descriptor-table state: helps explain interrupt-delivery failures. */
void cpu_dump_sys(emu_t *e, int vector) {
    uc_x86_mmr idtr = {0}, gdtr = {0}, tr = {0};
    uint16_t cs = 0, ss = 0;
    uint32_t cr4 = 0;
    uint8_t gate[8] = {0}, tssd[8] = {0}, csd[8] = {0};
    uc_reg_read(e->uc, UC_X86_REG_IDTR, &idtr);
    uc_reg_read(e->uc, UC_X86_REG_GDTR, &gdtr);
    uc_reg_read(e->uc, UC_X86_REG_TR, &tr);
    uc_reg_read(e->uc, UC_X86_REG_CS, &cs);
    uc_reg_read(e->uc, UC_X86_REG_SS, &ss);
    uc_reg_read(e->uc, UC_X86_REG_CR4, &cr4);
    LOG("SYS", "CS=%04x SS=%04x CR4=%08x IDTR=%08llx/%x GDTR=%08llx/%x TR sel=%04x base=%08llx lim=%x",
        cs, ss, cr4, (unsigned long long)idtr.base, idtr.limit, (unsigned long long)gdtr.base,
        gdtr.limit, tr.selector, (unsigned long long)tr.base, tr.limit);
    if (cpu_vread(e, (uint32_t)idtr.base + vector * 8, gate, 8) == 0) {
        LOG("SYS", "IDT[0x%x] = %02x %02x %02x %02x %02x %02x %02x %02x", vector, gate[0], gate[1],
            gate[2], gate[3], gate[4], gate[5], gate[6], gate[7]);
    } else {
        LOG("SYS", "IDT[0x%x] unreadable", vector);
    }
    if (cpu_vread(e, (uint32_t)gdtr.base + (cs & ~7), csd, 8) == 0) {
        LOG("SYS", "GDT[CS] = %02x %02x %02x %02x %02x %02x %02x %02x", csd[0], csd[1], csd[2],
            csd[3], csd[4], csd[5], csd[6], csd[7]);
    }
    if (cpu_vread(e, (uint32_t)gdtr.base + (tr.selector & ~7), tssd, 8) == 0) {
        LOG("SYS", "GDT[TR] = %02x %02x %02x %02x %02x %02x %02x %02x", tssd[0], tssd[1], tssd[2],
            tssd[3], tssd[4], tssd[5], tssd[6], tssd[7]);
    }
}

/* Drive the CPU's INTR pin from the PIC. Call between slices. */
void cpu_update_irq(emu_t *e) {
    int level = pic_pending(e) >= 0;
    uc_ergo_ctl(e->uc, UC_ERGO_IRQ_LINE, &level);
}

/* Instructions executed by the last cpu_run, and whether the CPU is in HLT. */
void cpu_status(emu_t *e, uint64_t *insns, int *halted) {
    uc_ergo_status_t st = {0};
    uc_ergo_ctl(e->uc, UC_ERGO_STATUS, &st);
    *insns = st.insns;
    *halted = st.halted;
}
