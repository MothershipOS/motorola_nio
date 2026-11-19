// Test only: vote pm8150l (PMIC c) LDO11 on at 3.3V via RPMh, as the stock
// fingerprint/panel rail pm8150a_l11. Uses the pm8150l rpmh-regulator device
// (a child of the apps RSC) as the RPMh client.
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <soc/qcom/cmd-db.h>
#include <soc/qcom/rpmh.h>
static int mv = 3304; module_param(mv, int, 0);
static int on = 1; module_param(on, int, 0);
static int __init v_init(void)
{
	struct device_node *np = of_find_node_by_path("/soc@0/rsc@18200000/regulators-1");
	struct platform_device *pdev;
	struct tcs_cmd cmd[3];
	u32 addr;
	int ret;

	if (!np) return -ENODEV;
	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev) return -ENODEV;
	addr = cmd_db_read_addr("ldoc11");
	if (!addr) { put_device(&pdev->dev); return -ENOENT; }
	cmd[0] = (struct tcs_cmd){ .addr = addr + 0x0, .data = mv };	/* voltage mV */
	cmd[1] = (struct tcs_cmd){ .addr = addr + 0x8, .data = 7 };	/* mode: LDO HPM */
	cmd[2] = (struct tcs_cmd){ .addr = addr + 0x4, .data = on };	/* enable */
	ret = rpmh_write(&pdev->dev, RPMH_ACTIVE_ONLY_STATE, cmd, 3);
	pr_info("l11cvote: ldoc11 @%#x %dmV on=%d -> %d\n", addr, mv, on, ret);
	put_device(&pdev->dev);
	return ret;
}
static void __exit v_exit(void) {}
module_init(v_init); module_exit(v_exit);
MODULE_DESCRIPTION("L11C vote test");
MODULE_LICENSE("GPL");
