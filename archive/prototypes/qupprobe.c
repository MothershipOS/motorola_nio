// One-shot probe: can the normal world clock and read a TZ-reserved QUP SE?
#include <linux/module.h>
#include <linux/of.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/delay.h>
static int se = 0; module_param(se, int, 0);
static int noread; module_param(noread, int, 0); /* 0 = SE0 @0x980000, 14 = SE14 @0x880000 */
static struct clk *clks[5];
static struct clk *gcc_clk(struct device_node *gcc, int id)
{
	struct of_phandle_args a = { .np = gcc, .args_count = 1, .args = { id } };
	return of_clk_get_from_provider(&a);
}
static int __init qp_init(void)
{
	struct device_node *gcc = of_find_compatible_node(NULL, NULL, "qcom,gcc-sm8250");
	int ids0[] = {131, 132, 86, 85, 87}, ids14[] = {135, 136, 118, 117, 119};
	int *ids = se == 14 ? ids14 : ids0;
	phys_addr_t base = se == 14 ? 0x880000 : 0x980000;
	void __iomem *r; int i, ret;
	static const u32 off[] = {0x40, 0x48, 0x68, 0x6c, 0xe24, 0xe28, 0x22c};
	if (!gcc) return -ENODEV;
	for (i = 0; i < 5; i++) {
		clks[i] = gcc_clk(gcc, ids[i]);
		if (IS_ERR(clks[i])) { pr_err("qupprobe: clk %d err %ld\n", ids[i], PTR_ERR(clks[i])); clks[i] = NULL; continue; }
		ret = clk_prepare_enable(clks[i]);
		pr_info("qupprobe: clk %d enable %d\n", ids[i], ret); msleep(500);
	}
	if (noread) return 0;
	r = ioremap(base, 0x4000);
	if (!r) return -ENOMEM;
	pr_info("qupprobe: SE%d reading %pa ...\n", se, &base); msleep(1000);
	for (i = 0; i < ARRAY_SIZE(off); i++)
		pr_info("qupprobe: SE%d [%#x] = %#010x\n", se, off[i], readl(r + off[i]));
	iounmap(r);
	return 0;
}
static void __exit qp_exit(void)
{
	int i;
	for (i = 4; i >= 0; i--) if (clks[i]) { clk_disable_unprepare(clks[i]); clk_put(clks[i]); }
}
module_init(qp_init); module_exit(qp_exit);
MODULE_LICENSE("GPL");
