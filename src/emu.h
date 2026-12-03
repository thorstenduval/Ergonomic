/* The machine: CPU + RAM + buses. */
#ifndef ERGO_EMU_H
#define ERGO_EMU_H

#include <stdint.h>
#include <stddef.h>
#include <unicorn/unicorn.h>

#include "bus.h"
#include "dev.h"

/* Guest speed: ~62 MIPS, a plausible 200MHz Geode. */
extern uint64_t g_ns_per_insn; /* virtual ns per guest instruction (env ERGO_NS_PER_INSN) */
#define NS_PER_INSN g_ns_per_insn
#define SLICE_INSNS 20000ull

#define RAM_SIZE (32u * 1024u * 1024u)

typedef struct emu {
    uc_engine *uc;
    uint8_t *ram;
    bus_t bus;
    uint64_t insns;       /* instructions retired (slice granularity) */
    int stop_reason;      /* nonzero once a device/hook asks to stop */
    uint64_t limit_ns;    /* stop when virtual time passes this (0 = none) */
    uint64_t vtime_ns;    /* virtual time: instructions x NS_PER_INSN */
    pic_t pic;
    pit_t pit;
    cmos_t cmos;
    uart_t com1, com2;
    struct flash *flash;
    struct video *video;
    volatile int in_x, in_y, in_down; /* latest pointer state (display coords) */
    int pace;                         /* 1: run in real time (GUI) */
    /* sampling profiler (EIP at slice ends, 16-byte buckets) */
    struct { uint32_t cs_eip; uint32_t cr3; uint32_t n; } prof[512];
    unsigned nprof;
} emu_t;

typedef uint64_t (*mmio_read_fn)(void *ctx, uint64_t offset, unsigned size);
typedef void (*mmio_write_fn)(void *ctx, uint64_t offset, unsigned size, uint64_t value);
int cpu_map_host(emu_t *e, uint32_t base, size_t size, void *ptr);
int cpu_add_mmio(emu_t *e, uint64_t base, uint64_t size, mmio_read_fn rd, mmio_write_fn wr, void *ctx);

void flash_report(emu_t *e);
void flash_set_state(emu_t *e, const char *path);
void flash_save(emu_t *e);
void ir_key_code(emu_t *e, int code, int down);
void ir_key_scan(emu_t *e, int scan, int ext, int down);
void ide_attach(emu_t *e);
int cf_insert(const char *path);
void cf_eject(void);
void ide_attach(emu_t *e);
int cf_inserted(void);
void front_button(emu_t *e, int idx, int down);
void input_drain(emu_t *e);
void input_front(emu_t *e, int idx, int down);
void machine_add_press(uint64_t ns, int btn);
void machine_set_autocal(int on);
void ohci_attach(emu_t *e);
void ohci_poll(emu_t *e);
void ir_poll(emu_t *e);
void ir_type_text(const char *text, uint64_t start_ns);
void ir_type_poll(emu_t *e);
int flash_attach(emu_t *e, const uint8_t *image, size_t size);

int video_attach(emu_t *e);
int video_frame(emu_t *e, uint32_t *dst, int *w, int *h);
int video_nonblank(emu_t *e);
void input_pointer(emu_t *e, int x, int y, int down);
void input_key(emu_t *e, int keycode, int down);
int boot_image(emu_t *emu, const char *path, int verbose_startup);
int boot_finish(emu_t *emu);
void pci_attach(emu_t *e);
void dma_attach(emu_t *e);
void superio_attach(emu_t *e);

/* machine.c */
void machine_attach_devices(emu_t *e);
/* Run up to budget instructions; returns the Unicorn error that stopped it. */
uc_err machine_run(emu_t *e, uint64_t budget);
void machine_profile_report(emu_t *e);

/* cpu.c */
int cpu_open(emu_t *e);
int cpu_fill_openbus(emu_t *e);
void cpu_close(emu_t *e);
int cpu_enter_flat32(emu_t *e, uint32_t entry, uint32_t esp);
uc_err cpu_run(emu_t *e, uint64_t insns, uint64_t *elapsed_ns);
void cpu_update_irq(emu_t *e);
void cpu_status(emu_t *e, uint64_t *insns, int *halted);
uint32_t cpu_reg(emu_t *e, int uc_reg);
void cpu_dump(emu_t *e);
void cpu_dump_sys(emu_t *e, int vector);
int cpu_vread(emu_t *e, uint32_t vaddr, void *out, size_t n);
void cpu_disasm(emu_t *e, uint32_t vaddr, unsigned count);
void cpu_stack(emu_t *e, unsigned words);
void cpu_trace_arm(emu_t *e, uint32_t addr, unsigned k, unsigned n);
void cpu_break_at(emu_t *e, uint32_t addr);
int cpu_vwrite(emu_t *e, uint32_t vaddr, const void *src, size_t n);
void vbios_attach(emu_t *e);
void cyrix_attach(emu_t *e);
void gpio_attach(emu_t *e);
void gpio_poll(emu_t *e);
void machine_set_shots(const char *prefix, unsigned seconds);
void machine_add_tap(int x, int y, uint64_t start_ns, uint64_t dur_ns);
void cpu_kcall_report(emu_t *e);
void cpu_trace_kcalls(emu_t *e, uint32_t handler);

#endif
