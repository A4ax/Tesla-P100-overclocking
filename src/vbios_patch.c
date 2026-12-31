#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#include <linux/atomic.h>

static unsigned long patch_clock;
static unsigned long power_w;
static unsigned long mem_ndiv;
module_param(patch_clock, ulong, 0644);
module_param(power_w, ulong, 0644);
module_param(mem_ndiv, ulong, 0644);
MODULE_PARM_DESC(patch_clock, "target SM ceiling MHz: 0=log only, 1556=patch");
MODULE_PARM_DESC(power_w, "power limit W (0=leave)");
MODULE_PARM_DESC(mem_ndiv, "P100 HBM2 PLL NDIV override: 0=stock (53=715 MHz, 56=756 MHz)");

struct saved_args { void *gpu; void *vbios; };
static atomic_t patched = ATOMIC_INIT(0);

static unsigned char *rom_map(unsigned char *buf, u32 len, u32 romoff, u32 width)
{
    if (len >= 8 && *(u32 *)buf == 0x4947564eU) {
        if (romoff + width <= len) return buf + romoff;
        return NULL;
    }
    if (len >= 2 && *(u16 *)buf == 0xaa55U) {
        if (romoff < 0xa00) return NULL;
        u32 off = romoff - 0xa00;
        if (off + width <= len) return buf + off;
        return NULL;
    }
    return NULL;
}
static u32 rd32(const unsigned char *p)
{ return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }
static void wr32(unsigned char *p, u32 v)
{ p[0]=v&0xff; p[1]=(v>>8)&0xff; p[2]=(v>>16)&0xff; p[3]=(v>>24)&0xff; }
static u16 rd16(const unsigned char *p)
{ return (u16)(p[0] | (p[1] << 8)); }
static void wr16(unsigned char *p, u16 v)
{ p[0]=(unsigned char)(v & 0xff); p[1]=(unsigned char)(v >> 8); }

struct p100_layout {
    const char *name;
    u32 pstate_sites[4];
    u32 vp_sites[2];
    u32 mem_pll_sites[2];
    u32 mem_packed_sites[5];
    u32 mem_table_sites[2];
    u32 vfe_sites[2];
    u32 avfs_sites[20];
    u32 pwr_sites[2];
};

static const u32 avfs_old[20] = {
    0xc627df38U, 0x4076189bU, 0xb93c8cbeU, 0x415bef28U, 0xbc15b786U,
    0x3c83e747U, 0xb1a5830cU, 0xbb700072U, 0xb6feb7bdU, 0xb60cf7a1U,
    0xc627df38U, 0x4076189bU, 0xb93c8cbeU, 0x415bef28U, 0xbc15b786U,
    0x3c83e747U, 0xb1a5830cU, 0xbb700072U, 0xb6feb7bdU, 0xb60cf7a1U
};

static const u32 avfs_1443_new[20] = {
    0xc6365724U, 0x4085a73cU, 0xb94ccce7U, 0x416ee3c8U, 0xbc229ee0U,
    0x3c8f4598U, 0xb1b3c6e6U, 0xbb8257ebU, 0xb70a55eaU, 0xb6191deeU,
    0xc6365724U, 0x4085a73cU, 0xb94ccce7U, 0x416ee3c8U, 0xbc229ee0U,
    0x3c8f4598U, 0xb1b3c6e6U, 0xbb8257ebU, 0xb70a55eaU, 0xb6191deeU
};

static const u32 avfs_1556_new[20] = {
    0xc644aeb8U, 0x40902a74U, 0xb95ce8baU, 0x4180d703U, 0xbc2f6960U,
    0x3c9a8a7dU, 0xb1c1eadbU, 0xbb8c987eU, 0xb715376aU, 0xb6252911U,
    0xc644aeb8U, 0x40902a74U, 0xb95ce8baU, 0x4180d703U, 0xbc2f6960U,
    0x3c9a8a7dU, 0xb1c1eadbU, 0xbb8c987eU, 0xb715376aU, 0xb6252911U
};

