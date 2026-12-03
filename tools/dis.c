/* dis: tiny capstone front-end.  dis <file> <file_off> <base_addr> <count> */
#include <capstone/capstone.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "usage: dis file off base count\n"); return 1; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 1; }
    long off = strtol(argv[2], 0, 0);
    uint64_t base = strtoull(argv[3], 0, 0);
    size_t count = strtoul(argv[4], 0, 0);
    size_t max = count * 15 + 16;
    uint8_t *buf = malloc(max);
    fseek(f, off, SEEK_SET);
    size_t n = fread(buf, 1, max, f);
    csh h;
    if (cs_open(CS_ARCH_X86, CS_MODE_32, &h) != CS_ERR_OK) return 1;
    cs_insn *insn;
    size_t c = cs_disasm(h, buf, n, base, count, &insn);
    for (size_t i = 0; i < c; i++)
        printf("%08llx  %s %s\n", (unsigned long long)insn[i].address, insn[i].mnemonic, insn[i].op_str);
    (void)c;
    return 0;
}
