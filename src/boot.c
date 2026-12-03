/* Firmware loading: the IPL's job (see boot_image). */
#include "emu.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* QNX startup header (at file offset 0x414 of the boot image). */
typedef struct {
    uint32_t signature;
    uint16_t version;
    uint8_t flags1, flags2;
    uint16_t header_size, machine;
    uint32_t startup_vaddr, paddr_bias, image_paddr, ram_paddr, ram_size,
        startup_size, stored_size, imagefs_size;
} __attribute__((packed)) startup_hdr_t;

#define STARTUP_SIG 0x00FF7EEBu
#define IFS_OFFSET 0x414u
#define IFS_REGION 0x80000u /* flash: first 512K is the IFS */

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    if (!f) {
        perror(path);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    *size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc(*size);
    if (buf && fread(buf, 1, *size, f) != *size) {
        free(buf);
        buf = 0;
    }
    fclose(f);
    return buf;
}

extern uint32_t g_view_cr3;


/* Loads the firmware image, builds the machine and positions the CPU at the
 * QNX startup entry. verbose_startup swaps the node name for -vvvvvv. */
int boot_image(emu_t *emu, const char *path, int verbose_startup) {
    size_t size;
    uint8_t *img = read_file(path, &size);
    startup_hdr_t hdr;
    if (!img || size < IFS_REGION) {
        fprintf(stderr, "cannot read firmware image %s\n", path);
        return -1;
    }
    memcpy(&hdr, img + IFS_OFFSET, sizeof(hdr));
    if (hdr.signature != STARTUP_SIG) {
        LOG("LOAD", "no QNX startup header at 0x%x", IFS_OFFSET);
        fprintf(stderr, "%s is not an Audrey firmware image\n", path);
        return -1;
    }
    LOG("LOAD", "startup_vaddr=0x%x image_paddr=0x%x startup_size=0x%x stored_size=0x%x",
        hdr.startup_vaddr, hdr.image_paddr, hdr.startup_size, hdr.stored_size);
    memset(emu, 0, sizeof(*emu));
    if (cpu_open(emu) != 0) return -1;
    {
        /* IPL contract (derived from startup's own code at 0x100e4e):
         *  - startup code + header go to image_paddr (file offset 0 ->
         *    image_paddr - 0x414);
         *  - the stored (compressed) imagefs follows startup in flash; the
         *    loader puts it at imagefs_paddr (header +0x28) and startup
         *    inflates it to image_paddr + startup_size. */
        const uint32_t stored_paddr = 0x400000;
        uint32_t stored_off = IFS_OFFSET + hdr.startup_size;
        memcpy(emu->ram + (hdr.image_paddr - IFS_OFFSET), img, stored_off);
        memcpy(emu->ram + stored_paddr, img + stored_off, hdr.stored_size);
        memcpy(emu->ram + hdr.image_paddr + 0x28, &stored_paddr, 4);
    }
    if (verbose_startup) {
        uint8_t *args = emu->ram + 0x103ea0 + 0x13;
        if (memcmp(args, "-Nkojak", 7) == 0) memcpy(args, "-vvvvvv", 7);
        else LOG("LOAD", "startup argv not where expected, -v not applied");
    }
    if (cpu_enter_flat32(emu, hdr.startup_vaddr, 0x8000) != 0) return -1;
    machine_attach_devices(emu);
    if (video_attach(emu) != 0 || flash_attach(emu, img, size) != 0) return -1;
    free(img);
    return 0;
}

/* Called once all debug hooks are armed. */
int boot_finish(emu_t *emu) {
    if (!getenv("ERGO_NO_OPENBUS") && cpu_fill_openbus(emu) != 0) return -1;
    return 0;
}