static const struct p100_layout p100_layouts[] = {
    {
        .name = "86.00.4D.00.01 (PCIR 0x85)",
        .pstate_sites = {0xbb38U, 0xbb3eU, 0xbb44U, 0xbb50U},
        .vp_sites = {0xbbd7U, 0xbc00U},
        .mem_pll_sites = {0x9620U, 0x8c20U},
        .mem_packed_sites = {0xbb4aU, 0xbb91U, 0xbc35U, 0xbc5eU, 0xbc87U},
        .mem_table_sites = {0x80ecU, 0xbb48U},
        .vfe_sites = {0xc200U, 0xc290U},
        .avfs_sites = {
            0xc2a8U, 0xc2acU, 0xc2b0U, 0xc2c4U, 0xc2c8U,
            0xc2dcU, 0xc2e0U, 0xc2f4U, 0xc30cU, 0xc324U,
            0xc380U, 0xc384U, 0xc388U, 0xc39cU, 0xc3a0U,
            0xc3b4U, 0xc3b8U, 0xc3ccU, 0xc3e4U, 0xc3fcU
        },
        .pwr_sites = {0xcdfcU, 0xce00U},
    },
    {
        .name = "86.00.41.00.06 (PCIR 0x84)",
        .pstate_sites = {0xbb26U, 0xbb2cU, 0xbb32U, 0xbb3eU},
        .vp_sites = {0xbbc3U, 0xbbecU},
        .mem_pll_sites = {0x9625U, 0U},
        .mem_packed_sites = {0xbb38U, 0xbb7dU, 0xbc21U, 0xbc4aU, 0xbc73U},
        .mem_table_sites = {0x80e4U, 0xbb36U},
        .vfe_sites = {0xc1ecU, 0xc27cU},
        .avfs_sites = {
            0xc294U, 0xc298U, 0xc29cU, 0xc2b0U, 0xc2b4U,
            0xc2c8U, 0xc2ccU, 0xc2e0U, 0xc2f8U, 0xc310U,
            0xc36cU, 0xc370U, 0xc374U, 0xc388U, 0xc38cU,
            0xc3a0U, 0xc3a4U, 0xc3b8U, 0xc3d0U, 0xc3e8U
        },
        .pwr_sites = {0xcdd7U, 0xcddbU},
    },
};

static int layout_matches(unsigned char *buf, u32 len, const struct p100_layout *lay)
{
    unsigned char *p; u32 i; int found;
    for (i=0;i<4;i++) {
        p = rom_map(buf,len,lay->pstate_sites[i],4);
        if (!p || ((rd32(p) >> 14) & 0x3fffU) != 0x0a61U) return 0;
    }
    for (i=0;i<2;i++) {
        p = rom_map(buf,len,lay->vp_sites[i],4);
        if (!p || rd32(p) != 0x02984a61U) return 0;
    }
    for (i=0;i<2;i++) {
        p = rom_map(buf,len,lay->vfe_sites[i],4);
        if (!p || rd32(p) != 0x45261000U) return 0;
    }
    for (i=0;i<20;i++) {
        p = rom_map(buf,len,lay->avfs_sites[i],4);
        if (!p || rd32(p) != avfs_old[i]) return 0;
    }
    found = 0;
    for (i=0;i<2;i++) {
        if (!lay->mem_pll_sites[i]) continue;
        p = rom_map(buf,len,lay->mem_pll_sites[i],4);
        if (p && rd32(p) == 0x00013501U) { found = 1; break; }
    }
    if (!found) return 0;
    for (i=0;i<5;i++) {
        p = rom_map(buf,len,lay->mem_packed_sites[i],4);
        if (!p || rd32(p) != 0x00b2c2cbU) return 0;
    }
    for (i=0;i<2;i++) {
        p = rom_map(buf,len,lay->mem_table_sites[i],2);
        if (!p || rd16(p) != 0x02cbU) return 0;
    }
    for (i=0;i<2;i++) {
        p = rom_map(buf,len,lay->pwr_sites[i],4);
        if (!p || rd32(p) != 0x0003d090U) return 0;
    }
    return 1;
}

static const struct p100_layout *find_layout(unsigned char *buf, u32 len)
{
    u32 i;
    for (i = 0; i < sizeof(p100_layouts) / sizeof(p100_layouts[0]); i++)
        if (layout_matches(buf, len, &p100_layouts[i])) return &p100_layouts[i];
    return NULL;
}

