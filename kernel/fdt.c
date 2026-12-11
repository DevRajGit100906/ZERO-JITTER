/* Parse the flattened device tree. Nothing about the machine is hard-coded: if an
 * address is used anywhere in the kernel, it came through here. */
#include "kernel.h"

struct machine machine;

#define FDT_MAGIC 0xd00dfeed
enum { FDT_BEGIN = 1, FDT_END_NODE, FDT_PROP, FDT_NOP, FDT_END = 9 };
#define MAX_DEPTH 12

struct prop { const u8 *p; u32 len; };
struct node {                   /* the properties we care about, for one node */
    const char *name;
    struct prop reg, compat, irqs, irqs_ext, status, isa, isa_ext, mmu, shift, width, phandle, ndev;
    u32 acells, scells;         /* how this node's children encode reg */
};

static u32 be32(const void *p) { const u8 *b = p; return (u32)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]; }
static u64 be64(const void *p) { return (u64)be32(p) << 32 | be32((const u8 *)p + 4); }
static u64 cells(const u8 **p, u32 n) { u64 v = 0; while (n--) { v = v << 32 | be32(*p); *p += 4; } return v; }
static u32 prop_u32(struct prop p, u32 dflt) { return p.len >= 4 ? be32(p.p) : dflt; }

static bool strlist_has(struct prop p, const char *want)        /* NUL-separated strings */
{
    for (u32 i = 0; i < p.len; i += strlen((const char *)p.p + i) + 1)
        if (!strcmp((const char *)p.p + i, want)) return true;
    return false;
}
static bool contains(struct prop p, const char *sub)
{
    size_t n = strlen(sub);
    for (u32 i = 0; i + n <= p.len; i++) if (!memcmp(p.p + i, sub, n)) return true;
    return false;
}

static struct prop plic_ext, stdout_path, serial0;

static void add_resv(u64 base, u64 size)
{
    if (size && machine.nresv < MAX_RESV) {
        machine.resv[machine.nresv].base = base;
        machine.resv[machine.nresv++].size = size;
    }
}

/* All of a node's own properties come before its children, so by the time a child
 * or the end tag arrives the node is complete and can be interpreted. */
static void node_done(struct node *n, int depth)
{
    struct node *parent = depth ? n - 1 : n;
    bool ok = !n->status.len || strlist_has(n->status, "okay") || strlist_has(n->status, "ok");
    const u8 *r = n->reg.p;

    if (depth == 1 && !strncmp(n->name, "memory", 6) && r) {
        for (const u8 *e = r + n->reg.len; r < e;) {
            u64 base = cells(&r, parent->acells), size = cells(&r, parent->scells);
            if (machine.kernel_pa >= base && machine.kernel_pa < base + size)
                machine.ram_base = base, machine.ram_size = size;
        }
    } else if (depth == 2 && !strncmp(n->name, "cpu@", 4) && r) {
        if (!ok || !n->mmu.len || machine.ncpu >= NCPU) return;  /* e.g. the JH7110's S7 */
        int i = machine.ncpu++;
        machine.cpu[i].hartid = (u32)cells(&r, parent->acells);
        machine.cpu[i].sstc = contains(n->isa, "sstc") || strlist_has(n->isa_ext, "sstc");
    } else if (depth == 3 && !strncmp(n->name, "interrupt-controller", 20) &&
               !strncmp(parent->name, "cpu@", 4)) {
        if (machine.ncpu) machine.cpu[machine.ncpu - 1].intc_phandle = prop_u32(n->phandle, 0);
    } else if (depth == 2 && !strcmp(parent->name, "reserved-memory") && r) {
        u64 base = cells(&r, parent->acells);
        add_resv(base, cells(&r, parent->scells));
    } else if (!ok || !r) {
        return;
    } else if (strlist_has(n->compat, "ns16550a") || strlist_has(n->compat, "snps,dw-apb-uart")) {
        /* Prefer the one /chosen/stdout-path names; otherwise take the first. */
        bool chosen = (stdout_path.len && contains(stdout_path, n->name)) ||
                      (serial0.len && contains(serial0, n->name));
        if (machine.uart.base && !chosen) return;
        machine.uart.base  = cells(&r, parent->acells);
        machine.uart.irq   = prop_u32(n->irqs, 0);
        machine.uart.shift = prop_u32(n->shift, 0);
        machine.uart.width = prop_u32(n->width, 1);
    } else if (strlist_has(n->compat, "riscv,plic0") || strlist_has(n->compat, "sifive,plic-1.0.0")) {
        machine.plic.base = cells(&r, parent->acells);
        machine.plic.ndev = prop_u32(n->ndev, 31);
        plic_ext = n->irqs_ext;
    } else if (strlist_has(n->compat, "virtio,mmio") && machine.nvirtio < MAX_VIRTIO) {
        machine.virtio[machine.nvirtio].base = cells(&r, parent->acells);
        machine.virtio[machine.nvirtio++].irq = prop_u32(n->irqs, 0);
    }
}

