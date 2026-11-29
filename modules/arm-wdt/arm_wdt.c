// AON watchdog arm driver for the Moto E32 (hawaii, UMS9230).
//
// Purpose: a *hardware* reset safety net for kexec test boots.  The vendor
// 4.14 only lets the AON watchdog issue a hardware reset when
// androidboot.wdten=1 is on the cmdline (we boot with wdten=0, so the
// vendor driver arms IRQ-only), and the 7.1 bring-up kernel cannot rely
// on its own early code yet.  Loading this module right before
//   kexec -e
// arms the AON watchdog with RST_EN: whatever happens next - even a hang
// in the very first instructions of the kexec'd kernel - the SoC gets a
// *warm* hardware reset after `timeout` seconds, DRAM survives, and the
// next normal boot serves the dead kernel's pstore log.
//
// Register map and sequence copied from the vendor's
// drivers/watchdog/sprd_wdt.c (SPRD_WDT_* definitions), so the magic
// values are the production ones.  The watchdog block is the same one the
// vendor kernel uses ("watchdog@644e0000", compatible sprd,wdt-r2p0-fiq);
// its two clocks ("enable" = aon apb gate, "rtc_enable" = 32k) are enabled
// through the clock framework exactly like the vendor probe does - a plain
// ioremap + raw writes without clocks never worked (see test 7).
//
// Build (against the kexec-enabled 4.14 build of ~/kernel-sprd):
//   make O=<builddir> M=<this dir> modules \
//     ARCH=arm64 CC=clang LD=ld.lld LLVM_AR=llvm-ar LLVM_NM=llvm-nm \
//     CROSS_COMPILE=aarch64-linux-gnu-
//
// Usage on the phone (root):
//   insmod arm_wdt.ko timeout=20          # test: resets in ~20 s
//   insmod arm_wdt.ko timeout=150         # real use: arm, then kexec -e
//
// There is no way to disarm from userspace; module init prints the CTRL
// register and the counter twice (2 s apart) so a no-reset failure can be
// told apart from a not-counting (clock) failure.
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/clk.h>
#include <linux/of.h>

#define SPRD_WDT_LOAD_LOW	0x0
#define SPRD_WDT_LOAD_HIGH	0x4
#define SPRD_WDT_CTRL		0x8
#define SPRD_WDT_INT_CLR	0xc
#define SPRD_WDT_INT_RAW	0x10
#define SPRD_WDT_CNT_LOW	0x18
#define SPRD_WDT_CNT_HIGH	0x1c
#define SPRD_WDT_LOCK		0x20
#define SPRD_WDT_IRQ_LOAD_LOW	0x2c
#define SPRD_WDT_IRQ_LOAD_HIGH	0x30

#define SPRD_WDT_INT_EN_BIT	BIT(0)
#define SPRD_WDT_CNT_EN_BIT	BIT(1)
#define SPRD_WDT_NEW_VER_EN	BIT(2)
#define SPRD_WDT_RST_EN_BIT	BIT(3)
#define SPRD_WDT_LD_BUSY_BIT	BIT(4)

#define SPRD_WDT_UNLOCK_KEY	0xe551
#define SPRD_WDT_CNT_STEP	32768

#define SPRD_WDT_BASE_PHYS	0x644e0000

static int timeout = 150;
module_param(timeout, int, 0444);
MODULE_PARM_DESC(timeout, "watchdog timeout in seconds (default 150)");

static void wdt_unlock(void __iomem *base)
{
	writel_relaxed(SPRD_WDT_UNLOCK_KEY, base + SPRD_WDT_LOCK);
}

static void wdt_lock(void __iomem *base)
{
	writel_relaxed(0x0, base + SPRD_WDT_LOCK);
}

static u32 wdt_cnt(void __iomem *base)
{
	u32 hi, lo;

	/* hold the high half while reading the low one, like the vendor
	 * driver's sprd_wdt_get_cnt_value() would if it had one */
	hi = readl_relaxed(base + SPRD_WDT_CNT_HIGH);
	lo = readl_relaxed(base + SPRD_WDT_CNT_LOW);
	return (hi << 16) | (lo & 0xffff);
}