static int patch_p100_buffer(unsigned char *buf, u32 len, u32 mhz)
{
    const struct p100_layout *lay;
    const u32 *avfs_new;
    unsigned char *p; u32 i, sum, old, newv, v, val2 = 0;
    if (!buf || len < 0x40000) return 0;
    lay = find_layout(buf, len);
    if (!lay) {
        pr_info("vbios_patch: P100 VBIOS buffer len=0x%x first=%02x%02x%02x%02x does not match any known layout\n",
                len, buf[0],buf[1],buf[2],buf[3]);
        return 0;
    }
    pr_info("vbios_patch: P100 VBIOS buffer detected len=0x%x first=%02x%02x%02x%02x layout=%s\n",
            len, buf[0],buf[1],buf[2],buf[3], lay->name);
    if (mhz == 0 && power_w == 0 && mem_ndiv == 0) return 1;
    if (mem_ndiv) {
        u32 mem_site = 0, mhz_t = (u32) ((mem_ndiv * 27UL) / 2UL);
        u32 packed = (mhz_t << 14) | mhz_t;
        if (mem_ndiv < 53 || mem_ndiv > 80) return 0;
        for (i = 0; i < 2; ++i) {
            u32 site = lay->mem_pll_sites[i];
            p = site ? rom_map(buf, len, site, 4) : NULL;
            if (p && rd32(p) == 0x00013501U) { mem_site = site; break; }
        }
        if (!mem_site) return 0;
        for (i = 0; i < 5; ++i) {
            p = rom_map(buf, len, lay->mem_packed_sites[i], 4);
            if (!p || rd32(p) != 0x00b2c2cbU) return 0;
        }
        p = rom_map(buf, len, mem_site, 4);
        old = rd32(p);
        newv = (old & ~0xff00U) | (((u32) mem_ndiv & 0xffU) << 8);
        wr32(p, newv);
        pr_info("vbios_patch: HBM2 memory PLL NDIV %lu -> %u MHz (word 0x%x -> 0x%x at logical 0x%x)\n",
                mem_ndiv, mhz_t, old, newv, mem_site);
        for (i = 0; i < 5; ++i) {
            p = rom_map(buf, len, lay->mem_packed_sites[i], 4);
            wr32(p, packed);
            pr_info("vbios_patch: packed memory clock field 0x%x -> %u MHz (0x%08x)\n", lay->mem_packed_sites[i], mhz_t, packed);
        }
        {
            u16 target = (u16) mhz_t;
            for (i = 0; i < 2; ++i) {
                p = rom_map(buf, len, lay->mem_table_sites[i], 2);
                if (p && rd16(p) == 0x02cbU) {
                    wr16(p, target);
                    pr_info("vbios_patch: memory clock table site 0x%x 715 -> %u MHz\n", lay->mem_table_sites[i], target);
                }
            }
        }
    }
    if (mhz != 0) {
        val2 = (((u32)mhz * 2U) + (mhz == 1556U ? 1U : 0U)) & 0x3fffU;
        {
            u32 fbits = (val2 == 0) ? 0 : ({ int e = 31 - __builtin_clz(val2); ((u32)(e + 127) << 23) | ((val2 << (23 - e)) & 0x7fffffU); });
            for (i=0;i<2;i++) {
                p = rom_map(buf,len,lay->vfe_sites[i],4);
                if (!p || rd32(p) != 0x45261000U) return 0;
            }
            for (i=0;i<2;i++) {
                p = rom_map(buf,len,lay->vfe_sites[i],4);
                wr32(p, fbits);
            }
        }
    if (mhz == 1443U || mhz == 1556U) {
        avfs_new = (mhz == 1443U) ? avfs_1443_new : avfs_1556_new;
        for (i = 0; i < 20; i++) {
            p = rom_map(buf,len,lay->avfs_sites[i],4);
            if (!p || rd32(p) != avfs_old[i]) return 0;
        }
        for (i = 0; i < 20; i++) {
            p = rom_map(buf,len,lay->avfs_sites[i],4);
            wr32(p, avfs_new[i]);
        }
        pr_info("vbios_patch: scaled VFE AVFS quadratic curve for %u MHz\n", mhz);
    }
        for (i=0;i<4;i++) {
            p = rom_map(buf,len,lay->pstate_sites[i],4);
            old = rd32(p);
            newv = (old & ~0x0fffc000U) | ((val2 & 0x3fffU) << 14);
            wr32(p,newv);
        }
        v = val2; newv = (v & 0x3fffU) | ((v & 0x3fffU) << 14);
        for (i=0;i<2;i++) {
            p = rom_map(buf,len,lay->vp_sites[i],4);
            wr32(p,newv);
        }
    }
    if (power_w) {
        u32 pw = (u32)(power_w * 1000UL);
        for (i=0;i<2;i++) {
            p = rom_map(buf,len,lay->pwr_sites[i],4);
            if (!p || rd32(p) != 0x0003d090U) return 0;
        }
        for (i=0;i<2;i++) { p = rom_map(buf,len,lay->pwr_sites[i],4); wr32(p, pw); }
        pr_info("vbios_patch: power limit set to %lu W\n", power_w);
    }
    {
        unsigned char *start = rom_map(buf,len,0xa00,1);
        unsigned char *end = rom_map(buf,len,0xfe00,1);
        if (!start || !end || end <= start + 1) return 0;
        sum = 0;
        for (p=start; p<end-1; p++) sum += *p;
        *(end-1) = (unsigned char)(0U - (sum & 0xffU));
    }
    pr_info("vbios_patch: patched P100 VBIOS buffer len=0x%x to T=%u MHz val14=0x%x\n", len, mhz, val2);
    return 1;
}

