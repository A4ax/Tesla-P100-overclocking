#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/errno.h>

static unsigned int mem_ndiv;
static bool allow_write;
module_param(mem_ndiv, uint, 0644);
module_param(allow_write, bool, 0644);
MODULE_PARM_DESC(mem_ndiv, "target HBM2 PLL NDIV (0=survey only, 56=756 MHz, 53=stock 715 MHz)");
MODULE_PARM_DESC(allow_write, "must be 1 to write HBMPLL_COEFF");

static const unsigned int cfg_site[4] = {0x909248U, 0x919248U, 0x929248U, 0x939248U};
static const unsigned int coeff_site[4] = {0x909250U, 0x919250U, 0x929250U, 0x939250U};
#define BROADCAST_COEFF 0x9a1250U

static bool pri_fault(u32 v) { return v == 0xffffffffU || (v & 0xfff00000U) == 0xbad00000U; }
static int read_checked(struct pci_dev *pdev, void __iomem *bar, u32 off, u32 *out)
{
    u32 v = readl(bar + off);
    if (pri_fault(v)) { dev_err(&pdev->dev, "PRI/bus fault at 0x%x: 0x%08x\n", off, v); return -EIO; }
    *out = v; return 0;
}
static int canary(struct pci_dev *pdev, void __iomem *bar)
{
    u32 v;
    if (read_checked(pdev, bar, 0x0, &v)) return -EIO;
    if (v != 0x130000a1U) { dev_err(&pdev->dev, "PMC_BOOT_0 changed/unexpected: 0x%08x\n", v); return -EIO; }
    return 0;
}
static int wait_lock(struct pci_dev *pdev, void __iomem *bar)
{
    int i;
    for (i = 0; i < 25000; i++) {
        u32 c; int j, ok = 1;
        for (j = 0; j < 4; j++) {
            if (read_checked(pdev, bar, cfg_site[j], &c)) return -EIO;
            if (!(c & 0x20U)) { ok = 0; break; }
        }
        if (ok) return 0;
        udelay(20);
    }
    dev_err(&pdev->dev, "HBMPLL lock timeout\n");
    return -ETIMEDOUT;
}
static int survey(struct pci_dev *pdev, void __iomem *bar, u32 *base_out)
{
    u32 c[4], co[4]; int i;
    if (canary(pdev, bar)) return -EIO;
    for (i = 0; i < 4; i++) {
        if (read_checked(pdev, bar, cfg_site[i], &c[i])) return -EIO;
        if (read_checked(pdev, bar, coeff_site[i], &co[i])) return -EIO;
        dev_info(&pdev->dev, "site %d cfg=0x%08x coeff=0x%08x\n", i, c[i], co[i]);
        if (!(c[i] & 0x20U)) { dev_err(&pdev->dev, "site %d PLL not locked\n", i); return -EIO; }
    }
    for (i = 1; i < 4; i++) if (co[i] != co[0]) {
        dev_err(&pdev->dev, "site coefficients differ: 0x%08x vs 0x%08x\n", co[0], co[i]); return -EIO;
    }
    if (((co[0] & 0xffU) != 1 && (co[0] & 0xffU) != 2) || ((co[0] >> 16) & 0x3fU) != 1) {
        dev_err(&pdev->dev, "unexpected HBM PLL MDIV/PLDIV in 0x%08x\n", co[0]); return -EIO;
    }
    if (canary(pdev, bar)) return -EIO;
    *base_out = co[0];
    return 0;
}
static int rollback(struct pci_dev *pdev, void __iomem *bar, u32 base)
{
    u32 co[4]; int i;
    dev_warn(&pdev->dev, "rolling back HBMPLL_COEFF to 0x%08x\n", base);
    writel(base, bar + BROADCAST_COEFF); mb(); udelay(50);
    if (wait_lock(pdev, bar)) return -EIO;
    for (i = 0; i < 4; i++) {
        if (read_checked(pdev, bar, coeff_site[i], &co[i])) return -EIO;
        if (co[i] != base) { dev_err(&pdev->dev, "rollback readback mismatch site %d: 0x%08x\n", i, co[i]); return -EIO; }
    }
    if (canary(pdev, bar)) return -EIO;
    dev_warn(&pdev->dev, "HBMPLL rollback verified\n");
    return 0;
}
static int __init p100_hbm_pll_init(void)
{
    struct pci_dev *pdev = pci_get_device(0x10de, 0x15f8, NULL);
    void __iomem *bar; u32 base, target, co[4]; int i, err;
    if (!pdev) { pr_err("p100_hbm_pll: P100 10de:15f8 not found\n"); return -ENODEV; }
    err = pci_enable_device(pdev); if (err) goto out_put;
    if (pci_resource_len(pdev, 0) < 0x9a1254ULL) { err = -ENODEV; goto out_disable; }
    bar = pci_iomap(pdev, 0, 0); if (!bar) { err = -ENOMEM; goto out_disable; }
    err = survey(pdev, bar, &base); if (err) goto out_unmap;
    dev_info(&pdev->dev, "survey ok: coeff=0x%08x (%u MHz)\n", base, (unsigned)((((base >> 8) & 0xff) * 27U) / 2U));
    if (mem_ndiv == 0) { err = 0; goto out_unmap; }
    if (!allow_write) { dev_err(&pdev->dev, "write refused: set allow_write=1\n"); err = -EPERM; goto out_unmap; }
    if (mem_ndiv < 45 || mem_ndiv > 80) { dev_err(&pdev->dev, "mem_ndiv %u outside 45..68\n", mem_ndiv); err = -EINVAL; goto out_unmap; }
    target = (base & ~0xff00U) | ((mem_ndiv & 0xffU) << 8);
    if (target == base) { dev_info(&pdev->dev, "already at target coeff 0x%08x\n", target); err = 0; goto out_unmap; }
    dev_warn(&pdev->dev, "writing HBMPLL_COEFF 0x%08x -> 0x%08x (NDIV %u -> %u)\n", base, target, (base>>8)&0xff, mem_ndiv);
    writel(target, bar + BROADCAST_COEFF); mb(); udelay(50);
    err = wait_lock(pdev, bar);
    if (!err) for (i = 0; i < 4; i++) {
        if (read_checked(pdev, bar, coeff_site[i], &co[i]) || co[i] != target) { err = -EIO; break; }
    }
    if (!err && canary(pdev, bar)) err = -EIO;
    if (err) { (void)rollback(pdev, bar, base); goto out_unmap; }
    dev_warn(&pdev->dev, "HBMPLL write verified: coeff=0x%08x NDIV=%u (~%u MHz)\n", target, mem_ndiv, (unsigned)((mem_ndiv * 27U) / 2U));
out_unmap:
    pci_iounmap(pdev, bar);
out_disable:
    pci_disable_device(pdev);
out_put:
    pci_dev_put(pdev);
    return err;
}
static void __exit p100_hbm_pll_exit(void) {}
module_init(p100_hbm_pll_init);
module_exit(p100_hbm_pll_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("GP100 HBM2 PLL survey/staged NDIV write");