static int __init arm_wdt_init(void)
{
	struct device_node *np;
	void __iomem *base;
	struct clk *clk_en, *clk_rtc;
	u32 step, val, delay_cnt = 0;
	int ret;

	np = of_find_compatible_node(NULL, NULL, "sprd,wdt-r2p0-fiq");
	if (!np) {
		pr_err("arm-wdt: no watchdog@644e0000 node in DT\n");
		return -ENODEV;
	}

	/* the two clocks the block needs, same names as the vendor driver */
	clk_en = of_clk_get_by_name(np, "enable");
	clk_rtc = of_clk_get_by_name(np, "rtc_enable");
	of_node_put(np);

	if (IS_ERR(clk_en)) {
		pr_err("arm-wdt: no 'enable' clock (%ld)\n",
		       PTR_ERR(clk_en));
		return PTR_ERR(clk_en);
	}
	if (IS_ERR(clk_rtc)) {
		pr_err("arm-wdt: no 'rtc_enable' clock (%ld)\n",
		       PTR_ERR(clk_rtc));
		return PTR_ERR(clk_rtc);
	}

	ret = clk_prepare_enable(clk_en);
	if (ret) {
		pr_err("arm-wdt: failed to enable 'enable' clock: %d\n", ret);
		return ret;
	}
	ret = clk_prepare_enable(clk_rtc);
	if (ret) {
		pr_err("arm-wdt: failed to enable 'rtc_enable' clock: %d\n",
		       ret);
		clk_disable_unprepare(clk_en);
		return ret;
	}

	base = ioremap(SPRD_WDT_BASE_PHYS, 0x1000);
	if (!base) {
		pr_err("arm-wdt: ioremap failed\n");
		return -ENOMEM;
	}

	/* wait for a previous load to finish (a few RTC cycles) */
	do {
		val = readl_relaxed(base + SPRD_WDT_INT_RAW);
		if (!(val & SPRD_WDT_LD_BUSY_BIT))
			break;
		cpu_relax();
	} while (delay_cnt++ < 2000);

	step = timeout * SPRD_WDT_CNT_STEP;

	wdt_unlock(base);
	writel_relaxed((step >> 16) & 0xffff, base + SPRD_WDT_LOAD_HIGH);
	writel_relaxed(step & 0xffff, base + SPRD_WDT_LOAD_LOW);
	writel_relaxed(0, base + SPRD_WDT_IRQ_LOAD_HIGH);
	writel_relaxed(0, base + SPRD_WDT_IRQ_LOAD_LOW);
	/* NEW_VER_EN first, like the vendor probe() */
	val = readl_relaxed(base + SPRD_WDT_CTRL);
	writel_relaxed(val | SPRD_WDT_NEW_VER_EN, base + SPRD_WDT_CTRL);
	/* then the start bits, with RST_EN regardless of androidboot.wdten */
	val = readl_relaxed(base + SPRD_WDT_CTRL);
	writel_relaxed(val | SPRD_WDT_CNT_EN_BIT | SPRD_WDT_INT_EN_BIT |
		       SPRD_WDT_RST_EN_BIT, base + SPRD_WDT_CTRL);
	wdt_lock(base);

	val = readl_relaxed(base + SPRD_WDT_CTRL);
	pr_info("arm-wdt: AON watchdog armed, timeout=%ds, CTRL=0x%x, "
		"CNT=0x%08x (LD_BUSY=%s)\n",
		timeout, val, wdt_cnt(base),
		(readl_relaxed(base + SPRD_WDT_INT_RAW) &
		 SPRD_WDT_LD_BUSY_BIT) ? "yes" : "no");

	msleep(2000);
	pr_info("arm-wdt: after 2s: CNT=0x%08x, CTRL=0x%x\n",
		wdt_cnt(base), readl_relaxed(base + SPRD_WDT_CTRL));

	return 0;
}

static void __exit arm_wdt_exit(void)
{
	/* deliberately cannot disarm; module removal only for build tests */
	pr_info("arm-wdt: exit (watchdog keeps running until reset)\n");
}

module_init(arm_wdt_init);
module_exit(arm_wdt_exit);

MODULE_AUTHOR("moto-root-test");
MODULE_DESCRIPTION("Arm the UMS9230 AON watchdog (RST_EN) as a kexec "
		   "hang safety net");
MODULE_LICENSE("GPL v2");