static int krp_entry(struct kretprobe_instance *ri, struct pt_regs *regs)
{
    struct saved_args *s = (struct saved_args *)ri->data;
    s->gpu = (void *)regs->di;
    s->vbios = (void *)regs->si;
    if (s->vbios && !atomic_read(&patched)) {
        unsigned char *buf = *(unsigned char **)((unsigned char *)s->vbios + 0x2e8);
        u32 len = *(u32 *)((unsigned char *)s->vbios + 0x2f0);
        if (buf && len >= 0x40000 && patch_p100_buffer(buf, len, (u32)patch_clock) && patch_clock != 0) {
            u32 sum = 0, i;
            for (i = 0; i < len / 4; ++i) sum += ((u32 *)buf)[i];
            *(u32 *)((unsigned char *)s->vbios + 0x2f4) = sum;
            atomic_set(&patched, 1);
            pr_info("vbios_patch: patched at entry before _nv059940rm\n");
        }
    }
    return 0;
}
static int krp_ret(struct kretprobe_instance *ri, struct pt_regs *regs)
{
    struct saved_args *s = (struct saved_args *)ri->data;
    unsigned char *buf; u32 len; long rc = regs_return_value(regs);
    if (rc != 0 || !s->vbios || atomic_read(&patched)) return 0;
    buf = *(unsigned char **)((unsigned char *)s->vbios + 0x2e8);
    len = *(u32 *)((unsigned char *)s->vbios + 0x2f0);
    if (buf && len >= 0x40000) {
        if (patch_p100_buffer(buf, len, (u32)patch_clock) && patch_clock != 0) {
            u32 sum = 0, i; for (i=0;i<len/4;i++) sum += ((u32 *)buf)[i];
            *(u32 *)((unsigned char *)s->vbios + 0x2f4) = sum;
            atomic_set(&patched, 1);
        }
    }
    return 0;
}

static struct kretprobe krp = {
    .kp.symbol_name = "_nv059940rm",
    .entry_handler = krp_entry,
    .handler = krp_ret,
    .data_size = sizeof(struct saved_args),
    .maxactive = 32,
};

static int __init vbios_patch_init(void)
{
    int ret = register_kretprobe(&krp);
    if (ret < 0) { pr_err("vbios_patch: register_kretprobe failed %d\n", ret); return ret; }
    pr_info("vbios_patch: kretprobe registered at _nv059940rm patch_clock=%lu\n", patch_clock);
    return 0;
}
static void __exit vbios_patch_exit(void)
{
    unregister_kretprobe(&krp);
    pr_info("vbios_patch: unloaded patched=%d\n", atomic_read(&patched));
}
module_init(vbios_patch_init);
module_exit(vbios_patch_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("P100 RAM vBIOS clock patch via kretprobe on _nv059940rm");
