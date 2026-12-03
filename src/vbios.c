/* Video BIOS services for the QNX graphics driver.
 *
 * libdisputil's vbios_int() runs real BIOS code in a v86 task, which neither
 * Unicorn nor this machine (no option ROM) can do.  The Audrey's GX1 driver
 * only needs a few VBE calls, so they are answered directly: the guest
 * function is intercepted at entry and returns as if the BIOS had run. */
#include "emu.h"
#include "log.h"
#include <string.h>

#define VBIOS_INT_ADDR 0xb04cef8cu  /* vbios_int in libdisputil.so.1 as loaded (deterministic) */

int cpu_vwrite(emu_t *e, uint32_t vaddr, const void *src, size_t n);

static void vbe_info(emu_t *e, uint32_t buf) {
    uint8_t blk[0x200];
    memset(blk, 0, sizeof blk);
    memcpy(blk, "VESA", 4);
    blk[4] = 0x00; blk[5] = 0x02;            /* VBE 2.0 */
    /* OEM string / mode list far pointers are left null: the driver sets
     * its modes through the display controller directly. */
    blk[18] = 0x40;                          /* 64 x 64K = 4 MB */
    cpu_vwrite(e, buf, blk, sizeof blk);
}

static void hook_vbios(uc_engine *uc, uint64_t addr, uint32_t size, void *user) {
    emu_t *e = user;
    uint32_t esp = cpu_reg(e, UC_X86_REG_ESP), a[5], ret, vb = 0, buf = 0, ax = 0;
    uint8_t sig[6];
    (void)size;
    if (cpu_vread(e, (uint32_t)addr, sig, 6) != 0 || sig[0] != 0x55 || sig[1] != 0x89 || sig[3] != 0x83) return;
    if (cpu_vread(e, esp, a, sizeof a) != 0) return;
    ret = a[0];
    /* a[1]=adapter a[2]=int a[3]=regs a[4]=size */
    cpu_vread(e, a[3] + 0x1c, &ax, 4);
    vb = a[1]; /* the driver passes adapter->vbios */
    if (vb) cpu_vread(e, vb + 0xc, &buf, 4);
    LOG("VBIOS", "int 0x%x ax=%04x buf=%08x", a[2], ax, buf);
    if (a[2] == 0x10 && (ax & 0xffff) == 0x4f00 && buf) {
        vbe_info(e, buf);
        ax = 0x004f;
    } else if (a[2] == 0x10 && (ax >> 8) == 0x4f) {
        ax = 0x004f; /* set mode / display start / DPMS etc: accepted */
    } else {
        ax = 0x014f; /* function failed */
    }
    cpu_vwrite(e, a[3] + 0x1c, &ax, 4);
    uint32_t zero = 0, nsp = esp + 4;
    uc_reg_write(uc, UC_X86_REG_EAX, &zero);
    uc_reg_write(uc, UC_X86_REG_ESP, &nsp);
    uc_reg_write(uc, UC_X86_REG_EIP, &ret);
}

void vbios_attach(emu_t *e) {
    uc_hook h;
    uc_hook_add(e->uc, &h, UC_HOOK_CODE, hook_vbios, e, VBIOS_INT_ADDR, VBIOS_INT_ADDR);
}
