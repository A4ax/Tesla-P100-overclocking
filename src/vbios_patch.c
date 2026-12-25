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

static int patch_p100_buffer(unsigned char *buf, u32 len, u32 mhz)
{
    static const u32 pstate_sites[4] = {0xbb38, 0xbb3e, 0xbb44, 0xbb50};
    static const u32 vp_sites[2] = {0xbbd7, 0xbc00};
    unsigned char *p; u32 i, sum, old, newv, v, val2;
    if (!buf || len < 0x40000) return 0;
    for (i=0;i<4;i++) {
        p = rom_map(buf,len,pstate_sites[i],4);
        if (!p) return 0;
        old = rd32(p);
        if (((old >> 14) & 0x3fffU) != 0x0a61U) return 0;
    }
    for (i=0;i<2;i++) {
        p = rom_map(buf,len,vp_sites[i],4);
        if (!p) return 0;
        if (rd32(p) != 0x02984a61U) return 0;
    }
    if (mhz == 0 && power_w == 0) {
        pr_info("vbios_patch: P100 VBIOS buffer detected len=0x%x first=%02x%02x%02x%02x\n",
                len, buf[0],buf[1],buf[2],buf[3]);
        return 1;
    }
    pr_info("vbios_patch: P100 VBIOS buffer detected len=0x%x first=%02x%02x%02x%02x\n",
            len, buf[0],buf[1],buf[2],buf[3]);
    if (mem_ndiv) {
        static const u32 mem_pll_sites[2] = {0x9620U, 0x8c20U};
        static const u32 mem_packed_sites[5] = {0xbb4aU, 0xbb91U, 0xbc35U, 0xbc5eU, 0xbc87U};
        u32 mem_site = 0, mhz_t = (u32) ((mem_ndiv * 27UL) / 2UL);
        u32 packed = (mhz_t << 14) | mhz_t;
        if (mem_ndiv < 53 || mem_ndiv > 80) return 0;
        for (i = 0; i < 2; ++i) {
            p = rom_map(buf, len, mem_pll_sites[i], 4);
            if (p && rd32(p) == 0x00013501U) { mem_site = mem_pll_sites[i]; break; }
        }
        if (!mem_site) return 0;
        for (i = 0; i < 5; ++i) {
            p = rom_map(buf, len, mem_packed_sites[i], 4);
            if (!p || rd32(p) != 0x00b2c2cbU) return 0;
        }
        p = rom_map(buf, len, mem_site, 4);
        old = rd32(p);
        newv = (old & ~0xff00U) | (((u32) mem_ndiv & 0xffU) << 8);
        wr32(p, newv);
        pr_info("vbios_patch: HBM2 memory PLL NDIV %lu -> %u MHz (word 0x%x -> 0x%x at logical 0x%x)\n",
                mem_ndiv, mhz_t, old, newv, mem_site);
        for (i = 0; i < 5; ++i) {
            p = rom_map(buf, len, mem_packed_sites[i], 4);
            wr32(p, packed);
            pr_info("vbios_patch: packed memory clock field 0x%x -> %u MHz (0x%08x)\n", mem_packed_sites[i], mhz_t, packed);
        }
        {
            static const u32 mem_table_sites[2] = {0x80ecU, 0xbb48U};
            u16 target = (u16) mhz_t;
            for (i = 0; i < 2; ++i) {
                p = rom_map(buf, len, mem_table_sites[i], 2);
                if (p && rd16(p) == 0x02cbU) {
                    wr16(p, target);
                    pr_info("vbios_patch: memory clock table site 0x%x 715 -> %u MHz\n", mem_table_sites[i], target);
                }
            }
        }
    }
    if (mhz != 0) {
        val2 = (((u32)mhz * 2U) + (mhz == 1556U ? 1U : 0U)) & 0x3fffU;
        {
            static const u32 vfe_sites[2] = {0xc200, 0xc290};
            u32 fbits = (val2 == 0) ? 0 : ({ int e = 31 - __builtin_clz(val2); ((u32)(e + 127) << 23) | ((val2 << (23 - e)) & 0x7fffffU); });
            for (i=0;i<2;i++) {
                p = rom_map(buf,len,vfe_sites[i],4);
                if (!p || rd32(p) != 0x45261000U) return 0;
            }
            for (i=0;i<2;i++) {
                p = rom_map(buf,len,vfe_sites[i],4);
                wr32(p, fbits);
            }
        }
    if (mhz == 1443U) {
        static const struct { u32 off, oldv, newv; } avfs[] = {
        {0xc2a8U, 0xc627df38U, 0xc6365724U},
        {0xc2acU, 0x4076189bU, 0x4085a73cU},
        {0xc2b0U, 0xb93c8cbeU, 0xb94ccce7U},
        {0xc2c4U, 0x415bef28U, 0x416ee3c8U},
        {0xc2c8U, 0xbc15b786U, 0xbc229ee0U},
        {0xc2dcU, 0x3c83e747U, 0x3c8f4598U},
        {0xc2e0U, 0xb1a5830cU, 0xb1b3c6e6U},
        {0xc2f4U, 0xbb700072U, 0xbb8257ebU},
        {0xc30cU, 0xb6feb7bdU, 0xb70a55eaU},
        {0xc324U, 0xb60cf7a1U, 0xb6191deeU},
        {0xc380U, 0xc627df38U, 0xc6365724U},
        {0xc384U, 0x4076189bU, 0x4085a73cU},
        {0xc388U, 0xb93c8cbeU, 0xb94ccce7U},
        {0xc39cU, 0x415bef28U, 0x416ee3c8U},
        {0xc3a0U, 0xbc15b786U, 0xbc229ee0U},
        {0xc3b4U, 0x3c83e747U, 0x3c8f4598U},
        {0xc3b8U, 0xb1a5830cU, 0xb1b3c6e6U},
        {0xc3ccU, 0xbb700072U, 0xbb8257ebU},
        {0xc3e4U, 0xb6feb7bdU, 0xb70a55eaU},
        {0xc3fcU, 0xb60cf7a1U, 0xb6191deeU}
        };
        for (i = 0; i < sizeof(avfs)/sizeof(avfs[0]); i++) {
            p = rom_map(buf,len,avfs[i].off,4);
            if (!p || rd32(p) != avfs[i].oldv) return 0;
        }
        for (i = 0; i < sizeof(avfs)/sizeof(avfs[0]); i++) {
            p = rom_map(buf,len,avfs[i].off,4);
            wr32(p, avfs[i].newv);
        }
        pr_info("vbios_patch: scaled VFE AVFS quadratic curve for 1443 MHz\n");
    }
    else if (mhz == 1556U) {
        static const struct { u32 off, oldv, newv; } avfs1556[] = {
            {0xc2a8U, 0xc627df38U, 0xc644aeb8U},
            {0xc2acU, 0x4076189bU, 0x40902a74U},
            {0xc2b0U, 0xb93c8cbeU, 0xb95ce8baU},
            {0xc2c4U, 0x415bef28U, 0x4180d703U},
            {0xc2c8U, 0xbc15b786U, 0xbc2f6960U},
            {0xc2dcU, 0x3c83e747U, 0x3c9a8a7dU},
            {0xc2e0U, 0xb1a5830cU, 0xb1c1eadbU},
            {0xc2f4U, 0xbb700072U, 0xbb8c987eU},
            {0xc30cU, 0xb6feb7bdU, 0xb715376aU},
            {0xc324U, 0xb60cf7a1U, 0xb6252911U},
            {0xc380U, 0xc627df38U, 0xc644aeb8U},
            {0xc384U, 0x4076189bU, 0x40902a74U},
            {0xc388U, 0xb93c8cbeU, 0xb95ce8baU},
            {0xc39cU, 0x415bef28U, 0x4180d703U},
            {0xc3a0U, 0xbc15b786U, 0xbc2f6960U},
            {0xc3b4U, 0x3c83e747U, 0x3c9a8a7dU},
            {0xc3b8U, 0xb1a5830cU, 0xb1c1eadbU},
            {0xc3ccU, 0xbb700072U, 0xbb8c987eU},
            {0xc3e4U, 0xb6feb7bdU, 0xb715376aU},
            {0xc3fcU, 0xb60cf7a1U, 0xb6252911U}
        };
        for (i = 0; i < sizeof(avfs1556)/sizeof(avfs1556[0]); i++) {
            p = rom_map(buf,len,avfs1556[i].off,4);
            if (!p || rd32(p) != avfs1556[i].oldv) return 0;
        }
        for (i = 0; i < sizeof(avfs1556)/sizeof(avfs1556[0]); i++) {
            p = rom_map(buf,len,avfs1556[i].off,4);
            wr32(p, avfs1556[i].newv);
        }
        pr_info("vbios_patch: scaled VFE AVFS quadratic curve for 1556 MHz\n");
    }
        for (i=0;i<4;i++) {
            p = rom_map(buf,len,pstate_sites[i],4);
            old = rd32(p);
            newv = (old & ~0x0fffc000U) | ((val2 & 0x3fffU) << 14);
            wr32(p,newv);
        }
        v = val2; newv = (v & 0x3fffU) | ((v & 0x3fffU) << 14);
        for (i=0;i<2;i++) {
            p = rom_map(buf,len,vp_sites[i],4);
            wr32(p,newv);
        }
    }
    if (power_w) {
        static const u32 pwr_sites[2] = {0xcdfc, 0xce00};
        u32 pw = (u32)(power_w * 1000UL);
        for (i=0;i<2;i++) {
            p = rom_map(buf,len,pwr_sites[i],4);
            if (!p || rd32(p) != 0x0003d090U) return 0;
        }
        for (i=0;i<2;i++) { p = rom_map(buf,len,pwr_sites[i],4); wr32(p, pw); }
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