void fdt_parse(u64 dtb_pa)
{
    static const struct { const char *key; size_t off; } want[] = {
        { "reg", offsetof(struct node, reg) }, { "compatible", offsetof(struct node, compat) },
        { "interrupts", offsetof(struct node, irqs) }, { "interrupts-extended", offsetof(struct node, irqs_ext) },
        { "status", offsetof(struct node, status) }, { "riscv,isa", offsetof(struct node, isa) },
        { "riscv,isa-extensions", offsetof(struct node, isa_ext) }, { "mmu-type", offsetof(struct node, mmu) },
        { "reg-shift", offsetof(struct node, shift) }, { "reg-io-width", offsetof(struct node, width) },
        { "phandle", offsetof(struct node, phandle) }, { "riscv,ndev", offsetof(struct node, ndev) },
    };
    static struct node stack[MAX_DEPTH];

    const u8 *d = pa2va(dtb_pa);
    if (be32(d) != FDT_MAGIC) panic("no device tree at %lx", dtb_pa);
    machine.dtb_pa = dtb_pa;
    machine.dtb_size = be32(d + 4);
    const u8 *p = d + be32(d + 8);
    const char *strings = (const char *)d + be32(d + 12);
    for (const u8 *m = d + be32(d + 16); be64(m) || be64(m + 8); m += 16) add_resv(be64(m), be64(m + 8));
    for (int i = 0; i < NCPU; i++) machine.plic.ctx[i] = -1;

    int depth = -1;
    bool open = false;                      /* the top node has not been interpreted yet */
    for (;;) {
        u32 tok = be32(p); p += 4;
        if (tok == FDT_BEGIN) {
            if (open) node_done(&stack[depth], depth);
            if (++depth >= MAX_DEPTH) panic("device tree too deep");
            stack[depth] = (struct node){ .name = (const char *)p, .acells = 2, .scells = 1 };
            p += ALIGN_UP(strlen((const char *)p) + 1, 4);
            open = true;
        } else if (tok == FDT_PROP) {
            struct prop v = { p + 8, be32(p) };
            const char *k = strings + be32(p + 4);
            struct node *n = &stack[depth];
            p += 8 + ALIGN_UP(v.len, 4);
            for (size_t i = 0; i < ARRAY_LEN(want); i++)
                if (!strcmp(k, want[i].key)) *(struct prop *)((u8 *)n + want[i].off) = v;
            if (!strcmp(k, "#address-cells")) n->acells = be32(v.p);
            if (!strcmp(k, "#size-cells"))    n->scells = be32(v.p);
            if (!strcmp(k, "timebase-frequency") && (!machine.timebase || !strcmp(n->name, "cpus")))
                machine.timebase = be32(v.p);
            if (depth == 0 && !strcmp(k, "model")) strlcpy(machine.model, (const char *)v.p, sizeof machine.model);
            if (!strcmp(n->name, "chosen") && !strcmp(k, "bootargs"))
                strlcpy(machine.bootargs, (const char *)v.p, sizeof machine.bootargs);
            if (!strcmp(n->name, "chosen") && !strcmp(k, "stdout-path")) stdout_path = v;
            if (!strcmp(n->name, "aliases") && !strcmp(k, "serial0")) serial0 = v;
        } else if (tok == FDT_END_NODE) {
            if (open) node_done(&stack[depth], depth);
            open = false;
            depth--;
        } else if (tok == FDT_END) {
            break;
        } else if (tok != FDT_NOP) {
            panic("device tree: bad token %x", tok);
        }
    }

    /* interrupts-extended is one <hart-intc phandle, irq> pair per PLIC context, in
     * order. The contexts we want are each hart's S-mode external interrupt (9).
     * QEMU's are 2h+1, but boards whose first hart has no S-mode differ. */
    for (u32 c = 0; c < plic_ext.len / 8; c++)
        for (int i = 0; i < machine.ncpu; i++)
            if (be32(plic_ext.p + 8 * c) == machine.cpu[i].intc_phandle && be32(plic_ext.p + 8 * c + 4) == IRQ_S_EXT)
                machine.plic.ctx[i] = (int)c;
    if (!machine.ram_size || !machine.timebase || !machine.ncpu) panic("device tree lacks RAM, cpus or a timebase");
}

/* ---------- boot arguments: space-separated key=value ---------- */
bool bootarg(const char *key, char *out, size_t n)
{
    size_t klen = strlen(key);
    for (const char *s = machine.bootargs; *s;) {
        while (*s == ' ') s++;
        const char *e = s;
        while (*e && *e != ' ') e++;
        if (!strncmp(s, key, klen) && (s + klen == e || s[klen] == '=')) {
            s += klen + (s[klen] == '=');
            size_t i = 0;
            for (; s + i < e && i + 1 < n; i++) out[i] = s[i];
            if (n) out[i] = 0;
            return true;
        }
        s = e;
    }
    return false;
}

u64 bootarg_u64(const char *key, u64 dflt)
{
    char v[32];
    return bootarg(key, v, sizeof v) ? strtou(v, NULL) : dflt;
}

u32 bootarg_cpulist(const char *key)
{
    char v[32]; u32 mask = 0;
    if (!bootarg(key, v, sizeof v)) return 0;
    for (const char *s = v; *s >= '0' && *s <= '9';) {
        u64 a = strtou(s, &s), b = a;
        if (*s == '-') b = strtou(s + 1, &s);
        for (; a <= b && a < NCPU; a++) mask |= 1u << a;
        if (*s == ',') s++;
    }
    return mask;
}
